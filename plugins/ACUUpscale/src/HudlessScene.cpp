#include "pch.h"

#include "HudlessScene.h"

#include "PluginRuntime.h"

#include <d3dcompiler.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace
{
constexpr UINT kThreadGroupSize = 8;

constexpr char kHudlessShader[] = R"(
Texture2D<float4> Upscaled : register(t0);
Texture2D<float4> BeforeReshade : register(t1);
Texture2D<float4> Presented : register(t2);
RWTexture2D<float4> Target : register(u0);
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    float3 d = abs(BeforeReshade[id.xy].rgb - Upscaled[id.xy].rgb);
    float ui = max(d.r, max(d.g, d.b)) > 4.0 / 255.0 ? 1.0 : 0.0;
    Target[id.xy] = float4(lerp(Presented[id.xy].rgb, Upscaled[id.xy].rgb, ui), 1.0);
}
)";

struct SavedCompute
{
    ComPtr<ID3D11ComputeShader> shader;
    ID3D11ShaderResourceView* views[3] = {};
    ID3D11UnorderedAccessView* target = nullptr;
};

struct Hudless
{
    ComPtr<ID3D11Texture2D> upscaled;
    ComPtr<ID3D11ShaderResourceView> upscaledView;
    ComPtr<ID3D11Texture2D> before;
    ComPtr<ID3D11ShaderResourceView> beforeView;
    ComPtr<ID3D11Texture2D> presentedKey;
    ComPtr<ID3D11ShaderResourceView> presentedView;
    ComPtr<ID3D11Texture2D> targetKey;
    ComPtr<ID3D11UnorderedAccessView> targetView;
    ComPtr<ID3D11ComputeShader> shader;
    UINT width = 0;
    UINT height = 0;
    bool ready = false;
    std::string lastLogged;
};

Hudless g_hudless;

void Fail(const std::string& reason)
{
    if (reason != g_hudless.lastLogged)
    {
        Log("hudless scene: " + reason);
        g_hudless.lastLogged = reason;
    }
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

bool EnsureShader(ID3D11Device* device)
{
    if (g_hudless.shader.Get())
    {
        return true;
    }
    ComPtr<ID3DBlob> code;
    ComPtr<ID3DBlob> errors;
    if (FAILED(D3DCompile(kHudlessShader, sizeof(kHudlessShader) - 1, "ACUUpscaleHudless", nullptr, nullptr, "main",
            "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)))
    {
        Fail(std::string("shader failed to compile: ") + (errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?"));
        return false;
    }
    if (FAILED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_hudless.shader)))
    {
        Fail("cannot create shader");
        return false;
    }
    return true;
}

bool EnsureBefore(ID3D11Device* device, UINT width, UINT height)
{
    if (g_hudless.before.Get() && g_hudless.width == width && g_hudless.height == height)
    {
        return true;
    }
    g_hudless.before.Reset();
    g_hudless.beforeView.Reset();
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    view.Texture2D.MipLevels = 1;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &g_hudless.before))
        || FAILED(device->CreateShaderResourceView(g_hudless.before.Get(), &view, &g_hudless.beforeView)))
    {
        Fail("cannot create before-reshade copy");
        return false;
    }
    g_hudless.width = width;
    g_hudless.height = height;
    return true;
}

bool RefreshView(ID3D11Device* device, ID3D11Texture2D* texture, ComPtr<ID3D11Texture2D>& key,
    ComPtr<ID3D11ShaderResourceView>& view)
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

bool RefreshTarget(ID3D11Device* device, ID3D11Texture2D* target)
{
    if (g_hudless.targetKey.Get() == target && g_hudless.targetView.Get())
    {
        return true;
    }
    g_hudless.targetView.Reset();
    if (FAILED(device->CreateUnorderedAccessView(target, nullptr, &g_hudless.targetView)))
    {
        g_hudless.targetKey.Reset();
        Fail("cannot create target view");
        return false;
    }
    g_hudless.targetKey = target;
    return true;
}

bool CheckDisplay(ID3D11Texture2D* texture)
{
    if (!texture)
    {
        return false;
    }
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    return desc.Width == g_hudless.width && desc.Height == g_hudless.height && desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM;
}

SavedCompute SaveCompute(ID3D11DeviceContext* context)
{
    SavedCompute saved;
    context->CSGetShader(&saved.shader, nullptr, nullptr);
    context->CSGetShaderResources(0, 3, saved.views);
    context->CSGetUnorderedAccessViews(0, 1, &saved.target);
    return saved;
}

void RestoreCompute(ID3D11DeviceContext* context, SavedCompute& saved)
{
    const UINT keep = UINT(-1);
    context->CSSetShader(saved.shader.Get(), nullptr, 0);
    context->CSSetShaderResources(0, 3, saved.views);
    context->CSSetUnorderedAccessViews(0, 1, &saved.target, &keep);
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
}
}

namespace HudlessScene
{
void CaptureBeforeReshade(ID3D11DeviceContext* context, ID3D11Texture2D* upscaled)
{
    g_hudless.ready = false;
    if (!context || !upscaled)
    {
        return;
    }
    const ComPtr<ID3D11Texture2D> back = BackBuffer();
    if (!back.Get())
    {
        return;
    }
    D3D11_TEXTURE2D_DESC backDesc{};
    back->GetDesc(&backDesc);
    D3D11_TEXTURE2D_DESC upscaledDesc{};
    upscaled->GetDesc(&upscaledDesc);
    // The FSR output must already be at back buffer size; otherwise there is nothing to align the UI mask to.
    if (upscaledDesc.Width != backDesc.Width || upscaledDesc.Height != backDesc.Height)
    {
        return;
    }
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!device.Get() || !EnsureShader(device.Get()) || !EnsureBefore(device.Get(), backDesc.Width, backDesc.Height)
        || !RefreshView(device.Get(), upscaled, g_hudless.upscaled, g_hudless.upscaledView))
    {
        return;
    }
    context->CopyResource(g_hudless.before.Get(), back.Get());
    g_hudless.upscaled = upscaled;
    g_hudless.ready = true;
}

bool Build(ID3D11DeviceContext* context, ID3D11Texture2D* presented, ID3D11Texture2D* target)
{
    const bool had = g_hudless.ready;
    g_hudless.ready = false;
    if (!had || !context || !CheckDisplay(presented) || !CheckDisplay(target))
    {
        return false;
    }
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!device.Get() || !EnsureShader(device.Get())
        || !RefreshView(device.Get(), presented, g_hudless.presentedKey, g_hudless.presentedView) || !RefreshTarget(device.Get(), target))
    {
        return false;
    }
    SavedCompute saved = SaveCompute(context);
    context->CSSetShader(g_hudless.shader.Get(), nullptr, 0);
    ID3D11ShaderResourceView* views[3] = {g_hudless.upscaledView.Get(), g_hudless.beforeView.Get(), g_hudless.presentedView.Get()};
    context->CSSetShaderResources(0, 3, views);
    ID3D11UnorderedAccessView* uav = g_hudless.targetView.Get();
    context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    context->Dispatch((g_hudless.width + kThreadGroupSize - 1) / kThreadGroupSize,
        (g_hudless.height + kThreadGroupSize - 1) / kThreadGroupSize, 1);
    ID3D11ShaderResourceView* noViews[3] = {};
    context->CSSetShaderResources(0, 3, noViews);
    ID3D11UnorderedAccessView* noTarget = nullptr;
    context->CSSetUnorderedAccessViews(0, 1, &noTarget, nullptr);
    RestoreCompute(context, saved);
    return true;
}

void Reset()
{
    g_hudless.upscaled.Reset();
    g_hudless.upscaledView.Reset();
    g_hudless.before.Reset();
    g_hudless.beforeView.Reset();
    g_hudless.presentedKey.Reset();
    g_hudless.presentedView.Reset();
    g_hudless.targetKey.Reset();
    g_hudless.targetView.Reset();
    g_hudless.width = 0;
    g_hudless.height = 0;
    g_hudless.ready = false;
}
}
