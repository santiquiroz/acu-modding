#include "pch.h"

#include "CameraBufferJitter.h"

#include "CameraConstants.h"
#include "D3D11VtableIndices.h"
#include "FrameProbe.h"
#include "PluginRuntime.h"

#include <array>
#include <atomic>
#include <cstring>
#include <span>

namespace
{
namespace D = D3D11VtableIndices;

constexpr UINT kBytes208 = 208;
constexpr UINT kBytes608 = 608;
constexpr size_t kFloatsMax = 152;

void* g_originalMap = nullptr;
void* g_originalUnmap = nullptr;
void* g_originalUpdateSubresource = nullptr;
bool g_installed = false;
std::atomic<CameraBufferJitter::OffsetForUpload> g_offsetForUpload{nullptr};
std::atomic<float> g_p00{0.0f};
std::atomic<float> g_p11{0.0f};
std::atomic<int> g_camera608{0};
std::atomic<int> g_vp208{0};
std::atomic<int> g_viaMap{0};
std::atomic<int> g_viaUpdate{0};
std::atomic<int> g_unmatched608{0};
std::atomic<int> g_unmatched208{0};

struct MappedBuffer
{
    ID3D11DeviceContext* context;
    ID3D11Resource* resource;
    void* data;
    UINT bytes;
};

thread_local std::optional<MappedBuffer> t_mapped;

UINT ConstantBufferBytes(ID3D11Resource* resource)
{
    if (!resource)
    {
        return 0;
    }
    D3D11_RESOURCE_DIMENSION dimension{};
    resource->GetType(&dimension);
    if (dimension != D3D11_RESOURCE_DIMENSION_BUFFER)
    {
        return 0;
    }
    D3D11_BUFFER_DESC desc{};
    static_cast<ID3D11Buffer*>(resource)->GetDesc(&desc);
    if ((desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) == 0 || (desc.ByteWidth != kBytes208 && desc.ByteWidth != kBytes608))
    {
        return 0;
    }
    return desc.ByteWidth;
}

void PatchData(ID3D11DeviceContext* self, std::span<float> data, std::atomic<int>& viaCounter)
{
    const float p00 = g_p00.load();
    const float p11 = g_p11.load();
    if (p00 == 0.0f || p11 == 0.0f)
    {
        return;
    }
    const CameraBufferJitter::OffsetForUpload offsetForUpload = g_offsetForUpload.load();
    if (!offsetForUpload)
    {
        return;
    }
    const CameraBufferKind kind = ClassifyCameraBuffer(data, p00, p11);
    if (kind == CameraBufferKind::None)
    {
        if (data.size() == kFloatsMax)
        {
            g_unmatched608.fetch_add(1);
        }
        else
        {
            g_unmatched208.fetch_add(1);
        }
        return;
    }
    // Asked only for camera buffers: asking tags the frame with the jitter it was drawn with.
    const std::optional<ClipOffset> offset = offsetForUpload(self);
    if (!offset)
    {
        return;
    }
    ApplyClipJitter(data, kind, *offset);
    if (kind == CameraBufferKind::Camera608)
    {
        g_camera608.fetch_add(1);
    }
    else
    {
        g_vp208.fetch_add(1);
    }
    viaCounter.fetch_add(1);
}

HRESULT STDMETHODCALLTYPE HookMap(ID3D11DeviceContext* self, ID3D11Resource* resource, UINT sub, D3D11_MAP type,
    UINT flags, D3D11_MAPPED_SUBRESOURCE* mapped)
{
    using Fn = decltype(&HookMap);
    const HRESULT result = reinterpret_cast<Fn>(g_originalMap)(self, resource, sub, type, flags, mapped);
    if (SUCCEEDED(result) && mapped && mapped->pData
        && (type == D3D11_MAP_WRITE_DISCARD || type == D3D11_MAP_WRITE_NO_OVERWRITE || type == D3D11_MAP_WRITE))
    {
        if (const UINT bytes = ConstantBufferBytes(resource))
        {
            t_mapped = MappedBuffer{self, resource, mapped->pData, bytes};
        }
    }
    return result;
}

void STDMETHODCALLTYPE HookUnmap(ID3D11DeviceContext* self, ID3D11Resource* resource, UINT sub)
{
    if (sub == 0 && t_mapped && t_mapped->context == self && t_mapped->resource == resource)
    {
        const MappedBuffer mapped = *t_mapped;
        t_mapped.reset();
        PatchData(self, std::span<float>(static_cast<float*>(mapped.data), mapped.bytes / sizeof(float)), g_viaMap);
    }
    using Fn = decltype(&HookUnmap);
    reinterpret_cast<Fn>(g_originalUnmap)(self, resource, sub);
}

void STDMETHODCALLTYPE HookUpdateSubresource(ID3D11DeviceContext* self, ID3D11Resource* resource, UINT sub,
    const D3D11_BOX* box, const void* data, UINT rowPitch, UINT depthPitch)
{
    using Fn = decltype(&HookUpdateSubresource);
    const Fn original = reinterpret_cast<Fn>(g_originalUpdateSubresource);
    const UINT bytes = (!box && data) ? ConstantBufferBytes(resource) : 0;
    if (bytes == 0)
    {
        original(self, resource, sub, box, data, rowPitch, depthPitch);
        return;
    }
    // The source belongs to the caller and may be reused, so patch a copy.
    std::array<float, kFloatsMax> copy{};
    std::memcpy(copy.data(), data, bytes);
    PatchData(self, std::span<float>(copy.data(), bytes / sizeof(float)), g_viaUpdate);
    original(self, resource, sub, box, copy.data(), rowPitch, depthPitch);
}
}

namespace CameraBufferJitter
{
bool Install(OffsetForUpload offsetForUpload)
{
    if (g_installed || FrameProbe::IsCapturing() || !offsetForUpload)
    {
        return g_installed;
    }
    ID3D11DeviceContext* context = GetImmediateContext();
    if (!context)
    {
        return false;
    }
    void** vtable = *reinterpret_cast<void***>(context);
    context->Release();
    g_originalMap = vtable[D::Map];
    g_originalUnmap = vtable[D::Unmap];
    g_originalUpdateSubresource = vtable[D::UpdateSubresource];
    g_offsetForUpload.store(offsetForUpload);
    g_installed = WriteVtableSlot(vtable, D::Map, reinterpret_cast<void*>(&HookMap))
        && WriteVtableSlot(vtable, D::Unmap, reinterpret_cast<void*>(&HookUnmap))
        && WriteVtableSlot(vtable, D::UpdateSubresource, reinterpret_cast<void*>(&HookUpdateSubresource));
    return g_installed;
}

void SetProjectionScale(float p00, float p11)
{
    g_p00.store(p00);
    g_p11.store(p11);
}

std::string TakeStats()
{
    const int camera608 = g_camera608.exchange(0);
    const int vp208 = g_vp208.exchange(0);
    const int map = g_viaMap.exchange(0);
    const int update = g_viaUpdate.exchange(0);
    const int unmatched608 = g_unmatched608.exchange(0);
    const int unmatched208 = g_unmatched208.exchange(0);
    return "camera608 " + std::to_string(camera608) + " vp208 " + std::to_string(vp208) + " via map "
        + std::to_string(map) + " update " + std::to_string(update) + " unmatched 608/208 "
        + std::to_string(unmatched608) + "/" + std::to_string(unmatched208);
}
}
