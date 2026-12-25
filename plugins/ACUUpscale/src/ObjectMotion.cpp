#include "pch.h"

#include "ObjectMotion.h"

#include "PluginRuntime.h"

#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cstring>

using Microsoft::WRL::ComPtr;

namespace
{
constexpr UINT kThreadGroup = 8;

constexpr char kDown4Shader[] = R"(
Texture2D<float4> Color : register(t0);
RWTexture2D<float4> Quarter : register(u0);
cbuffer Params : register(b0)
{
    uint renderW; uint renderH; uint quarterW; uint quarterH; uint eighthW; uint eighthH;
};
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= quarterW || id.y >= quarterH) return;
    uint baseX = id.x * 4;
    uint baseY = id.y * 4;
    float4 sum = float4(0, 0, 0, 0);
    uint count = 0;
    for (uint oy = 0; oy < 4; ++oy)
    {
        for (uint ox = 0; ox < 4; ++ox)
        {
            uint sx = baseX + ox;
            uint sy = baseY + oy;
            if (sx < renderW && sy < renderH)
            {
                sum += Color.Load(uint3(sx, sy, 0));
                ++count;
            }
        }
    }
    Quarter[id.xy] = sum / float(count);
}
)";

constexpr char kDown2Shader[] = R"(
Texture2D<float4> Quarter : register(t0);
RWTexture2D<float4> Eighth : register(u0);
cbuffer Params : register(b0)
{
    uint renderW; uint renderH; uint quarterW; uint quarterH; uint eighthW; uint eighthH;
};
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= eighthW || id.y >= eighthH) return;
    uint baseX = id.x * 2;
    uint baseY = id.y * 2;
    float4 sum = float4(0, 0, 0, 0);
    uint count = 0;
    for (uint oy = 0; oy < 2; ++oy)
    {
        for (uint ox = 0; ox < 2; ++ox)
        {
            uint sx = baseX + ox;
            uint sy = baseY + oy;
            if (sx < quarterW && sy < quarterH)
            {
                sum += Quarter.Load(uint3(sx, sy, 0));
                ++count;
            }
        }
    }
    Eighth[id.xy] = sum / float(count);
}
)";

constexpr char kCoarseShader[] = R"(
Texture2D<float4> Cur : register(t0);
Texture2D<float4> Prev : register(t1);
SamplerState LinearClamp : register(s0);
RWTexture2D<float2> Coarse : register(u0);
cbuffer Params : register(b0)
{
    uint renderW; uint renderH; uint quarterW; uint quarterH; uint eighthW; uint eighthH;
};
float WindowCost(int2 p, float2 m, float limit)
{
    float sum = 0.0;
    float2 dims = float2(float(eighthW), float(eighthH));
    float2 off = m / 8.0;
    for (int oy = -2; oy <= 2; ++oy)
    {
        for (int ox = -2; ox <= 2; ++ox)
        {
            int2 q = p + int2(ox, oy);
            int2 qc = clamp(q, int2(0, 0), int2(int(eighthW) - 1, int(eighthH) - 1));
            float4 c = Cur.Load(uint3(uint(qc.x), uint(qc.y), 0));
            float2 puv = (float2(float(q.x), float(q.y)) + 0.5 + off) / dims;
            float4 pr = Prev.SampleLevel(LinearClamp, puv, 0);
            sum += (abs(c.r - pr.r) + abs(c.g - pr.g) + abs(c.b - pr.b)) * 255.0;
        }
        if (sum / 25.0 >= limit) return sum / 25.0;
    }
    return sum / 25.0;
}
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= eighthW || id.y >= eighthH) return;
    int2 p = int2(int(id.x), int(id.y));
    float bestCost = 3.402823466e+38;
    float2 best = float2(0, 0);
    for (int iy = 0; iy < 5; ++iy)
    {
        float dy = float(iy * 8 - 16);
        for (int ix = 0; ix < 9; ++ix)
        {
            float dx = float(ix * 8 - 32);
            float2 m = float2(dx, dy);
            float penalty = 0.1 * (abs(dx) + abs(dy));
            float cost = WindowCost(p, m, bestCost - penalty) + penalty;
            if (cost < bestCost)
            {
                bestCost = cost;
                best = m;
            }
        }
    }
    Coarse[id.xy] = best;
}
)";

constexpr char kRefineShader[] = R"(
Texture2D<float4> CurQ : register(t0);
Texture2D<float4> PrevQ : register(t1);
Texture2D<float2> CoarseM : register(t2);
Texture2D<float2> CamMotion : register(t3);
SamplerState LinearClamp : register(s0);
RWTexture2D<float4> Refined : register(u0);
cbuffer Params : register(b0)
{
    uint renderW; uint renderH; uint quarterW; uint quarterH; uint eighthW; uint eighthH;
};
float WindowCostQ(int2 p, float2 m, float limit)
{
    float sum = 0.0;
    float2 dims = float2(float(quarterW), float(quarterH));
    float2 off = m / 4.0;
    for (int oy = -2; oy <= 2; ++oy)
    {
        for (int ox = -2; ox <= 2; ++ox)
        {
            int2 q = p + int2(ox, oy);
            int2 qc = clamp(q, int2(0, 0), int2(int(quarterW) - 1, int(quarterH) - 1));
            float4 c = CurQ.Load(uint3(uint(qc.x), uint(qc.y), 0));
            float2 puv = (float2(float(q.x), float(q.y)) + 0.5 + off) / dims;
            float4 pr = PrevQ.SampleLevel(LinearClamp, puv, 0);
            sum += (abs(c.r - pr.r) + abs(c.g - pr.g) + abs(c.b - pr.b)) * 255.0;
        }
        if (sum / 25.0 >= limit) return sum / 25.0;
    }
    return sum / 25.0;
}
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= quarterW || id.y >= quarterH) return;
    int2 p = int2(int(id.x), int(id.y));
    uint cx = min(id.x * 4 + 2, renderW - 1);
    uint cy = min(id.y * 4 + 2, renderH - 1);
    float2 m0 = CamMotion.Load(uint3(cx, cy, 0));
    if (isnan(m0.x) || isnan(m0.y) || isinf(m0.x) || isinf(m0.y))
    {
        Refined[id.xy] = float4(0, 0, 0, 0);
        return;
    }
    float base = WindowCostQ(p, m0, 3.402823466e+38);
    if (base <= 15.0)
    {
        Refined[id.xy] = float4(0, 0, 0, 0);
        return;
    }
    uint ex = min(id.x / 2, eighthW - 1);
    uint ey = min(id.y / 2, eighthH - 1);
    float2 m = CoarseM.Load(uint3(ex, ey, 0));
    float bestC = WindowCostQ(p, m, 3.402823466e+38);
    for (int round = 0; round < 3; ++round)
    {
        float step = round == 0 ? 4.0 : (round == 1 ? 2.0 : 1.0);
        float2 bestM = m;
        for (int oy = -1; oy <= 1; ++oy)
        {
            for (int ox = -1; ox <= 1; ++ox)
            {
                float2 cand = m + float2(float(ox) * step, float(oy) * step);
                float c = WindowCostQ(p, cand, bestC);
                if (c < bestC)
                {
                    bestC = c;
                    bestM = cand;
                }
            }
        }
        m = bestM;
    }
    float use = 0.0;
    if (bestC < 0.6 * base - 9.0)
    {
        use = 1.0;
    }
    Refined[id.xy] = float4(m, use, 0.0);
}
)";

constexpr char kFilterShader[] = R"(
Texture2D<float4> Refined : register(t0);
RWTexture2D<float4> Filtered : register(u0);
cbuffer Params : register(b0)
{
    uint renderW; uint renderH; uint quarterW; uint quarterH; uint eighthW; uint eighthH;
};
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= quarterW || id.y >= quarterH) return;
    int count = 0;
    for (int oy = -2; oy <= 2; ++oy)
    {
        for (int ox = -2; ox <= 2; ++ox)
        {
            int qx = int(id.x) + ox;
            int qy = int(id.y) + oy;
            if (qx < 0 || qy < 0 || uint(qx) >= quarterW || uint(qy) >= quarterH) continue;
            float4 v = Refined.Load(uint3(uint(qx), uint(qy), 0));
            if (v.z > 0.5) ++count;
        }
    }
    if (count < 13)
    {
        Filtered[id.xy] = float4(0, 0, 0, 0);
        return;
    }
    float xs[9];
    float ys[9];
    int n = 0;
    for (int jy = -1; jy <= 1; ++jy)
    {
        for (int jx = -1; jx <= 1; ++jx)
        {
            int qx = int(id.x) + jx;
            int qy = int(id.y) + jy;
            if (qx < 0 || qy < 0 || uint(qx) >= quarterW || uint(qy) >= quarterH) continue;
            float4 v = Refined.Load(uint3(uint(qx), uint(qy), 0));
            if (v.z > 0.5)
            {
                xs[n] = v.x;
                ys[n] = v.y;
                ++n;
            }
        }
    }
    if (n == 0)
    {
        Filtered[id.xy] = float4(0, 0, 0, 0);
        return;
    }
    for (int a = 1; a < n; ++a)
    {
        float key = xs[a];
        int b = a - 1;
        while (b >= 0 && xs[b] > key)
        {
            xs[b + 1] = xs[b];
            --b;
        }
        xs[b + 1] = key;
    }
    for (int c = 1; c < n; ++c)
    {
        float key = ys[c];
        int d = c - 1;
        while (d >= 0 && ys[d] > key)
        {
            ys[d + 1] = ys[d];
            --d;
        }
        ys[d + 1] = key;
    }
    Filtered[id.xy] = float4(xs[n / 2], ys[n / 2], 1.0, 0.0);
}
)";

constexpr char kUpscaleShader[] = R"(
Texture2D<float4> Filtered : register(t0);
Texture2D<float2> OrigMotion : register(t1);
RWTexture2D<float2> Out : register(u0);
cbuffer Params : register(b0)
{
    uint renderW; uint renderH; uint quarterW; uint quarterH; uint eighthW; uint eighthH;
};
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= renderW || id.y >= renderH) return;
    uint qx = min(id.x / 4, quarterW - 1);
    uint qy = min(id.y / 4, quarterH - 1);
    float4 f = Filtered.Load(uint3(qx, qy, 0));
    float2 o = OrigMotion.Load(uint3(id.x, id.y, 0));
    bool bad = isnan(o.x) || isnan(o.y) || isinf(o.x) || isinf(o.y);
    float2 result = (f.z > 0.5 && !bad) ? f.xy : o;
    Out[id.xy] = result;
}
)";

struct Params
{
    UINT renderW = 0;
    UINT renderH = 0;
    UINT quarterW = 0;
    UINT quarterH = 0;
    UINT eighthW = 0;
    UINT eighthH = 0;
    UINT pad[2] = {};
};

struct SavedCompute
{
    ComPtr<ID3D11ComputeShader> shader;
    ID3D11ShaderResourceView* views[4] = {};
    ID3D11UnorderedAccessView* target = nullptr;
    ID3D11Buffer* constants = nullptr;
    ID3D11SamplerState* sampler = nullptr;
};

struct Level
{
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
    ComPtr<ID3D11UnorderedAccessView> target;
};

struct Motion
{
    ComPtr<ID3D11ComputeShader> down4;
    ComPtr<ID3D11ComputeShader> down2;
    ComPtr<ID3D11ComputeShader> coarse;
    ComPtr<ID3D11ComputeShader> refine;
    ComPtr<ID3D11ComputeShader> filter;
    ComPtr<ID3D11ComputeShader> upscale;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11SamplerState> sampler;
    Level quarter[2];
    Level eighth[2];
    Level coarseMotion;
    Level refined;
    Level filtered;
    ComPtr<ID3D11Texture2D> output;
    ComPtr<ID3D11UnorderedAccessView> outputTarget;
    ComPtr<ID3D11Texture2D> colorKey;
    ComPtr<ID3D11ShaderResourceView> colorView;
    ComPtr<ID3D11Texture2D> motionKey;
    ComPtr<ID3D11ShaderResourceView> motionView;
    UINT width = 0;
    UINT height = 0;
    UINT quarterW = 0;
    UINT quarterH = 0;
    UINT eighthW = 0;
    UINT eighthH = 0;
    int ping = 0;
    bool hasPrev = false;
    std::string lastLogged;
};

Motion g_motion;

void Fail(const std::string& reason)
{
    if (reason != g_motion.lastLogged)
    {
        Log("object motion: " + reason);
        g_motion.lastLogged = reason;
    }
}

bool Compile(ID3D11Device* device, const char* source, const char* name, ComPtr<ID3D11ComputeShader>& shader)
{
    ComPtr<ID3DBlob> code;
    ComPtr<ID3DBlob> errors;
    if (FAILED(D3DCompile(source, strlen(source), name, nullptr, nullptr, "main", "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)))
    {
        Fail(std::string(name) + " failed to compile: "
            + (errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?"));
        return false;
    }
    if (FAILED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader)))
    {
        Fail(std::string(name) + ": cannot create shader");
        return false;
    }
    return true;
}

bool EnsureShaders(ID3D11Device* device)
{
    if (g_motion.down4.Get() && g_motion.down2.Get() && g_motion.coarse.Get() && g_motion.refine.Get()
        && g_motion.filter.Get() && g_motion.upscale.Get())
    {
        return true;
    }
    return Compile(device, kDown4Shader, "ACUUpscaleObjectDown4", g_motion.down4)
        && Compile(device, kDown2Shader, "ACUUpscaleObjectDown2", g_motion.down2)
        && Compile(device, kCoarseShader, "ACUUpscaleObjectCoarse", g_motion.coarse)
        && Compile(device, kRefineShader, "ACUUpscaleObjectRefine", g_motion.refine)
        && Compile(device, kFilterShader, "ACUUpscaleObjectFilter", g_motion.filter)
        && Compile(device, kUpscaleShader, "ACUUpscaleObjectUpscale", g_motion.upscale);
}

bool EnsureSampler(ID3D11Device* device)
{
    if (g_motion.sampler.Get())
    {
        return true;
    }
    D3D11_SAMPLER_DESC desc{};
    desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    desc.MaxAnisotropy = 1;
    desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    desc.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device->CreateSamplerState(&desc, &g_motion.sampler)))
    {
        Fail("cannot create sampler");
        return false;
    }
    return true;
}

bool EnsureConstants(ID3D11Device* device)
{
    if (g_motion.constants.Get())
    {
        return true;
    }
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = sizeof(Params);
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateBuffer(&desc, nullptr, &g_motion.constants)))
    {
        Fail("cannot create constants");
        return false;
    }
    return true;
}

bool CreateLevel(ID3D11Device* device, UINT width, UINT height, DXGI_FORMAT format, Level& level)
{
    level.texture.Reset();
    level.view.Reset();
    level.target.Reset();
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &level.texture))
        || FAILED(device->CreateShaderResourceView(level.texture.Get(), nullptr, &level.view))
        || FAILED(device->CreateUnorderedAccessView(level.texture.Get(), nullptr, &level.target)))
    {
        level.texture.Reset();
        level.view.Reset();
        level.target.Reset();
        return false;
    }
    return true;
}

void ReleaseLevels()
{
    for (int i = 0; i < 2; ++i)
    {
        g_motion.quarter[i] = Level{};
        g_motion.eighth[i] = Level{};
    }
    g_motion.coarseMotion = Level{};
    g_motion.refined = Level{};
    g_motion.filtered = Level{};
    g_motion.output.Reset();
    g_motion.outputTarget.Reset();
}

bool EnsureLevels(ID3D11Device* device, unsigned width, unsigned height)
{
    const UINT quarterW = (static_cast<UINT>(width) + 3) / 4;
    const UINT quarterH = (static_cast<UINT>(height) + 3) / 4;
    const UINT eighthW = (quarterW + 1) / 2;
    const UINT eighthH = (quarterH + 1) / 2;
    if (g_motion.width == width && g_motion.height == height && g_motion.output.Get())
    {
        return true;
    }
    ReleaseLevels();
    g_motion.width = 0;
    g_motion.height = 0;
    if (!CreateLevel(device, quarterW, quarterH, DXGI_FORMAT_R8G8B8A8_UNORM, g_motion.quarter[0])
        || !CreateLevel(device, quarterW, quarterH, DXGI_FORMAT_R8G8B8A8_UNORM, g_motion.quarter[1])
        || !CreateLevel(device, eighthW, eighthH, DXGI_FORMAT_R8G8B8A8_UNORM, g_motion.eighth[0])
        || !CreateLevel(device, eighthW, eighthH, DXGI_FORMAT_R8G8B8A8_UNORM, g_motion.eighth[1])
        || !CreateLevel(device, eighthW, eighthH, DXGI_FORMAT_R16G16_FLOAT, g_motion.coarseMotion)
        || !CreateLevel(device, quarterW, quarterH, DXGI_FORMAT_R16G16B16A16_FLOAT, g_motion.refined)
        || !CreateLevel(device, quarterW, quarterH, DXGI_FORMAT_R16G16B16A16_FLOAT, g_motion.filtered))
    {
        Fail("cannot create quarter levels");
        ReleaseLevels();
        return false;
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R16G16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &g_motion.output))
        || FAILED(device->CreateUnorderedAccessView(g_motion.output.Get(), nullptr, &g_motion.outputTarget)))
    {
        Fail("cannot create full motion target");
        ReleaseLevels();
        return false;
    }
    g_motion.width = width;
    g_motion.height = height;
    g_motion.quarterW = quarterW;
    g_motion.quarterH = quarterH;
    g_motion.eighthW = eighthW;
    g_motion.eighthH = eighthH;
    g_motion.ping = 0;
    g_motion.hasPrev = false;
    return true;
}

bool RefreshView(ID3D11Device* device, ID3D11Texture2D* texture, DXGI_FORMAT format,
    ComPtr<ID3D11Texture2D>& key, ComPtr<ID3D11ShaderResourceView>& view)
{
    if (key.Get() == texture && view.Get())
    {
        return true;
    }
    view.Reset();
    D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
    desc.Format = format;
    desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    desc.Texture2D.MipLevels = 1;
    if (FAILED(device->CreateShaderResourceView(texture, &desc, &view)))
    {
        key.Reset();
        Fail("cannot create input view");
        return false;
    }
    key = texture;
    return true;
}

bool WriteParams(ID3D11DeviceContext* context)
{
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(g_motion.constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
    {
        Fail("cannot map constants");
        return false;
    }
    Params params{};
    params.renderW = static_cast<UINT>(g_motion.width);
    params.renderH = static_cast<UINT>(g_motion.height);
    params.quarterW = g_motion.quarterW;
    params.quarterH = g_motion.quarterH;
    params.eighthW = g_motion.eighthW;
    params.eighthH = g_motion.eighthH;
    memcpy(mapped.pData, &params, sizeof(params));
    context->Unmap(g_motion.constants.Get(), 0);
    return true;
}

SavedCompute SaveCompute(ID3D11DeviceContext* context)
{
    SavedCompute saved;
    context->CSGetShader(&saved.shader, nullptr, nullptr);
    context->CSGetShaderResources(0, 4, saved.views);
    context->CSGetUnorderedAccessViews(0, 1, &saved.target);
    context->CSGetConstantBuffers(0, 1, &saved.constants);
    context->CSGetSamplers(0, 1, &saved.sampler);
    return saved;
}

void RestoreCompute(ID3D11DeviceContext* context, SavedCompute& saved)
{
    const UINT keep = UINT(-1);
    context->CSSetShader(saved.shader.Get(), nullptr, 0);
    context->CSSetShaderResources(0, 4, saved.views);
    context->CSSetUnorderedAccessViews(0, 1, &saved.target, &keep);
    ID3D11Buffer* constants = saved.constants;
    context->CSSetConstantBuffers(0, 1, &constants);
    context->CSSetSamplers(0, 1, &saved.sampler);
    for (ID3D11ShaderResourceView* view : saved.views)
    {
        if (view)
        {
            view->Release();
        }
    }
    if (saved.target)
    {
        saved.target->Release();
    }
    if (saved.constants)
    {
        saved.constants->Release();
    }
    if (saved.sampler)
    {
        saved.sampler->Release();
    }
}

void ClearBindings(ID3D11DeviceContext* context)
{
    ID3D11ShaderResourceView* noViews[4] = {};
    context->CSSetShaderResources(0, 4, noViews);
    ID3D11UnorderedAccessView* noTarget = nullptr;
    context->CSSetUnorderedAccessViews(0, 1, &noTarget, nullptr);
}

UINT Groups(UINT size)
{
    return (size + kThreadGroup - 1) / kThreadGroup;
}

void RunDown4(ID3D11DeviceContext* context, const Level& quarter)
{
    context->CSSetShader(g_motion.down4.Get(), nullptr, 0);
    ID3D11ShaderResourceView* views[1] = {g_motion.colorView.Get()};
    context->CSSetShaderResources(0, 1, views);
    ID3D11UnorderedAccessView* target = quarter.target.Get();
    context->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
    ID3D11Buffer* constants = g_motion.constants.Get();
    context->CSSetConstantBuffers(0, 1, &constants);
    context->Dispatch(Groups(g_motion.quarterW), Groups(g_motion.quarterH), 1);
    ClearBindings(context);
}

void RunDown2(ID3D11DeviceContext* context, const Level& quarter, const Level& eighth)
{
    context->CSSetShader(g_motion.down2.Get(), nullptr, 0);
    ID3D11ShaderResourceView* views[1] = {quarter.view.Get()};
    context->CSSetShaderResources(0, 1, views);
    ID3D11UnorderedAccessView* target = eighth.target.Get();
    context->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
    ID3D11Buffer* constants = g_motion.constants.Get();
    context->CSSetConstantBuffers(0, 1, &constants);
    context->Dispatch(Groups(g_motion.eighthW), Groups(g_motion.eighthH), 1);
    ClearBindings(context);
}

void RunCoarse(ID3D11DeviceContext* context, const Level& cur, const Level& prev)
{
    context->CSSetShader(g_motion.coarse.Get(), nullptr, 0);
    ID3D11ShaderResourceView* views[2] = {cur.view.Get(), prev.view.Get()};
    context->CSSetShaderResources(0, 2, views);
    ID3D11UnorderedAccessView* target = g_motion.coarseMotion.target.Get();
    context->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
    ID3D11Buffer* constants = g_motion.constants.Get();
    context->CSSetConstantBuffers(0, 1, &constants);
    ID3D11SamplerState* sampler = g_motion.sampler.Get();
    context->CSSetSamplers(0, 1, &sampler);
    context->Dispatch(Groups(g_motion.eighthW), Groups(g_motion.eighthH), 1);
    ClearBindings(context);
}

void RunRefine(ID3D11DeviceContext* context, const Level& cur, const Level& prev)
{
    context->CSSetShader(g_motion.refine.Get(), nullptr, 0);
    ID3D11ShaderResourceView* views[4] = {
        cur.view.Get(), prev.view.Get(), g_motion.coarseMotion.view.Get(), g_motion.motionView.Get()};
    context->CSSetShaderResources(0, 4, views);
    ID3D11UnorderedAccessView* target = g_motion.refined.target.Get();
    context->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
    ID3D11Buffer* constants = g_motion.constants.Get();
    context->CSSetConstantBuffers(0, 1, &constants);
    ID3D11SamplerState* sampler = g_motion.sampler.Get();
    context->CSSetSamplers(0, 1, &sampler);
    context->Dispatch(Groups(g_motion.quarterW), Groups(g_motion.quarterH), 1);
    ClearBindings(context);
}

void RunFilter(ID3D11DeviceContext* context)
{
    context->CSSetShader(g_motion.filter.Get(), nullptr, 0);
    ID3D11ShaderResourceView* views[1] = {g_motion.refined.view.Get()};
    context->CSSetShaderResources(0, 1, views);
    ID3D11UnorderedAccessView* target = g_motion.filtered.target.Get();
    context->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
    ID3D11Buffer* constants = g_motion.constants.Get();
    context->CSSetConstantBuffers(0, 1, &constants);
    context->Dispatch(Groups(g_motion.quarterW), Groups(g_motion.quarterH), 1);
    ClearBindings(context);
}

void RunUpscale(ID3D11DeviceContext* context)
{
    context->CSSetShader(g_motion.upscale.Get(), nullptr, 0);
    ID3D11ShaderResourceView* views[2] = {g_motion.filtered.view.Get(), g_motion.motionView.Get()};
    context->CSSetShaderResources(0, 2, views);
    ID3D11UnorderedAccessView* target = g_motion.outputTarget.Get();
    context->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
    ID3D11Buffer* constants = g_motion.constants.Get();
    context->CSSetConstantBuffers(0, 1, &constants);
    context->Dispatch(Groups(static_cast<UINT>(g_motion.width)), Groups(static_cast<UINT>(g_motion.height)), 1);
    ClearBindings(context);
}
}

namespace ObjectMotion
{
ID3D11Texture2D* Refine(ID3D11DeviceContext* context, ID3D11Texture2D* color, ID3D11Texture2D* motion,
    unsigned width, unsigned height, bool reset)
{
    if (!context || !color || !motion || width == 0 || height == 0)
    {
        return nullptr;
    }
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!device.Get() || !EnsureShaders(device.Get()) || !EnsureSampler(device.Get())
        || !EnsureConstants(device.Get()) || !EnsureLevels(device.Get(), width, height)
        || !RefreshView(device.Get(), color, DXGI_FORMAT_R8G8B8A8_UNORM, g_motion.colorKey, g_motion.colorView)
        || !RefreshView(device.Get(), motion, DXGI_FORMAT_R16G16_FLOAT, g_motion.motionKey, g_motion.motionView)
        || !WriteParams(context))
    {
        return nullptr;
    }
    const int cur = g_motion.ping;
    const int prev = 1 - g_motion.ping;
    SavedCompute saved = SaveCompute(context);
    RunDown4(context, g_motion.quarter[cur]);
    RunDown2(context, g_motion.quarter[cur], g_motion.eighth[cur]);
    if (reset || !g_motion.hasPrev)
    {
        g_motion.ping = prev;
        g_motion.hasPrev = true;
        RestoreCompute(context, saved);
        return nullptr;
    }
    RunCoarse(context, g_motion.eighth[cur], g_motion.eighth[prev]);
    RunRefine(context, g_motion.quarter[cur], g_motion.quarter[prev]);
    RunFilter(context);
    RunUpscale(context);
    g_motion.ping = prev;
    g_motion.hasPrev = true;
    RestoreCompute(context, saved);
    return g_motion.output.Get();
}

void Reset()
{
    g_motion.ping = 0;
    g_motion.hasPrev = false;
}
}
