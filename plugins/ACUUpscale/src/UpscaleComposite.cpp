#include "pch.h"

#include "UpscaleComposite.h"

#include "PluginRuntime.h"

#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cstring>
#include <optional>

using Microsoft::WRL::ComPtr;

namespace
{
constexpr UINT kThreadGroupSize = 8;
// 4/255 of difference already means full UI.
constexpr float kMaskGain = 64.0f;

constexpr char kCompositeShader[] = R"(
Texture2D<float4> Upscaled : register(t0);
Texture2D<float4> WithUi : register(t1);
Texture2D<float4> WithoutUi : register(t2);
SamplerState LinearClamp : register(s0);
RWTexture2D<float4> Composite : register(u0);
cbuffer Params : register(b0)
{
    float2 invDisplay;
    float maskGain;
    float showMask;
};
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    float2 uv = (float2(id.xy) + 0.5) * invDisplay;
    float4 post = WithUi.SampleLevel(LinearClamp, uv, 0);
    float4 pre = WithoutUi.SampleLevel(LinearClamp, uv, 0);
    float3 delta = abs(post.rgb - pre.rgb);
    float mask = saturate(max(delta.r, max(delta.g, delta.b)) * maskGain);
    Composite[id.xy] = showMask > 0.5 ? float4(mask, mask, mask, 1.0) : float4(lerp(Upscaled[id.xy].rgb, post.rgb, mask), 1.0);
}
)";

struct CompositeParams
{
    float invDisplay[2];
    float maskGain;
    float showMask;
};

struct SavedCompute
{
    ComPtr<ID3D11ComputeShader> shader;
    ID3D11ShaderResourceView* views[3] = {};
    ID3D11UnorderedAccessView* target = nullptr;
    ComPtr<ID3D11Buffer> constants;
    ID3D11SamplerState* sampler = nullptr;
};

struct Composite
{
    ComPtr<ID3D11Texture2D> upscaled;
    ComPtr<ID3D11Texture2D> preUi;
    ComPtr<ID3D11Texture2D> sceneColor;
    ComPtr<ID3D11ShaderResourceView> upscaledView;
    ComPtr<ID3D11ShaderResourceView> preUiView;
    ComPtr<ID3D11Texture2D> uiCopy;
    ComPtr<ID3D11ShaderResourceView> uiCopyView;
    ComPtr<ID3D11Texture2D> output;
    ComPtr<ID3D11UnorderedAccessView> outputTarget;
    ComPtr<ID3D11ComputeShader> shader;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11SamplerState> sampler;
    DXGI_FORMAT uiFormat = DXGI_FORMAT_UNKNOWN;
    UINT renderWidth = 0;
    UINT renderHeight = 0;
    UINT displayWidth = 0;
    UINT displayHeight = 0;
    bool armed = false;
    bool copied = false;
    float maskGain = kMaskGain;
    bool showMask = false;
    std::string status = "off";
    std::string lastLogged;
};

Composite g_composite;

void Fail(const std::string& reason)
{
    g_composite.status = reason;
    if (reason != g_composite.lastLogged)
    {
        Log("upscale composite: " + reason);
        g_composite.lastLogged = reason;
    }
}

std::optional<D3D11_TEXTURE2D_DESC> TextureDesc(ID3D11Texture2D* texture)
{
    if (!texture)
    {
        return std::nullopt;
    }
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    return desc;
}

ComPtr<ID3D11Texture2D> BackBuffer()
{
    ComPtr<ID3D11Texture2D> back;
    if (IDXGISwapChain* swapchain = GameSwapchain())
    {
        swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(back.GetAddressOf()));
    }
    return back;
}

bool CompileShader(ID3D11Device* device)
{
    ComPtr<ID3DBlob> code;
    ComPtr<ID3DBlob> errors;
    if (FAILED(D3DCompile(kCompositeShader, sizeof(kCompositeShader) - 1, "ACUUpscaleComposite", nullptr, nullptr, "main",
            "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)))
    {
        Fail(std::string("shader failed to compile: ") + (errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?"));
        return false;
    }
    if (FAILED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_composite.shader)))
    {
        Fail("cannot create shader");
        return false;
    }
    return true;
}

bool EnsureSampler(ID3D11Device* device)
{
    if (g_composite.sampler.Get())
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
    if (FAILED(device->CreateSamplerState(&desc, &g_composite.sampler)))
    {
        Fail("cannot create sampler");
        return false;
    }
    return true;
}

bool EnsureConstants(ID3D11Device* device)
{
    if (g_composite.constants.Get())
    {
        return true;
    }
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = sizeof(CompositeParams);
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateBuffer(&desc, nullptr, &g_composite.constants)))
    {
        Fail("cannot create constants");
        return false;
    }
    return true;
}

bool EnsurePipeline(ID3D11Device* device)
{
    if (!g_composite.shader.Get() && !CompileShader(device))
    {
        return false;
    }
    return EnsureSampler(device) && EnsureConstants(device);
}

bool EnsureUiCopy(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& render)
{
    if (g_composite.uiCopy.Get() && g_composite.renderWidth == render.Width && g_composite.renderHeight == render.Height
        && g_composite.uiFormat == render.Format)
    {
        return true;
    }
    g_composite.uiCopy.Reset();
    g_composite.uiCopyView.Reset();
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = render.Width;
    desc.Height = render.Height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    // Same as inputCopy: a UNORM copy of 5 works whatever member of the RGBA8 group 5 is.
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    view.Texture2D.MipLevels = 1;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &g_composite.uiCopy))
        || FAILED(device->CreateShaderResourceView(g_composite.uiCopy.Get(), &view, &g_composite.uiCopyView)))
    {
        Fail("cannot create UI copy");
        return false;
    }
    g_composite.renderWidth = render.Width;
    g_composite.renderHeight = render.Height;
    g_composite.uiFormat = render.Format;
    return true;
}

bool EnsureOutput(ID3D11Device* device, UINT width, UINT height)
{
    if (g_composite.output.Get() && g_composite.displayWidth == width && g_composite.displayHeight == height)
    {
        return true;
    }
    g_composite.output.Reset();
    g_composite.outputTarget.Reset();
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &g_composite.output))
        || FAILED(device->CreateUnorderedAccessView(g_composite.output.Get(), nullptr, &g_composite.outputTarget)))
    {
        Fail("cannot create composite target");
        return false;
    }
    g_composite.displayWidth = width;
    g_composite.displayHeight = height;
    return true;
}

bool RefreshView(ID3D11Device* device, ID3D11Texture2D* texture, ComPtr<ID3D11Texture2D>& key, ComPtr<ID3D11ShaderResourceView>& view)
{
    if (key.Get() == texture && view.Get())
    {
        return true;
    }
    view.Reset();
    D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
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

bool IsBackBufferTarget(ID3D11RenderTargetView* view)
{
    if (!view)
    {
        return false;
    }
    ComPtr<ID3D11Resource> bound;
    view->GetResource(&bound);
    ComPtr<ID3D11Texture2D> boundTexture;
    const ComPtr<ID3D11Texture2D> back = BackBuffer();
    return back.Get() && SUCCEEDED(bound.As(&boundTexture)) && boundTexture.Get() == back.Get();
}

bool CheckBackBuffer(ID3D11Texture2D* back)
{
    if (!back)
    {
        Fail("no back buffer");
        return false;
    }
    D3D11_TEXTURE2D_DESC desc{};
    back->GetDesc(&desc);
    if (desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM || desc.Width != g_composite.displayWidth
        || desc.Height != g_composite.displayHeight)
    {
        Fail("back buffer is " + std::to_string(desc.Width) + "x" + std::to_string(desc.Height) + " format "
            + std::to_string(desc.Format) + ", want " + std::to_string(g_composite.displayWidth) + "x"
            + std::to_string(g_composite.displayHeight) + " format " + std::to_string(DXGI_FORMAT_R8G8B8A8_UNORM));
        return false;
    }
    return true;
}

bool WriteConstants(ID3D11DeviceContext* context)
{
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(g_composite.constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
    {
        Fail("cannot map constants");
        return false;
    }
    CompositeParams params{};
    params.invDisplay[0] = 1.0f / static_cast<float>(g_composite.displayWidth);
    params.invDisplay[1] = 1.0f / static_cast<float>(g_composite.displayHeight);
    params.maskGain = g_composite.maskGain;
    params.showMask = g_composite.showMask ? 1.0f : 0.0f;
    std::memcpy(mapped.pData, &params, sizeof(params));
    context->Unmap(g_composite.constants.Get(), 0);
    return true;
}

SavedCompute SaveCompute(ID3D11DeviceContext* context)
{
    SavedCompute saved;
    context->CSGetShader(&saved.shader, nullptr, nullptr);
    context->CSGetShaderResources(0, 3, saved.views);
    context->CSGetUnorderedAccessViews(0, 1, &saved.target);
    context->CSGetConstantBuffers(0, 1, &saved.constants);
    context->CSGetSamplers(0, 1, &saved.sampler);
    return saved;
}

void RestoreCompute(ID3D11DeviceContext* context, SavedCompute& saved)
{
    const UINT keep = UINT(-1);
    context->CSSetShader(saved.shader.Get(), nullptr, 0);
    context->CSSetShaderResources(0, 3, saved.views);
    context->CSSetUnorderedAccessViews(0, 1, &saved.target, &keep);
    ID3D11Buffer* constants = saved.constants.Get();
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
    if (saved.sampler)
    {
        saved.sampler->Release();
    }
}

void DispatchComposite(ID3D11DeviceContext* context)
{
    SavedCompute saved = SaveCompute(context);
    context->CSSetShader(g_composite.shader.Get(), nullptr, 0);
    ID3D11ShaderResourceView* views[3] = {g_composite.upscaledView.Get(), g_composite.uiCopyView.Get(), g_composite.preUiView.Get()};
    context->CSSetShaderResources(0, 3, views);
    ID3D11UnorderedAccessView* target = g_composite.outputTarget.Get();
    context->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
    ID3D11Buffer* constants = g_composite.constants.Get();
    context->CSSetConstantBuffers(0, 1, &constants);
    ID3D11SamplerState* sampler = g_composite.sampler.Get();
    context->CSSetSamplers(0, 1, &sampler);
    context->Dispatch((g_composite.displayWidth + kThreadGroupSize - 1) / kThreadGroupSize,
        (g_composite.displayHeight + kThreadGroupSize - 1) / kThreadGroupSize, 1);
    ID3D11ShaderResourceView* noViews[3] = {};
    context->CSSetShaderResources(0, 3, noViews);
    ID3D11UnorderedAccessView* noTarget = nullptr;
    context->CSSetUnorderedAccessViews(0, 1, &noTarget, nullptr);
    RestoreCompute(context, saved);
}

void MarkComposing()
{
    g_composite.status = "composing " + std::to_string(g_composite.renderWidth) + "x" + std::to_string(g_composite.renderHeight)
        + " -> " + std::to_string(g_composite.displayWidth) + "x" + std::to_string(g_composite.displayHeight);
}
}

namespace UpscaleComposite
{
void SetMaskOptions(float gain, bool showMask)
{
    g_composite.maskGain = gain;
    g_composite.showMask = showMask;
}

void Arm(ID3D11Texture2D* upscaled, ID3D11Texture2D* preUi, ID3D11Texture2D* sceneColor)
{
    g_composite.armed = false;
    g_composite.copied = false;
    if (!upscaled || !preUi || !sceneColor)
    {
        return;
    }
    const auto display = TextureDesc(upscaled);
    const auto render = TextureDesc(sceneColor);
    if (!display || !render)
    {
        return;
    }
    ComPtr<ID3D11Device> device;
    upscaled->GetDevice(&device);
    if (!device.Get() || !EnsurePipeline(device.Get()) || !EnsureUiCopy(device.Get(), *render)
        || !EnsureOutput(device.Get(), display->Width, display->Height)
        || !RefreshView(device.Get(), upscaled, g_composite.upscaled, g_composite.upscaledView)
        || !RefreshView(device.Get(), preUi, g_composite.preUi, g_composite.preUiView))
    {
        return;
    }
    g_composite.sceneColor = sceneColor;
    g_composite.armed = true;
}

void OnRenderTargets(ID3D11DeviceContext* context, UINT count, ID3D11RenderTargetView* const* views)
{
    if (!g_composite.armed || g_composite.copied || !context || count == 0 || !views)
    {
        return;
    }
    if (!IsBackBufferTarget(views[0]))
    {
        return;
    }
    context->CopyResource(g_composite.uiCopy.Get(), g_composite.sceneColor.Get());
    g_composite.copied = true;
}

void Compose(ID3D11DeviceContext* context)
{
    if (!g_composite.armed)
    {
        return;
    }
    const bool copied = g_composite.copied;
    g_composite.armed = false;
    g_composite.copied = false;
    if (!context)
    {
        Fail("no immediate context");
        return;
    }
    if (!copied)
    {
        Fail("no UI copy this frame");
        return;
    }
    const ComPtr<ID3D11Texture2D> back = BackBuffer();
    if (!CheckBackBuffer(back.Get()))
    {
        return;
    }
    if (!WriteConstants(context))
    {
        return;
    }
    DispatchComposite(context);
    context->CopyResource(back.Get(), g_composite.output.Get());
    MarkComposing();
}

void Reset()
{
    g_composite.upscaled.Reset();
    g_composite.preUi.Reset();
    g_composite.sceneColor.Reset();
    g_composite.upscaledView.Reset();
    g_composite.preUiView.Reset();
    g_composite.uiCopy.Reset();
    g_composite.uiCopyView.Reset();
    g_composite.output.Reset();
    g_composite.outputTarget.Reset();
    g_composite.uiFormat = DXGI_FORMAT_UNKNOWN;
    g_composite.renderWidth = 0;
    g_composite.renderHeight = 0;
    g_composite.displayWidth = 0;
    g_composite.displayHeight = 0;
    g_composite.armed = false;
    g_composite.copied = false;
    g_composite.status = "off";
}

std::string Status()
{
    return g_composite.status;
}
}
