#include "pch.h"

#include "CameraJitter.h"
#include "D3D11VtableIndices.h"
#include "FrameProbe.h"
#include "UpscaleMath.h"
#include "PluginRuntime.h"

#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

#include "Common_Plugins/Common_PluginSide.h"

using Microsoft::WRL::ComPtr;

namespace
{
namespace D = D3D11VtableIndices;

constexpr int kSpecPollFrames = 30;

struct Jitter
{
    float x = 0.0f;
    float y = 0.0f;
    UINT renderWidth = 0;
    UINT renderHeight = 0;
};

// Jitter moves the rasterizer by shifting the viewport origin of the scene passes, so it works for every
// draw path (including the G-buffer's Draw*Indirect) without knowing how the engine packs its matrices.
struct SharedJitter
{
    std::mutex mutex;
    Jitter jitter;
    std::map<ID3D11DeviceContext*, PixelOffset> applied;
    std::array<int, 6> reasons{};
    int jitteredPasses = 0;
};

enum Reason { kImmediate, kViewportSize, kNoDepth, kDepthSize, kDepthMultisampled, kScene };

ID3D11DeviceContext* g_immediate = nullptr;

SharedJitter g_shared;
std::atomic<bool> g_active{false};
void* g_originalRSSetViewports = nullptr;
void* g_originalOMSetRenderTargets = nullptr;
void* g_originalOMSetRenderTargetsAndUAVs = nullptr;
bool g_installed = false;
int g_framesUntilPoll = 0;
std::optional<PixelOffset> g_spec;
std::optional<PixelOffset> g_fileSpec;
std::atomic<bool> g_halton{false};
uint32_t g_haltonFrame = 0;

void CallRSSetViewports(ID3D11DeviceContext* self, UINT count, const D3D11_VIEWPORT* viewports)
{
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, const D3D11_VIEWPORT*);
    reinterpret_cast<Fn>(g_originalRSSetViewports)(self, count, viewports);
}

bool IsRenderSize(UINT width, UINT height, const Jitter& jitter)
{
    return width == jitter.renderWidth && height == jitter.renderHeight;
}

Reason ClassifyDepth(ID3D11DeviceContext* self, const Jitter& jitter)
{
    ComPtr<ID3D11DepthStencilView> depthView;
    self->OMGetRenderTargets(0, nullptr, &depthView);
    if (!depthView)
    {
        return kNoDepth;
    }
    ComPtr<ID3D11Resource> resource;
    depthView->GetResource(&resource);
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(resource.As(&texture)))
    {
        return kNoDepth;
    }
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    if (!IsRenderSize(desc.Width, desc.Height, jitter))
    {
        return kDepthSize;
    }
    // The UI layer has its own render-size depth with 2x MSAA; the scene depth is single-sample (AA off).
    return desc.SampleDesc.Count == 1 ? kScene : kDepthMultisampled;
}

// The scene geometry (G-buffer, forward passes) is recorded on deferred contexts; every render-size pass the
// immediate context runs with the scene depth bound is a full-screen composite that would shift the image again.
Reason ClassifyPass(ID3D11DeviceContext* self, const D3D11_VIEWPORT& viewport, const Jitter& jitter)
{
    if (self == g_immediate)
    {
        return kImmediate;
    }
    if (!IsRenderSize(static_cast<UINT>(viewport.Width), static_cast<UINT>(viewport.Height), jitter))
    {
        return kViewportSize;
    }
    return ClassifyDepth(self, jitter);
}

// Called after every game call that can change the viewport or the bound depth: re-derives the game's own
// viewport by removing what we added, then re-applies the offset this pass should have.
void ReconcileViewport(ID3D11DeviceContext* self)
{
    D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    UINT count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    self->RSGetViewports(&count, viewports);
    std::lock_guard lock(g_shared.mutex);
    PixelOffset& applied = g_shared.applied[self];
    if (count == 0)
    {
        applied = {};
        return;
    }
    const Reason reason = g_active.load() ? ClassifyPass(self, viewports[0], g_shared.jitter) : kImmediate;
    g_shared.reasons[reason] += g_active.load() ? 1 : 0;
    const PixelOffset wanted = reason == kScene ? PixelOffset{g_shared.jitter.x, g_shared.jitter.y} : PixelOffset{};
    if (wanted.x == applied.x && wanted.y == applied.y)
    {
        return;
    }
    for (UINT i = 0; i < count; ++i)
    {
        viewports[i].TopLeftX += wanted.x - applied.x;
        viewports[i].TopLeftY += wanted.y - applied.y;
    }
    g_shared.jitteredPasses += (wanted.x != 0.0f || wanted.y != 0.0f) ? 1 : 0;
    applied = wanted;
    CallRSSetViewports(self, count, viewports);
}

void STDMETHODCALLTYPE HookRSSetViewports(ID3D11DeviceContext* self, UINT count, const D3D11_VIEWPORT* viewports)
{
    CallRSSetViewports(self, count, viewports);
    {
        std::lock_guard lock(g_shared.mutex);
        g_shared.applied[self] = {};
    }
    ReconcileViewport(self);
}

void STDMETHODCALLTYPE HookOMSetRenderTargets(ID3D11DeviceContext* self, UINT count, ID3D11RenderTargetView* const* views, ID3D11DepthStencilView* depth)
{
    using Fn = decltype(&HookOMSetRenderTargets);
    reinterpret_cast<Fn>(g_originalOMSetRenderTargets)(self, count, views, depth);
    ReconcileViewport(self);
}

void STDMETHODCALLTYPE HookOMSetRenderTargetsAndUAVs(ID3D11DeviceContext* self, UINT count, ID3D11RenderTargetView* const* views, ID3D11DepthStencilView* depth,
    UINT uavStart, UINT uavCount, ID3D11UnorderedAccessView* const* uavs, const UINT* initialCounts)
{
    using Fn = decltype(&HookOMSetRenderTargetsAndUAVs);
    reinterpret_cast<Fn>(g_originalOMSetRenderTargetsAndUAVs)(self, count, views, depth, uavStart, uavCount, uavs, initialCounts);
    ReconcileViewport(self);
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
    g_originalOMSetRenderTargetsAndUAVs = vtable[D::OMSetRenderTargetsAndUnorderedAccessViews];
    return WriteVtableSlot(vtable, D::RSSetViewports, reinterpret_cast<void*>(&HookRSSetViewports))
        && WriteVtableSlot(vtable, D::OMSetRenderTargets, reinterpret_cast<void*>(&HookOMSetRenderTargets))
        && WriteVtableSlot(vtable, D::OMSetRenderTargetsAndUnorderedAccessViews, reinterpret_cast<void*>(&HookOMSetRenderTargetsAndUAVs));
}

std::optional<PixelOffset> ReadSpecFile()
{
    std::ifstream file(AbsolutePathInThisDLLDirectory("ACUUpscale-jitter.txt"));
    if (!file)
    {
        return std::nullopt;
    }
    std::stringstream text;
    text << file.rdbuf();
    return ParseJitterSpec(text.str());
}

std::string Describe(const std::optional<PixelOffset>& spec)
{
    return spec ? std::to_string(spec->x) + " " + std::to_string(spec->y) : "off";
}

void LogJitteredPasses()
{
    std::lock_guard lock(g_shared.mutex);
    const auto& r = g_shared.reasons;
    std::string line = "jittered scene passes in the last " + std::to_string(kSpecPollFrames) + " frames: "
        + std::to_string(g_shared.jitteredPasses) + "; immediate/viewportSize/noDepth/depthSize/depthMsaa/scene: "
        + std::to_string(r[0]) + "/" + std::to_string(r[1]) + "/" + std::to_string(r[2]) + "/" + std::to_string(r[3]) + "/"
        + std::to_string(r[4]) + "/" + std::to_string(r[5]);
    Log(line);
    g_shared.jitteredPasses = 0;
    g_shared.reasons = {};
}

void PollSpec()
{
    std::optional<PixelOffset> spec = ReadSpecFile();
    const bool changed = spec.has_value() != g_fileSpec.has_value()
        || (spec && (spec->x != g_fileSpec->x || spec->y != g_fileSpec->y));
    if (changed)
    {
        Log("jitter spec: " + Describe(spec));
    }
    else if (g_active.load())
    {
        LogJitteredPasses();
    }
    g_fileSpec = spec;
}

// FSR's Halton(2,3) sequence; native resolution, so 8 phases.
std::optional<PixelOffset> NextSpec()
{
    constexpr uint32_t kNativePhases = 8;
    return g_halton.load() ? std::optional<PixelOffset>(HaltonJitter(g_haltonFrame++, kNativePhases)) : g_fileSpec;
}

bool EnsureHooks()
{
    if (g_installed || FrameProbe::IsCapturing())
    {
        return g_installed;
    }
    g_installed = InstallHooks();
    Log(g_installed ? "jitter hooks installed on RSSetViewports/OMSetRenderTargets*" : "jitter hooks failed: no context or VirtualProtect");
    return g_installed;
}

std::optional<Jitter> CurrentJitter()
{
    IDXGISwapChain* swapchain = GameSwapchain();
    DXGI_SWAP_CHAIN_DESC desc{};
    if (!g_spec || !swapchain || FAILED(swapchain->GetDesc(&desc)))
    {
        return std::nullopt;
    }
    return Jitter{g_spec->x, g_spec->y, desc.BufferDesc.Width, desc.BufferDesc.Height};
}

void PublishFrame()
{
    std::optional<Jitter> jitter = CurrentJitter();
    if (!jitter || !EnsureHooks())
    {
        g_active.store(false);
        return;
    }
    std::lock_guard lock(g_shared.mutex);
    g_shared.jitter = *jitter;
    g_active.store(true);
}
}

namespace CameraJitter
{
void Tick()
{
    if (--g_framesUntilPoll <= 0)
    {
        PollSpec();
        g_framesUntilPoll = kSpecPollFrames;
    }
    g_spec = NextSpec();
    PublishFrame();
}

void SetHaltonMode(bool enabled)
{
    if (g_halton.exchange(enabled) != enabled)
    {
        Log(enabled ? "jitter: Halton sequence for FSR" : "jitter: Halton sequence off");
    }
}

std::optional<PixelOffset> FrameOffset()
{
    if (!g_active.load())
    {
        return std::nullopt;
    }
    std::lock_guard lock(g_shared.mutex);
    return PixelOffset{g_shared.jitter.x, g_shared.jitter.y};
}
}
