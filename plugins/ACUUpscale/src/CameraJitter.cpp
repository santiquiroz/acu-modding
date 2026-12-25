#include "pch.h"

#include "CameraJitter.h"
#include "CameraBufferJitter.h"
#include "CameraConstants.h"
#include "D3D11VtableIndices.h"
#include "FrameProbe.h"
#include "UpscaleMath.h"
#include "PluginRuntime.h"
#include "SceneSize.h"

#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <vector>
#include <sstream>

#include "Common_Plugins/Common_PluginSide.h"

using Microsoft::WRL::ComPtr;

namespace
{
namespace D = D3D11VtableIndices;

constexpr int kSpecPollFrames = 30;
constexpr size_t kLagHistory = 4;
constexpr size_t kMaxTaggedLists = 512;

struct Jitter
{
    float x = 0.0f;
    float y = 0.0f;
    UINT renderWidth = 0;
    UINT renderHeight = 0;
};

// Jitter moves the rasterizer by shifting the viewport origin of the scene passes, so it works for every
// draw path (including the G-buffer's Draw*Indirect) without knowing how the engine packs its matrices.
// What a scene command list was drawn with: the jitter, and the camera read when its first scene pass was recorded.
struct SceneTag
{
    PixelOffset jitter;
    std::optional<Matrix16> viewProjection;
};

struct SharedJitter
{
    std::mutex mutex;
    Jitter jitter;
    std::map<ID3D11DeviceContext*, PixelOffset> applied;
    std::array<int, 7> reasons{};
    std::set<std::string> signatures;
    std::set<std::string> loggedSignatures;
    int jitteredPasses = 0;
    // A deferred context records with the jitter published when it recorded, which can be an earlier frame's;
    // tagging each command list keeps FSR on the jitter the image was actually drawn with.
    std::map<ID3D11DeviceContext*, SceneTag> recorded;
    std::map<ID3D11CommandList*, SceneTag> lists;
    std::optional<SceneTag> executed;
    bool mixed = false;
    std::array<PixelOffset, kLagHistory> published{};
    std::array<int, kLagHistory + 1> lags{};
    int mixedFrames = 0;
    bool sceneEvaluated = false;
    int lateUploads = 0;
    int lateLists = 0;
    int anyTargetUploads = 0;
    std::map<std::string, int> skippedTargets, jitteredTargets;
};

enum Reason { kImmediate, kViewportSize, kNoDepth, kDepthSize, kDepthMultisampled, kSingleTarget, kScene };

ID3D11DeviceContext* g_immediate = nullptr;

SharedJitter g_shared;
std::atomic<bool> g_active{false};
void* g_originalRSSetViewports = nullptr;
void* g_originalOMSetRenderTargets = nullptr;
void* g_originalOMSetRenderTargetsAndUAVs = nullptr;
void* g_originalFinishCommandList = nullptr;
void* g_originalExecuteCommandList = nullptr;
bool g_installed = false;
int g_framesUntilPoll = 0;
std::optional<PixelOffset> g_spec;
std::optional<PixelOffset> g_fileSpec;
uint32_t g_kindMask = 0xFFFFFFFF;
std::atomic<bool> g_halton{false};
std::atomic<bool> g_multipleTargetsOnly{false};
// Camera uploads often happen while the previous pass's target is still bound, so filtering by target left one
// main-camera upload per frame unjittered and broke the deferred lighting under any offset.
std::atomic<bool> g_anyTarget{true};
bool g_anyTargetLogged = true;
std::atomic<bool> g_fileConstantBuffer{false};  // "cb" token in ACUUpscale-jitter.txt
std::atomic<bool> g_fsrConstantBuffer{false};   // FSR "jitter" option
uint32_t g_haltonFrame = 0;

bool UseConstantBuffer()
{
    return g_fileConstantBuffer.load() || g_fsrConstantBuffer.load();
}

void CallRSSetViewports(ID3D11DeviceContext* self, UINT count, const D3D11_VIEWPORT* viewports)
{
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, const D3D11_VIEWPORT*);
    reinterpret_cast<Fn>(g_originalRSSetViewports)(self, count, viewports);
}

bool IsRenderSize(UINT width, UINT height, const Jitter& jitter)
{
    return width == jitter.renderWidth && height == jitter.renderHeight;
}

// Render-size check for camera uploads, keyed on the bound render target (not the viewport or depth).
// Called with g_shared.mutex already held; must not lock.
bool IsRenderSizeTarget(ID3D11DeviceContext* context, UINT renderWidth, UINT renderHeight, std::string& label)
{
    ComPtr<ID3D11RenderTargetView> rtv;
    context->OMGetRenderTargets(1, &rtv, nullptr);
    if (!rtv)
    {
        label = "none";
        return true;
    }
    ComPtr<ID3D11Resource> resource;
    rtv->GetResource(&resource);
    ComPtr<ID3D11Texture2D> texture;
    if (!resource || FAILED(resource.As(&texture)))
    {
        label = "other";
        return true;
    }
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    label = std::to_string(desc.Width) + "x" + std::to_string(desc.Height) + "s" + std::to_string(desc.SampleDesc.Count);
    return IsRenderScaleTarget(desc.Width, desc.Height, renderWidth, renderHeight);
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

std::vector<DXGI_FORMAT> RenderTargetFormats(ID3D11DeviceContext* self)
{
    ID3D11RenderTargetView* views[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
    self->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, views, nullptr);
    std::vector<DXGI_FORMAT> formats;
    for (ID3D11RenderTargetView* view : views)
    {
        if (!view)
        {
            continue;
        }
        D3D11_RENDER_TARGET_VIEW_DESC desc{};
        view->GetDesc(&desc);
        formats.push_back(desc.Format);
        view->Release();
    }
    return formats;
}

std::string Signature(const std::vector<DXGI_FORMAT>& formats)
{
    std::string text = std::to_string(formats.size()) + " RT:";
    for (DXGI_FORMAT format : formats)
    {
        text += " " + std::to_string(format);
    }
    return text;
}

// The G-buffer pass writes several targets at once; the experimental "mrt" spec jitters only those passes.
Reason FilterSceneTargets(ID3D11DeviceContext* self, Reason reason)
{
    if (reason != kScene)
    {
        return reason;
    }
    const std::vector<DXGI_FORMAT> formats = RenderTargetFormats(self);
    if (g_multipleTargetsOnly.load() && formats.size() < 2)
    {
        return kSingleTarget;
    }
    g_shared.signatures.insert(Signature(formats));
    return kScene;
}

void RecordScenePass(ID3D11DeviceContext* self, const PixelOffset& jitter)
{
    const auto found = g_shared.recorded.find(self);
    if (found == g_shared.recorded.end())
    {
        g_shared.recorded[self] = SceneTag{jitter, ReadCameraViewProjection()};
        return;
    }
    found->second.jitter = jitter;
}

// Called after every game call that can change the viewport or the bound depth: re-derives the game's own
// viewport by removing what we added, then re-applies the offset this pass should have.
void ReconcileViewport(ID3D11DeviceContext* self)
{
    std::lock_guard lock(g_shared.mutex);
    PixelOffset& applied = g_shared.applied[self];
    if (UseConstantBuffer() && applied.x == 0.0f && applied.y == 0.0f)
    {
        return;
    }
    D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    UINT count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    self->RSGetViewports(&count, viewports);
    if (count == 0)
    {
        applied = {};
        return;
    }
    const Reason reason = g_active.load() ? FilterSceneTargets(self, ClassifyPass(self, viewports[0], g_shared.jitter)) : kImmediate;
    g_shared.reasons[reason] += g_active.load() ? 1 : 0;
    const bool shiftViewport = reason == kScene && !UseConstantBuffer();
    const PixelOffset wanted = shiftViewport ? PixelOffset{g_shared.jitter.x, g_shared.jitter.y} : PixelOffset{};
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
    if (reason == kScene)
    {
        RecordScenePass(self, wanted);
    }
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
    if (self == g_immediate)
    {
        SceneSize::Observe(count, views, depth);
    }
    ReconcileViewport(self);
}

void STDMETHODCALLTYPE HookOMSetRenderTargetsAndUAVs(ID3D11DeviceContext* self, UINT count, ID3D11RenderTargetView* const* views, ID3D11DepthStencilView* depth,
    UINT uavStart, UINT uavCount, ID3D11UnorderedAccessView* const* uavs, const UINT* initialCounts)
{
    using Fn = decltype(&HookOMSetRenderTargetsAndUAVs);
    reinterpret_cast<Fn>(g_originalOMSetRenderTargetsAndUAVs)(self, count, views, depth, uavStart, uavCount, uavs, initialCounts);
    ReconcileViewport(self);
}

bool SameOffset(const PixelOffset& a, const PixelOffset& b)
{
    return a.x == b.x && a.y == b.y;
}

HRESULT STDMETHODCALLTYPE HookFinishCommandList(ID3D11DeviceContext* self, BOOL restore, ID3D11CommandList** list)
{
    using Fn = decltype(&HookFinishCommandList);
    const HRESULT result = reinterpret_cast<Fn>(g_originalFinishCommandList)(self, restore, list);
    std::lock_guard lock(g_shared.mutex);
    const auto found = g_shared.recorded.find(self);
    if (found == g_shared.recorded.end())
    {
        return result;
    }
    if (SUCCEEDED(result) && list && *list && g_shared.lists.size() < kMaxTaggedLists)
    {
        g_shared.lists[*list] = found->second;
    }
    g_shared.recorded.erase(found);
    if (!restore)
    {
        g_shared.applied[self] = {};
    }
    return result;
}

void NoteExecuted(const SceneTag& tag)
{
    if (g_shared.executed && !SameOffset(g_shared.executed->jitter, tag.jitter))
    {
        g_shared.mixed = true;
    }
    if (!g_shared.executed)
    {
        g_shared.executed = tag;
        return;
    }
    g_shared.executed->jitter = tag.jitter;
}

void STDMETHODCALLTYPE HookExecuteCommandList(ID3D11DeviceContext* self, ID3D11CommandList* list, BOOL restore)
{
    {
        std::lock_guard lock(g_shared.mutex);
        const auto found = g_shared.lists.find(list);
        if (found != g_shared.lists.end())
        {
            if (g_shared.sceneEvaluated)
            {
                ++g_shared.lateLists;
            }
            NoteExecuted(found->second);
            g_shared.lists.erase(found);
        }
    }
    using Fn = decltype(&HookExecuteCommandList);
    reinterpret_cast<Fn>(g_originalExecuteCommandList)(self, list, restore);
}

size_t LagOf(const PixelOffset& executed)
{
    for (size_t lag = 0; lag < kLagHistory; ++lag)
    {
        if (SameOffset(g_shared.published[lag], executed))
        {
            return lag;
        }
    }
    return kLagHistory;
}

// Called once per frame, before the next jitter is published: records how many frames behind the executed
// scene jitter was, then forgets it.
void CloseFrame()
{
    std::lock_guard lock(g_shared.mutex);
    if (g_shared.executed)
    {
        ++g_shared.lags[LagOf(g_shared.executed->jitter)];
    }
    g_shared.mixedFrames += g_shared.mixed ? 1 : 0;
    g_shared.executed.reset();
    g_shared.mixed = false;
    g_shared.sceneEvaluated = false;
    if (g_shared.lists.size() >= kMaxTaggedLists)
    {
        g_shared.lists.clear();
    }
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
    g_originalFinishCommandList = vtable[D::FinishCommandList];
    g_originalExecuteCommandList = vtable[D::ExecuteCommandList];
    return WriteVtableSlot(vtable, D::RSSetViewports, reinterpret_cast<void*>(&HookRSSetViewports))
        && WriteVtableSlot(vtable, D::FinishCommandList, reinterpret_cast<void*>(&HookFinishCommandList))
        && WriteVtableSlot(vtable, D::ExecuteCommandList, reinterpret_cast<void*>(&HookExecuteCommandList))
        && WriteVtableSlot(vtable, D::OMSetRenderTargets, reinterpret_cast<void*>(&HookOMSetRenderTargets))
        && WriteVtableSlot(vtable, D::OMSetRenderTargetsAndUnorderedAccessViews, reinterpret_cast<void*>(&HookOMSetRenderTargetsAndUAVs));
}

void ApplyKindMask(uint32_t mask)
{
    CameraBufferJitter::SetKindMask(mask);
    if (mask == g_kindMask)
    {
        return;
    }
    g_kindMask = mask;
    std::ostringstream line;
    line << "jitter kind mask: " << std::hex << mask;
    Log(line.str());
}

void ApplyAnyTarget(bool enabled)
{
    g_anyTarget.store(enabled);
    if (enabled == g_anyTargetLogged)
    {
        return;
    }
    g_anyTargetLogged = enabled;
    Log(enabled ? "jitter target filter: off (every camera upload)" : "jitter target filter: render-scale targets only");
}

std::optional<PixelOffset> ReadSpecFile()
{
    std::ifstream file(AbsolutePathInThisDLLDirectory("ACUUpscale-jitter.txt"));
    if (!file)
    {
        g_fileConstantBuffer.store(false);
        ApplyKindMask(0xFFFFFFFF);
        ApplyAnyTarget(true);
        return std::nullopt;
    }
    std::stringstream content;
    content << file.rdbuf();
    std::string text = content.str();
    const uint32_t kindMask = ExtractKindMask(text);
    ApplyKindMask(kindMask);
    const size_t sceneTarget = text.find("scenetarget");
    ApplyAnyTarget(sceneTarget == std::string::npos);
    if (sceneTarget != std::string::npos)
    {
        text.erase(sceneTarget, 11);
    }
    const size_t multipleTargets = text.find("mrt");
    g_multipleTargetsOnly.store(multipleTargets != std::string::npos);
    if (multipleTargets != std::string::npos)
    {
        text.erase(multipleTargets, 3);
    }
    const size_t constantBuffer = text.find("cb");
    g_fileConstantBuffer.store(constantBuffer != std::string::npos);
    if (constantBuffer != std::string::npos)
    {
        text.erase(constantBuffer, 2);
    }
    return ParseJitterSpec(text);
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
        + std::to_string(g_shared.jitteredPasses) + "; immediate/viewportSize/noDepth/depthSize/depthMsaa/singleTarget/scene: "
        + std::to_string(r[0]) + "/" + std::to_string(r[1]) + "/" + std::to_string(r[2]) + "/" + std::to_string(r[3]) + "/"
        + std::to_string(r[4]) + "/" + std::to_string(r[5]) + "/" + std::to_string(r[6]);
    const auto& l = g_shared.lags;
    line += "; executed jitter lag 0/1/2/3/none: " + std::to_string(l[0]) + "/" + std::to_string(l[1]) + "/" + std::to_string(l[2])
        + "/" + std::to_string(l[3]) + "/" + std::to_string(l[4]) + "; mixed frames: " + std::to_string(g_shared.mixedFrames);
    if (UseConstantBuffer())
    {
        line += "; cb jitter: " + CameraBufferJitter::TakeStats();
    }
    line += "; after the upscale: " + std::to_string(g_shared.lateUploads) + " immediate camera uploads left unjittered, "
        + std::to_string(g_shared.lateLists) + " jittered command lists executed";
    const auto formatTargets = [](const std::map<std::string, int>& targets, int any = 0) {
        std::string text = "{";
        bool first = true;
        if (any != 0)
        {
            text += "any " + std::to_string(any);
            first = false;
        }
        for (const auto& [label, count] : targets)
        {
            if (!first)
            {
                text += ", ";
            }
            first = false;
            text += label + " " + std::to_string(count);
        }
        text += "}";
        return text;
    };
    line += "; camera uploads by target: jittered " + formatTargets(g_shared.jitteredTargets, g_shared.anyTargetUploads) + " skipped "
        + formatTargets(g_shared.skippedTargets);
    Log(line);
    if (g_shared.signatures != g_shared.loggedSignatures)
    {
        std::string kinds = "jittered scene pass targets:";
        for (const std::string& signature : g_shared.signatures)
        {
            kinds += " [" + signature + "]";
        }
        Log(kinds);
        g_shared.loggedSignatures = g_shared.signatures;
    }
    g_shared.signatures.clear();
    g_shared.jitteredPasses = 0;
    g_shared.reasons = {};
    g_shared.lags = {};
    g_shared.mixedFrames = 0;
    g_shared.lateUploads = 0;
    g_shared.lateLists = 0;
    g_shared.anyTargetUploads = 0;
    g_shared.jitteredTargets.clear();
    g_shared.skippedTargets.clear();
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

uint32_t HaltonPhaseCount()
{
    constexpr uint32_t kNativePhases = 8;
    const auto render = SceneSize::Current();
    const auto display = SceneSize::Swapchain();
    if (!render || !display)
    {
        return kNativePhases;
    }
    return JitterPhaseCount(render->width, display->width);
}

// FSR's Halton(2,3) sequence; the phase count grows with the upscale ratio (8 at native).
std::optional<PixelOffset> NextSpec()
{
    return g_halton.load() ? std::optional<PixelOffset>(HaltonJitter(g_haltonFrame++, HaltonPhaseCount())) : g_fileSpec;
}

bool AcceptCameraTarget(const std::string& label, bool renderSize)
{
    if (renderSize)
    {
        ++g_shared.jitteredTargets[label];
        return true;
    }
    ++g_shared.skippedTargets[label];
    return false;
}

std::optional<ClipOffset> OffsetForCameraUpload(ID3D11DeviceContext* context)
{
    std::lock_guard lock(g_shared.mutex);
    if (!g_active.load() || !UseConstantBuffer())
    {
        return std::nullopt;
    }
    if (context == g_immediate && g_shared.sceneEvaluated)
    {
        ++g_shared.lateUploads;
        return std::nullopt;
    }
    if (g_anyTarget.load())
    {
        ++g_shared.anyTargetUploads;
    }
    else
    {
        std::string targetLabel;
        const bool renderSize = IsRenderSizeTarget(context, g_shared.jitter.renderWidth, g_shared.jitter.renderHeight, targetLabel);
        if (!AcceptCameraTarget(targetLabel, renderSize))
        {
            return std::nullopt;
        }
    }
    const PixelOffset jitter{g_shared.jitter.x, g_shared.jitter.y};
    if (context == g_immediate)
    {
        NoteExecuted(SceneTag{jitter, g_shared.executed ? std::nullopt : ReadCameraViewProjection()});
    }
    else
    {
        RecordScenePass(context, jitter);
    }
    return PixelToClipOffset(jitter, g_shared.jitter.renderWidth, g_shared.jitter.renderHeight);
}

bool EnsureHooks()
{
    if (!g_installed && !FrameProbe::IsCapturing())
    {
        g_installed = InstallHooks();
        Log(g_installed ? "jitter hooks installed on RSSetViewports/OMSetRenderTargets*" : "jitter hooks failed: no context or VirtualProtect");
    }
    if (g_installed && UseConstantBuffer())
    {
        CameraBufferJitter::Install(&OffsetForCameraUpload);
    }
    return g_installed;
}

std::optional<Jitter> CurrentJitter()
{
    const auto size = SceneSize::Current();
    if (!g_spec || !size)
    {
        return std::nullopt;
    }
    return Jitter{g_spec->x, g_spec->y, size->width, size->height};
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
    std::rotate(g_shared.published.rbegin(), g_shared.published.rbegin() + 1, g_shared.published.rend());
    g_shared.published[0] = {jitter->x, jitter->y};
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
    CloseFrame();
    g_spec = NextSpec();
    PublishFrame();
    if (const std::optional<Matrix16> projection = ReadCameraProjection())
    {
        CameraBufferJitter::SetProjectionScale(projection->m[0], projection->m[5]);
    }
    CameraBufferJitter::Tick();
}

void SetHaltonMode(bool enabled)
{
    if (g_halton.exchange(enabled) != enabled)
    {
        Log(enabled ? "jitter: Halton sequence for FSR" : "jitter: Halton sequence off");
    }
}

void SetConstantBufferMethod(bool enabled)
{
    if (g_fsrConstantBuffer.exchange(enabled) != enabled)
    {
        Log(enabled ? "jitter: constant buffer method" : "jitter: constant buffer method off");
    }
}

void NoteSceneEvaluated()
{
    std::lock_guard lock(g_shared.mutex);
    g_shared.sceneEvaluated = true;
}

std::optional<PixelOffset> FrameOffset()
{
    if (!g_active.load())
    {
        return std::nullopt;
    }
    std::lock_guard lock(g_shared.mutex);
    return g_shared.executed ? g_shared.executed->jitter : PixelOffset{g_shared.jitter.x, g_shared.jitter.y};
}

std::optional<Matrix16> FrameViewProjection()
{
    std::lock_guard lock(g_shared.mutex);
    return g_shared.executed ? g_shared.executed->viewProjection : std::nullopt;
}
}
