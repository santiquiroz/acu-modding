#include "pch.h"

#include "StripViewport.h"

#include "D3D11VtableIndices.h"
#include "FrameProbe.h"
#include "PluginRuntime.h"
#include "UpscaleMath.h"

#include <wrl/client.h>

#include <chrono>
#include <sstream>

using Microsoft::WRL::ComPtr;

namespace
{
namespace D = D3D11VtableIndices;

ID3D11DeviceContext* g_immediate = nullptr;
void* g_originalRSSetViewports = nullptr;
void* g_originalOMSetRenderTargets = nullptr;
bool g_installed = false;
bool g_installLogged = false;
bool g_backBuffer = false;
unsigned g_targetWidth = 0;
unsigned g_targetHeight = 0;
bool g_widenLogged = false;
// The resource is raw so ResizeBuffers does not encounter a retained reference.
ID3D11Resource* g_backBufferResource = nullptr;
unsigned g_backBufferWidth = 0;
unsigned g_backBufferHeight = 0;
bool g_costLogged = false;
double g_hookMicros = 0.0;
unsigned g_hookCalls = 0;
unsigned g_framesMeasured = 0;

void CallRSSetViewports(ID3D11DeviceContext* self, UINT count, const D3D11_VIEWPORT* viewports)
{
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, const D3D11_VIEWPORT*);
    reinterpret_cast<Fn>(g_originalRSSetViewports)(self, count, viewports);
}

void RefreshBackBuffer()
{
    g_backBufferResource = nullptr;
    g_backBufferWidth = 0;
    g_backBufferHeight = 0;
    IDXGISwapChain* swapchain = GameSwapchain();
    if (!swapchain)
    {
        return;
    }
    ComPtr<ID3D11Texture2D> backBuffer;
    if (FAILED(swapchain->GetBuffer(
            0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(backBuffer.GetAddressOf()))))
    {
        return;
    }
    D3D11_TEXTURE2D_DESC desc{};
    backBuffer->GetDesc(&desc);
    g_backBufferWidth = desc.Width;
    g_backBufferHeight = desc.Height;
    ComPtr<ID3D11Resource> resource;
    if (FAILED(backBuffer.As(&resource)))
    {
        g_backBufferWidth = 0;
        g_backBufferHeight = 0;
        return;
    }
    g_backBufferResource = resource.Get();
}

bool IsBackBuffer(ID3D11RenderTargetView* view)
{
    if (!view || !g_backBufferResource)
    {
        return false;
    }
    ComPtr<ID3D11Resource> bound;
    view->GetResource(&bound);
    return bound.Get() == g_backBufferResource;
}

void LogWidenedOnce(const D3D11_VIEWPORT& source)
{
    if (g_widenLogged)
    {
        return;
    }
    g_widenLogged = true;
    std::ostringstream line;
    line << "strip viewport: widened " << source.TopLeftX << "," << source.TopLeftY << " " << source.Width << "x"
         << source.Height << " to " << g_targetWidth << "x" << g_targetHeight;
    Log(line.str());
}

std::optional<ViewportRect> WidenedViewport(const D3D11_VIEWPORT& viewport)
{
    const ViewportRect source{viewport.TopLeftX, viewport.TopLeftY, viewport.Width, viewport.Height};
    return WidenCentralStrip(source, g_targetWidth, g_targetHeight);
}

void STDMETHODCALLTYPE HookRSSetViewports(ID3D11DeviceContext* self, UINT count, const D3D11_VIEWPORT* viewports)
{
    if (self == g_immediate && g_backBuffer && count >= 1 && viewports
        && count <= D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE)
    {
        if (WidenedViewport(viewports[0]))
        {
            D3D11_VIEWPORT widened[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
            for (UINT i = 0; i < count; ++i)
            {
                widened[i] = viewports[i];
            }
            widened[0].TopLeftX = 0.0f;
            widened[0].TopLeftY = 0.0f;
            widened[0].Width = static_cast<float>(g_targetWidth);
            widened[0].Height = static_cast<float>(g_targetHeight);
            LogWidenedOnce(viewports[0]);
            CallRSSetViewports(self, count, widened);
            return;
        }
    }
    CallRSSetViewports(self, count, viewports);
}

void AfterSetRenderTargets(
    ID3D11DeviceContext* self, UINT count, ID3D11RenderTargetView* const* views, ID3D11DepthStencilView* depth)
{
    g_backBuffer = false;
    if (count >= 1 && views)
    {
        if (IsBackBuffer(views[0]))
        {
            g_backBuffer = true;
            g_targetWidth = g_backBufferWidth;
            g_targetHeight = g_backBufferHeight;
        }
    }
    if (!g_backBuffer)
    {
        return;
    }
    D3D11_VIEWPORT current[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    UINT currentCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    self->RSGetViewports(&currentCount, current);
    if (currentCount >= 1 && WidenedViewport(current[0]))
    {
        self->RSSetViewports(currentCount, current);
    }
}

void STDMETHODCALLTYPE HookOMSetRenderTargets(
    ID3D11DeviceContext* self, UINT count, ID3D11RenderTargetView* const* views, ID3D11DepthStencilView* depth)
{
    using Fn = decltype(&HookOMSetRenderTargets);
    reinterpret_cast<Fn>(g_originalOMSetRenderTargets)(self, count, views, depth);
    if (self != g_immediate)
    {
        return;
    }
    if (!g_costLogged)
    {
        const auto started = std::chrono::steady_clock::now();
        AfterSetRenderTargets(self, count, views, depth);
        const auto elapsed = std::chrono::steady_clock::now() - started;
        g_hookMicros += std::chrono::duration<double, std::micro>(elapsed).count();
        ++g_hookCalls;
        return;
    }
    AfterSetRenderTargets(self, count, views, depth);
}

bool InstallHooks()
{
    ID3D11DeviceContext* context = GetImmediateContext();
    if (!context)
    {
        return false;
    }
    g_immediate = context;
    void** vtable = *reinterpret_cast<void***>(context);
    context->Release();
    g_originalRSSetViewports = vtable[D::RSSetViewports];
    g_originalOMSetRenderTargets = vtable[D::OMSetRenderTargets];
    return WriteVtableSlot(vtable, D::RSSetViewports, reinterpret_cast<void*>(&HookRSSetViewports))
        && WriteVtableSlot(vtable, D::OMSetRenderTargets, reinterpret_cast<void*>(&HookOMSetRenderTargets));
}

void InstallOnce()
{
    if (g_installed || g_installLogged || FrameProbe::IsCapturing())
    {
        return;
    }
    ID3D11DeviceContext* context = GetImmediateContext();
    if (!context)
    {
        return;
    }
    context->Release();
    g_installed = InstallHooks();
    g_installLogged = true;
    Log(g_installed ? "strip viewport: hooks installed" : "strip viewport: hooks failed: no context or VirtualProtect");
}

constexpr unsigned kCostFrames = 600;

void LogHookCostOnce()
{
    if (g_costLogged || ++g_framesMeasured < kCostFrames)
    {
        return;
    }
    std::ostringstream line;
    line << "strip viewport: " << (g_hookCalls / double(kCostFrames)) << " binds/frame, "
         << (g_hookMicros / kCostFrames) << " us/frame in the hook";
    Log(line.str());
    g_costLogged = true;
}
}

namespace StripViewport
{
void Tick()
{
    InstallOnce();
    if (!g_installed)
    {
        return;
    }
    RefreshBackBuffer();
    LogHookCostOnce();
}
}
