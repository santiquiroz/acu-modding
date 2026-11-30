#include "pch.h"

#include "MatrixHunt.h"

#include "CameraPatterns.h"
#include "D3D11VtableIndices.h"
#include "FrameProbe.h"
#include "PluginRuntime.h"
#include "SceneSize.h"
#include "UpscaleMath.h"

#include <d3d11_1.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <vector>

#include "ACU/basic_types.h"
#include "ACU/RenderValuesHolder.h"
#include "Common_Plugins/Common_PluginSide.h"

using Microsoft::WRL::ComPtr;

namespace
{
namespace D = D3D11VtableIndices;

constexpr int kTriggerPollFrames = 30;
constexpr int kCloseDelayFrames = 3;
constexpr size_t kMaxShadersPerStage = 8;
constexpr UINT kConstantBufferSlots = 14;
constexpr UINT kSrvSlots = 16;
constexpr UINT kMaxSnapshotBytes = 65536;
constexpr float kHuntTolerance = 1e-3f;
constexpr UINT kMaxDumpBytes = 1024;

enum class Phase { Idle, Collecting, Waiting };

struct Snapshot
{
    const char* stage;
    const char* type;
    UINT slot;
    UINT byteOffset;
    UINT bytes;
    const void* shader;
    ComPtr<ID3D11Buffer> staging;
};

struct Hunt
{
    std::mutex mutex;
    Phase phase = Phase::Idle;
    CameraSet camera{};
    std::vector<Snapshot> snapshots;
    std::set<const void*> photographedVs;
    std::set<const void*> photographedPs;
    int waitFrames = 0;
};

struct FinishedHunt
{
    CameraSet camera{};
    std::vector<Snapshot> snapshots;
    size_t vsCount = 0;
    size_t psCount = 0;
};

Hunt g_hunt;
std::atomic<bool> g_armed{false};
void* g_originalDraw = nullptr;
void* g_originalDrawIndexed = nullptr;
void* g_originalDrawInstanced = nullptr;
void* g_originalDrawIndexedInstanced = nullptr;
void* g_originalDrawIndexedInstancedIndirect = nullptr;
void* g_originalDrawInstancedIndirect = nullptr;
bool g_installed = false;
int g_framesUntilPoll = 0;

std::optional<CameraSet> ReadCamera()
{
    RenderValuesHolder* holder = RenderValuesHolder::GetSingleton();
    if (!holder)
    {
        return std::nullopt;
    }
    CameraSet camera{ToMatrix16(holder->matViewProjection), ToMatrix16(holder->matProjection),
        ToMatrix16(holder->matInvProjection), {}};
    const auto invViewProjection = Invert(camera.viewProjection);
    if (!invViewProjection)
    {
        return std::nullopt;
    }
    camera.invViewProjection = *invViewProjection;
    return camera;
}

void SnapshotBuffer(ID3D11DeviceContext* self, const char* stage, const char* type, UINT slot, ID3D11Buffer* source,
    UINT byteOffset, UINT byteLength, const void* shader)
{
    D3D11_BUFFER_DESC desc{};
    source->GetDesc(&desc);
    if (byteLength == 0 || byteOffset >= desc.ByteWidth)
    {
        return;
    }
    const UINT bytes = std::min({byteLength, desc.ByteWidth - byteOffset, kMaxSnapshotBytes});
    ComPtr<ID3D11Device> device;
    self->GetDevice(device.GetAddressOf());
    if (!device)
    {
        return;
    }
    D3D11_BUFFER_DESC stagingDesc{};
    stagingDesc.ByteWidth = bytes;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Buffer> staging;
    if (FAILED(device->CreateBuffer(&stagingDesc, nullptr, staging.GetAddressOf())))
    {
        return;
    }
    const D3D11_BOX box{byteOffset, 0, 0, byteOffset + bytes, 1, 1};
    self->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, source, 0, &box);
    g_hunt.snapshots.push_back({stage, type, slot, byteOffset, bytes, shader, staging});
}

void SnapshotConstantBuffer(ID3D11DeviceContext* self, const char* stage, UINT slot, ID3D11Buffer* buffer,
    UINT firstConstant, UINT constantCount, const void* shader)
{
    SnapshotBuffer(self, stage, "cb", slot, buffer, firstConstant * 16, constantCount * 16, shader);
}

void SnapshotVsConstants(ID3D11DeviceContext* self, ID3D11DeviceContext1* context1, const void* shader)
{
    ID3D11Buffer* buffers[kConstantBufferSlots] = {};
    if (!context1)
    {
        self->VSGetConstantBuffers(0, kConstantBufferSlots, buffers);
        for (UINT slot = 0; slot < kConstantBufferSlots; ++slot)
        {
            if (buffers[slot])
            {
                SnapshotBuffer(self, "vs", "cb", slot, buffers[slot], 0, UINT_MAX, shader);
                buffers[slot]->Release();
            }
        }
        return;
    }
    UINT first[kConstantBufferSlots] = {};
    UINT count[kConstantBufferSlots] = {};
    context1->VSGetConstantBuffers1(0, kConstantBufferSlots, buffers, first, count);
    for (UINT slot = 0; slot < kConstantBufferSlots; ++slot)
    {
        if (buffers[slot])
        {
            SnapshotConstantBuffer(self, "vs", slot, buffers[slot], first[slot], count[slot], shader);
            buffers[slot]->Release();
        }
    }
}

void SnapshotPsConstants(ID3D11DeviceContext* self, ID3D11DeviceContext1* context1, const void* shader)
{
    ID3D11Buffer* buffers[kConstantBufferSlots] = {};
    if (!context1)
    {
        self->PSGetConstantBuffers(0, kConstantBufferSlots, buffers);
        for (UINT slot = 0; slot < kConstantBufferSlots; ++slot)
        {
            if (buffers[slot])
            {
                SnapshotBuffer(self, "ps", "cb", slot, buffers[slot], 0, UINT_MAX, shader);
                buffers[slot]->Release();
            }
        }
        return;
    }
    UINT first[kConstantBufferSlots] = {};
    UINT count[kConstantBufferSlots] = {};
    context1->PSGetConstantBuffers1(0, kConstantBufferSlots, buffers, first, count);
    for (UINT slot = 0; slot < kConstantBufferSlots; ++slot)
    {
        if (buffers[slot])
        {
            SnapshotConstantBuffer(self, "ps", slot, buffers[slot], first[slot], count[slot], shader);
            buffers[slot]->Release();
        }
    }
}

void SnapshotShaderResources(ID3D11DeviceContext* self, const char* stage, ID3D11ShaderResourceView* const* views,
    const void* shader)
{
    for (UINT slot = 0; slot < kSrvSlots; ++slot)
    {
        ID3D11ShaderResourceView* view = views[slot];
        if (!view)
        {
            continue;
        }
        D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
        view->GetDesc(&desc);
        if (desc.ViewDimension != D3D11_SRV_DIMENSION_BUFFER && desc.ViewDimension != D3D11_SRV_DIMENSION_BUFFEREX)
        {
            continue;
        }
        ComPtr<ID3D11Resource> resource;
        view->GetResource(resource.GetAddressOf());
        ComPtr<ID3D11Buffer> buffer;
        if (!resource || FAILED(resource.As(&buffer)))
        {
            continue;
        }
        SnapshotBuffer(self, stage, "srv", slot, buffer.Get(), 0, UINT_MAX, shader);
    }
}

ComPtr<ID3D11DeviceContext1> AsContext1(ID3D11DeviceContext* self)
{
    ComPtr<ID3D11DeviceContext1> context1;
    if (FAILED(self->QueryInterface(IID_PPV_ARGS(context1.GetAddressOf()))))
    {
        return nullptr;
    }
    return context1;
}

void PhotographVs(ID3D11DeviceContext* self)
{
    ComPtr<ID3D11VertexShader> shader;
    self->VSGetShader(shader.GetAddressOf(), nullptr, nullptr);
    if (!shader || g_hunt.photographedVs.count(shader.Get()) != 0
        || g_hunt.photographedVs.size() >= kMaxShadersPerStage)
    {
        return;
    }
    g_hunt.photographedVs.insert(shader.Get());
    const ComPtr<ID3D11DeviceContext1> context1 = AsContext1(self);
    SnapshotVsConstants(self, context1.Get(), shader.Get());
    ID3D11ShaderResourceView* views[kSrvSlots] = {};
    self->VSGetShaderResources(0, kSrvSlots, views);
    SnapshotShaderResources(self, "vs", views, shader.Get());
    for (ID3D11ShaderResourceView* view : views)
    {
        if (view)
        {
            view->Release();
        }
    }
}

void PhotographPs(ID3D11DeviceContext* self)
{
    ComPtr<ID3D11PixelShader> shader;
    self->PSGetShader(shader.GetAddressOf(), nullptr, nullptr);
    if (!shader || g_hunt.photographedPs.count(shader.Get()) != 0
        || g_hunt.photographedPs.size() >= kMaxShadersPerStage)
    {
        return;
    }
    g_hunt.photographedPs.insert(shader.Get());
    const ComPtr<ID3D11DeviceContext1> context1 = AsContext1(self);
    SnapshotPsConstants(self, context1.Get(), shader.Get());
    ID3D11ShaderResourceView* views[kSrvSlots] = {};
    self->PSGetShaderResources(0, kSrvSlots, views);
    SnapshotShaderResources(self, "ps", views, shader.Get());
    for (ID3D11ShaderResourceView* view : views)
    {
        if (view)
        {
            view->Release();
        }
    }
}

bool IsGBufferPass(ID3D11DeviceContext* self)
{
    ID3D11RenderTargetView* views[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
    ID3D11DepthStencilView* depth = nullptr;
    self->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, views, &depth);
    size_t targets = 0;
    for (ID3D11RenderTargetView* view : views)
    {
        targets += view ? 1 : 0;
        if (view)
        {
            view->Release();
        }
    }
    const bool hasDepth = depth != nullptr;
    if (depth)
    {
        depth->Release();
    }
    return targets >= 4 && hasDepth;
}

bool IsSceneSizedRgba16f(ID3D11RenderTargetView* view)
{
    ComPtr<ID3D11Resource> resource;
    view->GetResource(resource.GetAddressOf());
    ComPtr<ID3D11Texture2D> texture;
    if (!resource || FAILED(resource.As(&texture)))
    {
        return false;
    }
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    return desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT && SceneSize::Matches(desc.Width, desc.Height);
}

bool IsLightPass(ID3D11DeviceContext* self)
{
    ID3D11RenderTargetView* views[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
    self->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, views, nullptr);
    ID3D11RenderTargetView* single = nullptr;
    size_t targets = 0;
    for (ID3D11RenderTargetView* view : views)
    {
        targets += view ? 1 : 0;
        single = view ? view : single;
    }
    const bool light = targets == 1 && single && IsSceneSizedRgba16f(single);
    for (ID3D11RenderTargetView* view : views)
    {
        if (view)
        {
            view->Release();
        }
    }
    return light;
}

void OnDraw(ID3D11DeviceContext* self)
{
    std::lock_guard lock(g_hunt.mutex);
    if (g_hunt.phase != Phase::Collecting)
    {
        return;
    }
    if (IsGBufferPass(self))
    {
        PhotographVs(self);
    }
    if (IsLightPass(self))
    {
        PhotographPs(self);
    }
}

void STDMETHODCALLTYPE HookDraw(ID3D11DeviceContext* self, UINT vertexCount, UINT startVertex)
{
    using Fn = decltype(&HookDraw);
    reinterpret_cast<Fn>(g_originalDraw)(self, vertexCount, startVertex);
    if (g_armed.load(std::memory_order_relaxed))
    {
        OnDraw(self);
    }
}

void STDMETHODCALLTYPE HookDrawIndexed(ID3D11DeviceContext* self, UINT indexCount, UINT startIndex, INT baseVertex)
{
    using Fn = decltype(&HookDrawIndexed);
    reinterpret_cast<Fn>(g_originalDrawIndexed)(self, indexCount, startIndex, baseVertex);
    if (g_armed.load(std::memory_order_relaxed))
    {
        OnDraw(self);
    }
}

void STDMETHODCALLTYPE HookDrawInstanced(ID3D11DeviceContext* self, UINT vertexCount, UINT instances, UINT startVertex,
    UINT startInstance)
{
    using Fn = decltype(&HookDrawInstanced);
    reinterpret_cast<Fn>(g_originalDrawInstanced)(self, vertexCount, instances, startVertex, startInstance);
    if (g_armed.load(std::memory_order_relaxed))
    {
        OnDraw(self);
    }
}

void STDMETHODCALLTYPE HookDrawIndexedInstanced(ID3D11DeviceContext* self, UINT indexCount, UINT instances,
    UINT startIndex, INT baseVertex, UINT startInstance)
{
    using Fn = decltype(&HookDrawIndexedInstanced);
    reinterpret_cast<Fn>(g_originalDrawIndexedInstanced)(self, indexCount, instances, startIndex, baseVertex, startInstance);
    if (g_armed.load(std::memory_order_relaxed))
    {
        OnDraw(self);
    }
}

void STDMETHODCALLTYPE HookDrawIndexedInstancedIndirect(ID3D11DeviceContext* self, ID3D11Buffer* args, UINT offset)
{
    using Fn = decltype(&HookDrawIndexedInstancedIndirect);
    reinterpret_cast<Fn>(g_originalDrawIndexedInstancedIndirect)(self, args, offset);
    if (g_armed.load(std::memory_order_relaxed))
    {
        OnDraw(self);
    }
}

void STDMETHODCALLTYPE HookDrawInstancedIndirect(ID3D11DeviceContext* self, ID3D11Buffer* args, UINT offset)
{
    using Fn = decltype(&HookDrawInstancedIndirect);
    reinterpret_cast<Fn>(g_originalDrawInstancedIndirect)(self, args, offset);
    if (g_armed.load(std::memory_order_relaxed))
    {
        OnDraw(self);
    }
}

bool InstallHooks()
{
    ID3D11DeviceContext* context = GetImmediateContext();
    if (!context)
    {
        return false;
    }
    void** vtable = *reinterpret_cast<void***>(context);
    context->Release();
    g_originalDraw = vtable[D::Draw];
    g_originalDrawIndexed = vtable[D::DrawIndexed];
    g_originalDrawInstanced = vtable[D::DrawInstanced];
    g_originalDrawIndexedInstanced = vtable[D::DrawIndexedInstanced];
    g_originalDrawIndexedInstancedIndirect = vtable[D::DrawIndexedInstancedIndirect];
    g_originalDrawInstancedIndirect = vtable[D::DrawInstancedIndirect];
    return WriteVtableSlot(vtable, D::Draw, reinterpret_cast<void*>(&HookDraw))
        && WriteVtableSlot(vtable, D::DrawIndexed, reinterpret_cast<void*>(&HookDrawIndexed))
        && WriteVtableSlot(vtable, D::DrawInstanced, reinterpret_cast<void*>(&HookDrawInstanced))
        && WriteVtableSlot(vtable, D::DrawIndexedInstanced, reinterpret_cast<void*>(&HookDrawIndexedInstanced))
        && WriteVtableSlot(vtable, D::DrawIndexedInstancedIndirect, reinterpret_cast<void*>(&HookDrawIndexedInstancedIndirect))
        && WriteVtableSlot(vtable, D::DrawInstancedIndirect, reinterpret_cast<void*>(&HookDrawInstancedIndirect));
}

bool EnsureHooks()
{
    if (g_installed || FrameProbe::IsCapturing())
    {
        return g_installed;
    }
    g_installed = InstallHooks();
    Log(g_installed ? "hunt hooks installed on Draw*" : "hunt hooks failed: no context or VirtualProtect");
    return g_installed;
}

bool ConsumeTrigger()
{
    const auto trigger = AbsolutePathInThisDLLDirectory("ACUUpscale-hunt.txt");
    std::error_code error;
    if (!std::filesystem::exists(trigger, error))
    {
        return false;
    }
    std::filesystem::remove(trigger, error);
    return true;
}

bool IsIdle()
{
    std::lock_guard lock(g_hunt.mutex);
    return g_hunt.phase == Phase::Idle;
}

void PollTrigger()
{
    if (!IsIdle() || !ConsumeTrigger() || !EnsureHooks())
    {
        return;
    }
    const std::optional<CameraSet> camera = ReadCamera();
    if (!camera)
    {
        Log("hunt: no camera matrices");
        return;
    }
    {
        std::lock_guard lock(g_hunt.mutex);
        g_hunt.camera = *camera;
        g_hunt.phase = Phase::Collecting;
    }
    g_armed.store(true);
    Log("hunt: armed");
}

std::string FormatHits(const std::vector<PatternHit>& hits)
{
    std::string text;
    for (const PatternHit& hit : hits)
    {
        text += (text.empty() ? "" : " ") + hit.pattern + "@" + std::to_string(hit.floatOffset)
            + (hit.transposed ? "(T)" : "");
    }
    return text;
}

std::string OffsetsOf(std::span<const float> floats, float value)
{
    std::string text;
    size_t shown = 0;
    for (size_t i = 0; i < floats.size() && shown < 6; ++i)
    {
        if (std::fabs(floats[i] - value) <= 1e-4f * std::max(1.0f, std::fabs(value)))
        {
            text += (shown++ ? "," : "") + std::to_string(i);
        }
    }
    return text.empty() ? "-" : text;
}

// Separates "the copy came back empty" from "the matrix is not there", and finds P00/P11 stored apart.
std::string DescribeContent(std::span<const float> floats, const Matrix16& projection)
{
    size_t nonzero = 0;
    float largest = 0.0f;
    for (float value : floats)
    {
        nonzero += value != 0.0f ? 1 : 0;
        largest = std::isfinite(value) ? std::max(largest, std::fabs(value)) : largest;
    }
    std::ostringstream text;
    text << "nonzero " << nonzero << "/" << floats.size() << " maxabs " << largest << " p00@" << OffsetsOf(floats, projection.m[0])
         << " p11@" << OffsetsOf(floats, projection.m[5]) << " first";
    for (size_t i = 0; i < floats.size() && i < 8; ++i)
    {
        text << " " << floats[i];
    }
    return text.str();
}

std::string JoinFloats(std::span<const float> floats)
{
    std::ostringstream text;
    text.precision(7);
    for (float value : floats)
    {
        text << " " << value;
    }
    return text.str();
}

void DumpOnce(const Snapshot& snapshot, std::span<const float> floats, std::set<std::string>& dumped)
{
    if (snapshot.bytes > kMaxDumpBytes)
    {
        return;
    }
    const std::string values = JoinFloats(floats);
    if (!dumped.insert(std::string(snapshot.type) + std::to_string(snapshot.slot) + values).second)
    {
        return;
    }
    Log("hunt-dump: " + std::string(snapshot.stage) + " " + snapshot.type + " slot " + std::to_string(snapshot.slot) + ":"
        + values);
}

void LogCamera(const char* label, const CameraSet& camera)
{
    Log(std::string("hunt-camera ") + label + " vp:" + JoinFloats(camera.viewProjection.m) + " | p:"
        + JoinFloats(camera.projection.m) + " | invp:" + JoinFloats(camera.invProjection.m));
}

void FinishSnapshot(ID3D11DeviceContext* context, const Snapshot& snapshot, const CameraSet& camera, size_t& withPatterns,
    std::set<std::string>& dumped)
{
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(snapshot.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)) || !mapped.pData)
    {
        std::ostringstream line;
        line << "hunt: map failed " << snapshot.stage << " " << snapshot.type << " slot " << snapshot.slot;
        Log(line.str());
        return;
    }
    const std::span<const float> floats(static_cast<const float*>(mapped.pData), snapshot.bytes / sizeof(float));
    const std::vector<PatternHit> hits = FindCameraPatterns(floats, camera, kHuntTolerance);
    const std::string content = DescribeContent(floats, camera.projection);
    DumpOnce(snapshot, floats, dumped);
    context->Unmap(snapshot.staging.Get(), 0);
    withPatterns += hits.empty() ? 0 : 1;
    std::ostringstream line;
    line << "hunt: " << snapshot.stage << " " << snapshot.type << " slot " << snapshot.slot << " offset "
        << snapshot.byteOffset << " bytes " << snapshot.bytes << " shader 0x" << std::hex
        << reinterpret_cast<uintptr_t>(snapshot.shader) << std::dec << ": " << content
        << (hits.empty() ? "" : " | " + FormatHits(hits));
    Log(line.str());
}

void FinishHunt(FinishedHunt& finished)
{
    ID3D11DeviceContext* context = GetImmediateContext();
    if (!context)
    {
        Log("hunt: no immediate context");
        return;
    }
    // Camera when armed vs now: tells a one-frame lag apart from a different matrix.
    LogCamera("armed", finished.camera);
    if (const std::optional<CameraSet> now = ReadCamera())
    {
        LogCamera("now", *now);
    }
    size_t withPatterns = 0;
    std::set<std::string> dumped;
    for (const Snapshot& snapshot : finished.snapshots)
    {
        FinishSnapshot(context, snapshot, finished.camera, withPatterns, dumped);
    }
    context->Release();
    std::ostringstream done;
    done << "hunt: done, " << finished.snapshots.size() << " buffers from " << finished.vsCount << " VS and "
        << finished.psCount << " PS, " << withPatterns << " with camera patterns";
    Log(done.str());
}

void AdvanceHunt();
}

namespace MatrixHunt
{
void Tick()
{
    // Advance first: a hunt armed by this Tick has to collect until the next one.
    AdvanceHunt();
    if (--g_framesUntilPoll <= 0)
    {
        PollTrigger();
        g_framesUntilPoll = kTriggerPollFrames;
    }
}
}

namespace
{
void AdvanceHunt()
{
    std::optional<FinishedHunt> finished;
    {
        std::lock_guard lock(g_hunt.mutex);
        if (g_hunt.phase == Phase::Collecting)
        {
            g_hunt.phase = Phase::Waiting;
            g_hunt.waitFrames = kCloseDelayFrames;
            g_armed.store(false);
        }
        else if (g_hunt.phase == Phase::Waiting && --g_hunt.waitFrames <= 0)
        {
            FinishedHunt done;
            done.camera = g_hunt.camera;
            done.snapshots = std::move(g_hunt.snapshots);
            done.vsCount = g_hunt.photographedVs.size();
            done.psCount = g_hunt.photographedPs.size();
            finished = std::move(done);
            g_hunt.snapshots = {};
            g_hunt.photographedVs.clear();
            g_hunt.photographedPs.clear();
            g_hunt.phase = Phase::Idle;
        }
    }
    if (finished)
    {
        FinishHunt(*finished);
    }
}
}
