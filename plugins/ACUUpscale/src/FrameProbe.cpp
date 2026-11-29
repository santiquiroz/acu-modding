#include "pch.h"

#include "FrameProbe.h"
#include "ProbeFormat.h"
#include "D3D11VtableIndices.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>

#include "ACU/HasSwapchain.h"
#include "ACU/RenderValuesHolder.h"
#include "Common_Plugins/Common_PluginSide.h"

namespace
{
constexpr size_t kMaxVtableSlots = 160;
constexpr float kMatrixTolerance = 1e-3f;
constexpr int kNoResource = -1;

struct MatrixSet
{
    Matrix16 projection{};
    Matrix16 viewProjection{};
    Matrix16 invProjection{};
};

struct ContextState
{
    std::array<int, 8> rtIds{};
    int dsvId = kNoResource;
    Viewport viewport{};
    std::array<int, 8> psSrvIds{};
    int psShaderId = kNoResource;
    std::optional<PassRecord> current;

    ContextState() { Reset(); }
    void Reset()
    {
        rtIds.fill(kNoResource);
        psSrvIds.fill(kNoResource);
        dsvId = kNoResource;
        viewport = {};
        psShaderId = kNoResource;
    }
};

struct MappedBuffer
{
    const void* data;
    uint32_t size;
    int bufferId;
};

struct CaptureState
{
    std::mutex mutex;
    std::map<uintptr_t, int> contextIndex;
    std::map<int, ContextState> contexts;
    std::map<const void*, int> resourceIds;
    std::map<int, TextureInfo> resources;
    std::map<const void*, int> shaderIds;
    std::map<std::pair<const void*, UINT>, MappedBuffer> mapped;
    std::set<int> matchedBuffers;
    std::vector<std::string> rows;
    std::vector<PassRecord> passes;
    int nextPassIndex = 0;
    int constantBufferUpdates = 0;
    MatrixSet matricesAtStart;
};

std::atomic<bool> g_capturing{false};
void* g_originals[kMaxVtableSlots] = {};
void** g_patchedVtable = nullptr;
std::vector<size_t> g_patchedSlots;
std::atomic<CaptureState*> g_capture{nullptr};

void Log(const std::string& line)
{
    std::ofstream(AbsolutePathInThisDLLDirectory("ACUUpscale.log"), std::ios::app) << line << "\n";
}

template <typename Fn>
Fn Original(size_t slot)
{
    return reinterpret_cast<Fn>(g_originals[slot]);
}

Matrix16 ToMatrix16(const Matrix4f& source)
{
    static_assert(sizeof(Matrix4f) == sizeof(float) * 16);
    Matrix16 result{};
    std::memcpy(result.m, &source, sizeof(result.m));
    return result;
}

std::optional<MatrixSet> ReadCameraMatrices()
{
    RenderValuesHolder* holder = RenderValuesHolder::GetSingleton();
    if (!holder)
    {
        return std::nullopt;
    }
    return MatrixSet{ToMatrix16(holder->matProjection), ToMatrix16(holder->matViewProjection),
        ToMatrix16(holder->matInvProjection)};
}

TextureInfo DescribeResource(ID3D11Resource* resource)
{
    D3D11_RESOURCE_DIMENSION dimension{};
    resource->GetType(&dimension);
    if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
    {
        D3D11_TEXTURE2D_DESC desc{};
        static_cast<ID3D11Texture2D*>(resource)->GetDesc(&desc);
        return {desc.Width, desc.Height, static_cast<uint32_t>(desc.Format), desc.SampleDesc.Count, desc.MipLevels,
            desc.BindFlags};
    }
    if (dimension == D3D11_RESOURCE_DIMENSION_BUFFER)
    {
        D3D11_BUFFER_DESC desc{};
        static_cast<ID3D11Buffer*>(resource)->GetDesc(&desc);
        return {desc.ByteWidth, 0, 0, 1, 1, desc.BindFlags};
    }
    if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE3D)
    {
        D3D11_TEXTURE3D_DESC desc{};
        static_cast<ID3D11Texture3D*>(resource)->GetDesc(&desc);
        return {desc.Width, desc.Height, static_cast<uint32_t>(desc.Format), 1, desc.MipLevels, desc.BindFlags};
    }
    return {};
}

// --- recording, always called with g_capture->mutex held ---------------------

int ResourceId(CaptureState& capture, ID3D11Resource* resource)
{
    if (!resource)
    {
        return kNoResource;
    }
    auto found = capture.resourceIds.find(resource);
    if (found != capture.resourceIds.end())
    {
        return found->second;
    }
    const int id = static_cast<int>(capture.resourceIds.size());
    capture.resourceIds[resource] = id;
    capture.resources[id] = DescribeResource(resource);
    return id;
}

int ViewResourceId(CaptureState& capture, ID3D11View* view)
{
    if (!view)
    {
        return kNoResource;
    }
    ID3D11Resource* resource = nullptr;
    view->GetResource(&resource);
    const int id = ResourceId(capture, resource);
    if (resource)
    {
        resource->Release();
    }
    return id;
}

int ShaderId(CaptureState& capture, const void* shader)
{
    if (!shader)
    {
        return kNoResource;
    }
    auto [it, inserted] = capture.shaderIds.try_emplace(shader, static_cast<int>(capture.shaderIds.size()));
    return it->second;
}

int ContextIndex(CaptureState& capture, ID3D11DeviceContext* context)
{
    const auto key = reinterpret_cast<uintptr_t>(context);
    auto [it, inserted] = capture.contextIndex.try_emplace(key, static_cast<int>(capture.contextIndex.size()) + 1);
    return it->second;
}

ContextState& StateOf(CaptureState& capture, ID3D11DeviceContext* context)
{
    return capture.contexts[ContextIndex(capture, context)];
}

void FlushPass(CaptureState& capture, ContextState& state)
{
    if (!state.current)
    {
        return;
    }
    capture.rows.push_back("pass," + FormatPassRow(*state.current, capture.resources));
    capture.passes.push_back(*state.current);
    state.current.reset();
}

void AddRow(CaptureState& capture, ID3D11DeviceContext* context, const std::string& row)
{
    FlushPass(capture, StateOf(capture, context));
    capture.rows.push_back(row + ",ctx=" + std::to_string(ContextIndex(capture, context)));
}

std::vector<int> BoundIds(const std::array<int, 8>& ids)
{
    std::vector<int> result;
    std::copy_if(ids.begin(), ids.end(), std::back_inserter(result), [](int id) { return id != kNoResource; });
    return result;
}

void CountWork(CaptureState& capture, ID3D11DeviceContext* context, bool isDispatch)
{
    ContextState& state = StateOf(capture, context);
    const PassKey key{state.rtIds, state.dsvId, state.viewport,
        static_cast<uintptr_t>(ContextIndex(capture, context))};
    if (!state.current || !SamePass(state.current->key, key))
    {
        FlushPass(capture, state);
        state.current = PassRecord{capture.nextPassIndex++, key, 0, 0, BoundIds(state.psSrvIds), state.psShaderId};
    }
    (isDispatch ? state.current->dispatches : state.current->draws) += 1;
}

void ScanForMatrices(CaptureState& capture, ID3D11DeviceContext* context, int bufferId, const void* data, uint32_t size)
{
    capture.constantBufferUpdates += 1;
    const std::span<const float> floats(static_cast<const float*>(data), size / sizeof(float));
    const std::pair<const char*, const Matrix16*> targets[] = {
        {"projection", &capture.matricesAtStart.projection},
        {"viewProjection", &capture.matricesAtStart.viewProjection},
        {"invProjection", &capture.matricesAtStart.invProjection}};
    for (const auto& [name, matrix] : targets)
    {
        if (auto match = FindMatrix(floats, *matrix, kMatrixTolerance))
        {
            capture.matchedBuffers.insert(bufferId);
            std::ostringstream row;
            row << "cbmatch," << bufferId << "," << size << "," << match->floatOffset << "," << name << ","
                << (match->transposed ? 1 : 0);
            AddRow(capture, context, row.str());
        }
    }
}

bool IsConstantBuffer(CaptureState& capture, int resourceId)
{
    auto found = capture.resources.find(resourceId);
    return found != capture.resources.end() && found->second.height == 0 &&
           (found->second.bindFlags & D3D11_BIND_CONSTANT_BUFFER) != 0;
}

void NoteConstantBufferBinding(CaptureState& capture, ID3D11DeviceContext* context, const char* stage, UINT startSlot,
    UINT count, ID3D11Buffer* const* buffers)
{
    for (UINT i = 0; buffers && i < count; ++i)
    {
        const int id = ResourceId(capture, buffers[i]);
        if (capture.matchedBuffers.count(id))
        {
            AddRow(capture, context, std::string(stage) + "_cb," + std::to_string(startSlot + i) + "," + std::to_string(id));
        }
    }
}

template <typename Action>
void Record(Action&& action)
{
    CaptureState* capture = g_capture.load();
    if (!g_capturing.load() || !capture)
    {
        return;
    }
    std::lock_guard lock(capture->mutex);
    action(*capture);
}

std::string ListViewIds(CaptureState& capture, UINT count, ID3D11View* const* views)
{
    std::string result;
    for (UINT i = 0; views && i < count; ++i)
    {
        result += (i ? " " : "") + std::to_string(ViewResourceId(capture, views[i]));
    }
    return result;
}

// --- hooks ---------------------------------------------------------------------

namespace D = D3D11VtableIndices;

void STDMETHODCALLTYPE HookVSSetConstantBuffers(ID3D11DeviceContext* self, UINT start, UINT count, ID3D11Buffer* const* buffers)
{
    Record([&](CaptureState& c) { NoteConstantBufferBinding(c, self, "vs", start, count, buffers); });
    Original<decltype(&HookVSSetConstantBuffers)>(D::VSSetConstantBuffers)(self, start, count, buffers);
}

void STDMETHODCALLTYPE HookPSSetConstantBuffers(ID3D11DeviceContext* self, UINT start, UINT count, ID3D11Buffer* const* buffers)
{
    Record([&](CaptureState& c) { NoteConstantBufferBinding(c, self, "ps", start, count, buffers); });
    Original<decltype(&HookPSSetConstantBuffers)>(D::PSSetConstantBuffers)(self, start, count, buffers);
}

void STDMETHODCALLTYPE HookPSSetShaderResources(ID3D11DeviceContext* self, UINT start, UINT count, ID3D11ShaderResourceView* const* views)
{
    Record([&](CaptureState& c) {
        ContextState& state = StateOf(c, self);
        for (UINT i = 0; views && i < count && start + i < state.psSrvIds.size(); ++i)
        {
            state.psSrvIds[start + i] = ViewResourceId(c, views[i]);
        }
    });
    Original<decltype(&HookPSSetShaderResources)>(D::PSSetShaderResources)(self, start, count, views);
}

void STDMETHODCALLTYPE HookPSSetShader(ID3D11DeviceContext* self, ID3D11PixelShader* shader, ID3D11ClassInstance* const* instances, UINT count)
{
    Record([&](CaptureState& c) { StateOf(c, self).psShaderId = ShaderId(c, shader); });
    Original<decltype(&HookPSSetShader)>(D::PSSetShader)(self, shader, instances, count);
}

void STDMETHODCALLTYPE HookDrawIndexed(ID3D11DeviceContext* self, UINT count, UINT start, INT base)
{
    Record([&](CaptureState& c) { CountWork(c, self, false); });
    Original<decltype(&HookDrawIndexed)>(D::DrawIndexed)(self, count, start, base);
}

void STDMETHODCALLTYPE HookDraw(ID3D11DeviceContext* self, UINT count, UINT start)
{
    Record([&](CaptureState& c) { CountWork(c, self, false); });
    Original<decltype(&HookDraw)>(D::Draw)(self, count, start);
}

void STDMETHODCALLTYPE HookDrawIndexedInstanced(ID3D11DeviceContext* self, UINT count, UINT instances, UINT start, INT base, UINT startInstance)
{
    Record([&](CaptureState& c) { CountWork(c, self, false); });
    Original<decltype(&HookDrawIndexedInstanced)>(D::DrawIndexedInstanced)(self, count, instances, start, base, startInstance);
}

void STDMETHODCALLTYPE HookDrawInstanced(ID3D11DeviceContext* self, UINT count, UINT instances, UINT start, UINT startInstance)
{
    Record([&](CaptureState& c) { CountWork(c, self, false); });
    Original<decltype(&HookDrawInstanced)>(D::DrawInstanced)(self, count, instances, start, startInstance);
}

void STDMETHODCALLTYPE HookDispatch(ID3D11DeviceContext* self, UINT x, UINT y, UINT z)
{
    Record([&](CaptureState& c) { CountWork(c, self, true); });
    Original<decltype(&HookDispatch)>(D::Dispatch)(self, x, y, z);
}

HRESULT STDMETHODCALLTYPE HookMap(ID3D11DeviceContext* self, ID3D11Resource* resource, UINT sub, D3D11_MAP type, UINT flags, D3D11_MAPPED_SUBRESOURCE* mapped)
{
    const HRESULT result = Original<decltype(&HookMap)>(D::Map)(self, resource, sub, type, flags, mapped);
    if (SUCCEEDED(result) && mapped && mapped->pData)
    {
        Record([&](CaptureState& c) {
            const int id = ResourceId(c, resource);
            if (IsConstantBuffer(c, id))
            {
                c.mapped[{resource, sub}] = MappedBuffer{mapped->pData, c.resources[id].width, id};
            }
        });
    }
    return result;
}

void STDMETHODCALLTYPE HookUnmap(ID3D11DeviceContext* self, ID3D11Resource* resource, UINT sub)
{
    Record([&](CaptureState& c) {
        auto found = c.mapped.find({resource, sub});
        if (found != c.mapped.end())
        {
            ScanForMatrices(c, self, found->second.bufferId, found->second.data, found->second.size);
            c.mapped.erase(found);
        }
    });
    Original<decltype(&HookUnmap)>(D::Unmap)(self, resource, sub);
}

void STDMETHODCALLTYPE HookUpdateSubresource(ID3D11DeviceContext* self, ID3D11Resource* resource, UINT sub, const D3D11_BOX* box, const void* data, UINT rowPitch, UINT depthPitch)
{
    Record([&](CaptureState& c) {
        const int id = ResourceId(c, resource);
        if (data && !box && IsConstantBuffer(c, id))
        {
            ScanForMatrices(c, self, id, data, c.resources[id].width);
        }
    });
    Original<decltype(&HookUpdateSubresource)>(D::UpdateSubresource)(self, resource, sub, box, data, rowPitch, depthPitch);
}

void SetRenderTargets(CaptureState& c, ID3D11DeviceContext* self, UINT count, ID3D11RenderTargetView* const* views, ID3D11DepthStencilView* depth)
{
    ContextState& state = StateOf(c, self);
    state.rtIds.fill(kNoResource);
    for (UINT i = 0; views && i < count && i < state.rtIds.size(); ++i)
    {
        state.rtIds[i] = ViewResourceId(c, views[i]);
    }
    state.dsvId = ViewResourceId(c, depth);
}

void STDMETHODCALLTYPE HookOMSetRenderTargets(ID3D11DeviceContext* self, UINT count, ID3D11RenderTargetView* const* views, ID3D11DepthStencilView* depth)
{
    Record([&](CaptureState& c) { SetRenderTargets(c, self, count, views, depth); });
    Original<decltype(&HookOMSetRenderTargets)>(D::OMSetRenderTargets)(self, count, views, depth);
}

void STDMETHODCALLTYPE HookOMSetRenderTargetsAndUnorderedAccessViews(ID3D11DeviceContext* self, UINT count, ID3D11RenderTargetView* const* views, ID3D11DepthStencilView* depth, UINT uavStart, UINT uavCount, ID3D11UnorderedAccessView* const* uavs, const UINT* initialCounts)
{
    Record([&](CaptureState& c) {
        if (count != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL)
        {
            SetRenderTargets(c, self, count, views, depth);
        }
        if (uavCount != D3D11_KEEP_UNORDERED_ACCESS_VIEWS && uavs)
        {
            AddRow(c, self, "om_uavs," + std::to_string(uavStart) + "," +
                ListViewIds(c, uavCount, reinterpret_cast<ID3D11View* const*>(uavs)));
        }
    });
    Original<decltype(&HookOMSetRenderTargetsAndUnorderedAccessViews)>(D::OMSetRenderTargetsAndUnorderedAccessViews)(
        self, count, views, depth, uavStart, uavCount, uavs, initialCounts);
}

void STDMETHODCALLTYPE HookRSSetViewports(ID3D11DeviceContext* self, UINT count, const D3D11_VIEWPORT* viewports)
{
    Record([&](CaptureState& c) {
        if (count > 0 && viewports)
        {
            StateOf(c, self).viewport = Viewport{viewports[0].TopLeftX, viewports[0].TopLeftY, viewports[0].Width, viewports[0].Height};
        }
    });
    Original<decltype(&HookRSSetViewports)>(D::RSSetViewports)(self, count, viewports);
}

void STDMETHODCALLTYPE HookCopySubresourceRegion(ID3D11DeviceContext* self, ID3D11Resource* dst, UINT dstSub, UINT x, UINT y, UINT z, ID3D11Resource* src, UINT srcSub, const D3D11_BOX* box)
{
    Record([&](CaptureState& c) {
        AddRow(c, self, "copy_region," + std::to_string(ResourceId(c, dst)) + "," + std::to_string(dstSub) + "," +
            std::to_string(ResourceId(c, src)) + "," + std::to_string(srcSub) + "," + (box ? "box" : "full"));
    });
    Original<decltype(&HookCopySubresourceRegion)>(D::CopySubresourceRegion)(self, dst, dstSub, x, y, z, src, srcSub, box);
}

void STDMETHODCALLTYPE HookCopyResource(ID3D11DeviceContext* self, ID3D11Resource* dst, ID3D11Resource* src)
{
    Record([&](CaptureState& c) {
        AddRow(c, self, "copy," + std::to_string(ResourceId(c, dst)) + "," + std::to_string(ResourceId(c, src)));
    });
    Original<decltype(&HookCopyResource)>(D::CopyResource)(self, dst, src);
}

void STDMETHODCALLTYPE HookClearRenderTargetView(ID3D11DeviceContext* self, ID3D11RenderTargetView* view, const FLOAT color[4])
{
    Record([&](CaptureState& c) {
        std::ostringstream row;
        row << "clear_rtv," << ViewResourceId(c, view) << "," << color[0] << " " << color[1] << " " << color[2] << " " << color[3];
        AddRow(c, self, row.str());
    });
    Original<decltype(&HookClearRenderTargetView)>(D::ClearRenderTargetView)(self, view, color);
}

void STDMETHODCALLTYPE HookClearDepthStencilView(ID3D11DeviceContext* self, ID3D11DepthStencilView* view, UINT flags, FLOAT depth, UINT8 stencil)
{
    Record([&](CaptureState& c) {
        std::ostringstream row;
        row << "clear_dsv," << ViewResourceId(c, view) << ",flags=" << flags << ",depth=" << depth << ",stencil=" << static_cast<int>(stencil);
        AddRow(c, self, row.str());
    });
    Original<decltype(&HookClearDepthStencilView)>(D::ClearDepthStencilView)(self, view, flags, depth, stencil);
}

void STDMETHODCALLTYPE HookResolveSubresource(ID3D11DeviceContext* self, ID3D11Resource* dst, UINT dstSub, ID3D11Resource* src, UINT srcSub, DXGI_FORMAT format)
{
    Record([&](CaptureState& c) {
        AddRow(c, self, "resolve," + std::to_string(ResourceId(c, dst)) + "," + std::to_string(ResourceId(c, src)) + ",fmt=" +
            std::to_string(static_cast<int>(format)));
    });
    Original<decltype(&HookResolveSubresource)>(D::ResolveSubresource)(self, dst, dstSub, src, srcSub, format);
}

void STDMETHODCALLTYPE HookExecuteCommandList(ID3D11DeviceContext* self, ID3D11CommandList* list, BOOL restore)
{
    Record([&](CaptureState& c) {
        AddRow(c, self, std::string("execute_cl,restore=") + (restore ? "1" : "0"));
        if (!restore)
        {
            StateOf(c, self).Reset();
        }
    });
    Original<decltype(&HookExecuteCommandList)>(D::ExecuteCommandList)(self, list, restore);
}

HRESULT STDMETHODCALLTYPE HookFinishCommandList(ID3D11DeviceContext* self, BOOL restore, ID3D11CommandList** list)
{
    Record([&](CaptureState& c) {
        AddRow(c, self, std::string("finish_cl,restore=") + (restore ? "1" : "0"));
        if (!restore)
        {
            StateOf(c, self).Reset();
        }
    });
    return Original<decltype(&HookFinishCommandList)>(D::FinishCommandList)(self, restore, list);
}

void STDMETHODCALLTYPE HookCSSetShaderResources(ID3D11DeviceContext* self, UINT start, UINT count, ID3D11ShaderResourceView* const* views)
{
    Record([&](CaptureState& c) {
        AddRow(c, self, "cs_srvs," + std::to_string(start) + "," + ListViewIds(c, count, reinterpret_cast<ID3D11View* const*>(views)));
    });
    Original<decltype(&HookCSSetShaderResources)>(D::CSSetShaderResources)(self, start, count, views);
}

void STDMETHODCALLTYPE HookCSSetUnorderedAccessViews(ID3D11DeviceContext* self, UINT start, UINT count, ID3D11UnorderedAccessView* const* uavs, const UINT* initialCounts)
{
    Record([&](CaptureState& c) {
        AddRow(c, self, "cs_uavs," + std::to_string(start) + "," + ListViewIds(c, count, reinterpret_cast<ID3D11View* const*>(uavs)));
    });
    Original<decltype(&HookCSSetUnorderedAccessViews)>(D::CSSetUnorderedAccessViews)(self, start, count, uavs, initialCounts);
}

struct HookEntry
{
    size_t slot;
    void* hook;
};

std::vector<HookEntry> HookTable()
{
    return {
        {D::VSSetConstantBuffers, reinterpret_cast<void*>(&HookVSSetConstantBuffers)},
        {D::PSSetShaderResources, reinterpret_cast<void*>(&HookPSSetShaderResources)},
        {D::PSSetShader, reinterpret_cast<void*>(&HookPSSetShader)},
        {D::DrawIndexed, reinterpret_cast<void*>(&HookDrawIndexed)},
        {D::Draw, reinterpret_cast<void*>(&HookDraw)},
        {D::Map, reinterpret_cast<void*>(&HookMap)},
        {D::Unmap, reinterpret_cast<void*>(&HookUnmap)},
        {D::PSSetConstantBuffers, reinterpret_cast<void*>(&HookPSSetConstantBuffers)},
        {D::DrawIndexedInstanced, reinterpret_cast<void*>(&HookDrawIndexedInstanced)},
        {D::DrawInstanced, reinterpret_cast<void*>(&HookDrawInstanced)},
        {D::OMSetRenderTargets, reinterpret_cast<void*>(&HookOMSetRenderTargets)},
        {D::OMSetRenderTargetsAndUnorderedAccessViews, reinterpret_cast<void*>(&HookOMSetRenderTargetsAndUnorderedAccessViews)},
        {D::Dispatch, reinterpret_cast<void*>(&HookDispatch)},
        {D::RSSetViewports, reinterpret_cast<void*>(&HookRSSetViewports)},
        {D::CopySubresourceRegion, reinterpret_cast<void*>(&HookCopySubresourceRegion)},
        {D::CopyResource, reinterpret_cast<void*>(&HookCopyResource)},
        {D::UpdateSubresource, reinterpret_cast<void*>(&HookUpdateSubresource)},
        {D::ClearRenderTargetView, reinterpret_cast<void*>(&HookClearRenderTargetView)},
        {D::ClearDepthStencilView, reinterpret_cast<void*>(&HookClearDepthStencilView)},
        {D::ResolveSubresource, reinterpret_cast<void*>(&HookResolveSubresource)},
        {D::ExecuteCommandList, reinterpret_cast<void*>(&HookExecuteCommandList)},
        {D::CSSetShaderResources, reinterpret_cast<void*>(&HookCSSetShaderResources)},
        {D::CSSetUnorderedAccessViews, reinterpret_cast<void*>(&HookCSSetUnorderedAccessViews)},
        {D::FinishCommandList, reinterpret_cast<void*>(&HookFinishCommandList)},
    };
}

// --- vtable patching -------------------------------------------------------------

bool WriteVtableSlot(void** vtable, size_t slot, void* value)
{
    DWORD oldProtect = 0;
    if (!VirtualProtect(&vtable[slot], sizeof(void*), PAGE_READWRITE, &oldProtect))
    {
        return false;
    }
    vtable[slot] = value;
    VirtualProtect(&vtable[slot], sizeof(void*), oldProtect, &oldProtect);
    return true;
}

void RestoreVtable()
{
    for (size_t slot : g_patchedSlots)
    {
        WriteVtableSlot(g_patchedVtable, slot, g_originals[slot]);
    }
    g_patchedSlots.clear();
    g_patchedVtable = nullptr;
}

bool PatchVtable(void** vtable)
{
    g_patchedVtable = vtable;
    for (const HookEntry& entry : HookTable())
    {
        g_originals[entry.slot] = vtable[entry.slot];
        if (!WriteVtableSlot(vtable, entry.slot, entry.hook))
        {
            RestoreVtable();
            return false;
        }
        g_patchedSlots.push_back(entry.slot);
    }
    return true;
}

ID3D11DeviceContext* GetImmediateContext()
{
    HasSwapchain* holder = HasSwapchain::GetSingleton();
    if (!holder || !holder->toSwapchain || !holder->toSwapchain->swapchain)
    {
        return nullptr;
    }
    ID3D11Device* device = nullptr;
    if (FAILED(holder->toSwapchain->swapchain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device))))
    {
        return nullptr;
    }
    ID3D11DeviceContext* context = nullptr;
    device->GetImmediateContext(&context);
    device->Release();
    return context;
}

// --- output ----------------------------------------------------------------------

std::string Timestamp()
{
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &now);
    char buffer[32];
    std::strftime(buffer, sizeof(buffer), "%Y%m%d-%H%M%S", &local);
    return buffer;
}

void WriteMatrix(std::ostream& out, const char* name, const Matrix16& matrix)
{
    out << name << ":";
    for (float value : matrix.m)
    {
        out << " " << value;
    }
    out << "\n";
}

void WriteSummary(std::ostream& out, const CaptureState& capture, const std::optional<MatrixSet>& matricesAtEnd)
{
    out << "resources (id WxH format samples mips bindFlags)\n";
    for (const auto& [id, info] : capture.resources)
    {
        out << id << " " << info.width << "x" << info.height << " " << info.format << " " << info.samples << " "
            << info.mips << " 0x" << std::hex << info.bindFlags << std::dec << "\n";
    }
    out << "\nmatrices at capture start\n";
    WriteMatrix(out, "projection", capture.matricesAtStart.projection);
    WriteMatrix(out, "viewProjection", capture.matricesAtStart.viewProjection);
    WriteMatrix(out, "invProjection", capture.matricesAtStart.invProjection);
    if (matricesAtEnd)
    {
        out << "\nmatrices at capture end\n";
        WriteMatrix(out, "projection", matricesAtEnd->projection);
        WriteMatrix(out, "viewProjection", matricesAtEnd->viewProjection);
    }
    std::map<std::string, int> passesBySize;
    for (const PassRecord& pass : capture.passes)
    {
        const int rt0 = pass.key.rtIds[0];
        auto info = capture.resources.find(rt0);
        const std::string size = info == capture.resources.end()
            ? "no-rt"
            : std::to_string(info->second.width) + "x" + std::to_string(info->second.height);
        passesBySize[size] += 1;
    }
    out << "\npasses by rt0 size\n";
    for (const auto& [size, count] : passesBySize)
    {
        out << size << " " << count << "\n";
    }
    out << "\ncontexts " << capture.contextIndex.size() << " (1 = immediate), passes " << capture.passes.size()
        << ", constant buffer updates " << capture.constantBufferUpdates << ", buffers with camera matrices "
        << capture.matchedBuffers.size() << "\n";
}

void WriteCaptureFiles(const CaptureState& capture)
{
    const std::string stem = "ACUUpscale-capture-" + Timestamp();
    std::ofstream csv(AbsolutePathInThisDLLDirectory(stem + ".csv"));
    for (const std::string& row : capture.rows)
    {
        csv << row << "\n";
    }
    std::ofstream summary(AbsolutePathInThisDLLDirectory(stem + ".txt"));
    WriteSummary(summary, capture, ReadCameraMatrices());
    Log("capture written: " + stem + " (" + std::to_string(capture.rows.size()) + " rows)");
}

// --- capture lifecycle -----------------------------------------------------------

bool ConsumeTrigger()
{
    const auto trigger = AbsolutePathInThisDLLDirectory("ACUUpscale-capture.trigger");
    std::error_code error;
    if (!std::filesystem::exists(trigger, error))
    {
        return false;
    }
    std::filesystem::remove(trigger, error);
    return true;
}

void StartCapture()
{
    std::optional<MatrixSet> matrices = ReadCameraMatrices();
    ID3D11DeviceContext* context = GetImmediateContext();
    if (!matrices || !context)
    {
        Log(std::string("capture cancelled: ") + (!matrices ? "no RenderValuesHolder" : "no D3D11 context"));
        if (context)
        {
            context->Release();
        }
        return;
    }
    auto* capture = new CaptureState();
    capture->matricesAtStart = *matrices;
    ContextIndex(*capture, context);
    void** vtable = *reinterpret_cast<void***>(context);
    context->Release();
    if (!PatchVtable(vtable))
    {
        Log("capture cancelled: VirtualProtect failed on the context vtable");
        delete capture;
        return;
    }
    g_capture.store(capture);
    g_capturing.store(true);
    Log("capture armed for one frame");
}

void FinishCapture()
{
    g_capturing.store(false);
    RestoreVtable();
    CaptureState* capture = g_capture.exchange(nullptr);
    std::lock_guard lock(capture->mutex);
    for (auto& [index, state] : capture->contexts)
    {
        FlushPass(*capture, state);
    }
    WriteCaptureFiles(*capture);
    // ponytail: the capture state is leaked on purpose; a hook that was mid-call during restore may still touch it
}
}

namespace FrameProbe
{
void Tick()
{
    if (g_capturing.load())
    {
        FinishCapture();
        return;
    }
    if (ConsumeTrigger())
    {
        StartCapture();
    }
}

void Shutdown()
{
    g_capturing.store(false);
    RestoreVtable();
}
}
