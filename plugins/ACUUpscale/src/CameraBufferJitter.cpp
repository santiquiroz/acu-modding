#include "pch.h"

#include "CameraBufferJitter.h"

#include "CameraConstants.h"
#include "D3D11VtableIndices.h"
#include "FrameProbe.h"
#include "PluginRuntime.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <span>
#include <utility>
#include <vector>

#include "Common_Plugins/Common_PluginSide.h"

namespace
{
namespace D = D3D11VtableIndices;

constexpr UINT kBytes208 = 208;
constexpr UINT kBytes272 = 272;
constexpr UINT kBytes608 = 608;
constexpr size_t kFloatsMax = 152;
constexpr UINT kScanMaxBytes = 65536;
constexpr int kScanPollFrames = 30;
constexpr int kScanWindowFrames = 60;
constexpr size_t kScanTopSizes = 12;
constexpr size_t kScanTopHits = 32;
constexpr size_t kScanUnmatched208 = 4;
constexpr size_t kFloats208 = 52;
constexpr size_t kFloats272 = 68;
constexpr size_t kScanMatrixFloats = 16;

void* g_originalMap = nullptr;
void* g_originalUnmap = nullptr;
void* g_originalUpdateSubresource = nullptr;
bool g_installed = false;
std::atomic<CameraBufferJitter::OffsetForUpload> g_offsetForUpload{nullptr};
std::atomic<float> g_p00{0.0f};
std::atomic<float> g_p11{0.0f};
std::atomic<int> g_camera608{0};
std::atomic<int> g_vp208{0};
std::atomic<int> g_vp272{0};
std::atomic<int> g_viaMap{0};
std::atomic<int> g_viaUpdate{0};
std::atomic<int> g_unmatched608{0};
std::atomic<int> g_unmatched208{0};
std::atomic<int> g_unmatched272{0};

struct MappedBuffer
{
    ID3D11DeviceContext* context;
    ID3D11Resource* resource;
    void* data;
    UINT bytes;
};

struct ScanKey
{
    UINT bytes;
    size_t offset;
    bool transposed;
    bool strict;
    bool patched;
    auto operator<=>(const ScanKey&) const = default;
};

struct ScanHitEntry
{
    uint64_t count = 0;
    std::array<float, kScanMatrixFloats> matrix{};
    float zRowRatio = 0.0f;
    float row2w = 0.0f;
};

struct ScanTallies
{
    std::map<UINT, uint64_t> uploads;
    std::map<ScanKey, ScanHitEntry> hits;
    std::vector<std::array<float, kFloats208>> unmatched208;
};

thread_local std::optional<MappedBuffer> t_mapped;

std::atomic<bool> g_scanning{false};
int g_scanPollCountdown = 0;
int g_scanWindowLeft = 0;
std::mutex g_scanMutex;
ScanTallies g_scanTallies;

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
    if ((desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) == 0
        || (desc.ByteWidth != kBytes208 && desc.ByteWidth != kBytes272 && desc.ByteWidth != kBytes608))
    {
        return 0;
    }
    return desc.ByteWidth;
}

UINT ScanConstantBufferBytes(ID3D11Resource* resource)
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
    if ((desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) == 0 || desc.ByteWidth > kScanMaxBytes)
    {
        return 0;
    }
    return desc.ByteWidth;
}

void RememberMapped(ID3D11DeviceContext* self, ID3D11Resource* resource, void* data)
{
    if (g_scanning.load())
    {
        if (const UINT bytes = ScanConstantBufferBytes(resource))
        {
            t_mapped = MappedBuffer{self, resource, data, bytes};
        }
        return;
    }
    if (const UINT bytes = ConstantBufferBytes(resource))
    {
        t_mapped = MappedBuffer{self, resource, data, bytes};
    }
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
        else if (data.size() == kFloats272)
        {
            g_unmatched272.fetch_add(1);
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
    else if (kind == CameraBufferKind::ViewProjection208)
    {
        g_vp208.fetch_add(1);
    }
    else
    {
        g_vp272.fetch_add(1);
    }
    viaCounter.fetch_add(1);
}

void StoreHitMatrix(ScanHitEntry& entry, std::span<const float> data, const CameraScanHit& hit)
{
    const float* window = data.data() + hit.offset;
    if (!hit.transposed)
    {
        std::copy_n(window, kScanMatrixFloats, entry.matrix.data());
        return;
    }
    for (size_t row = 0; row < 4; ++row)
    {
        for (size_t column = 0; column < 4; ++column)
        {
            entry.matrix[row * 4 + column] = window[column * 4 + row];
        }
    }
}

void TallyHit(UINT bytes, std::span<const float> data, const CameraScanHit& hit, bool patched)
{
    const ScanKey key{bytes, hit.offset, hit.transposed, hit.strict, patched};
    const auto found = g_scanTallies.hits.find(key);
    if (found != g_scanTallies.hits.end())
    {
        ++found->second.count;
        return;
    }
    ScanHitEntry entry{};
    entry.count = 1;
    StoreHitMatrix(entry, data, hit);
    entry.zRowRatio = hit.zRowRatio;
    entry.row2w = hit.row2w;
    g_scanTallies.hits.emplace(key, entry);
}

bool WithinSample(float value, float kept)
{
    return std::fabs(value - kept) <= 1e-3f * (1.0f + std::fabs(kept));
}

bool IsDuplicateUnmatched208(std::span<const float> data)
{
    for (const auto& kept : g_scanTallies.unmatched208)
    {
        bool same = true;
        for (size_t i = 0; i < kScanMatrixFloats; ++i)
        {
            if (!WithinSample(data[i], kept[i]))
            {
                same = false;
                break;
            }
        }
        if (same)
        {
            return true;
        }
    }
    return false;
}

void TallyUnmatched208(UINT bytes, std::span<const float> data, bool patched)
{
    if (bytes != kBytes208 || patched || g_scanTallies.unmatched208.size() >= kScanUnmatched208)
    {
        return;
    }
    if (IsDuplicateUnmatched208(data))
    {
        return;
    }
    std::array<float, kFloats208> sample{};
    std::copy_n(data.data(), kFloats208, sample.data());
    g_scanTallies.unmatched208.push_back(sample);
}

void TallyUpload(UINT bytes, std::span<const float> data, const std::vector<CameraScanHit>& hits, bool patched)
{
    ++g_scanTallies.uploads[bytes];
    for (const CameraScanHit& hit : hits)
    {
        TallyHit(bytes, data, hit, patched);
    }
    TallyUnmatched208(bytes, data, patched);
}

void ScanUpload(UINT bytes, const float* floats, size_t floatCount)
{
    if (!g_scanning.load())
    {
        return;
    }
    const float p00 = g_p00.load();
    const float p11 = g_p11.load();
    const std::span<const float> data(floats, floatCount);
    std::vector<CameraScanHit> hits;
    bool patched = false;
    if (p00 != 0.0f && p11 != 0.0f)
    {
        hits = ScanCameraLike(data, p00, p11);
        patched = ClassifyCameraBuffer(data, p00, p11) != CameraBufferKind::None;
    }
    std::lock_guard lock(g_scanMutex);
    if (!g_scanning.load())
    {
        return;
    }
    TallyUpload(bytes, data, hits, patched);
}

void ScanMappedUpload(const MappedBuffer& mapped)
{
    ScanUpload(mapped.bytes, static_cast<const float*>(mapped.data), mapped.bytes / sizeof(float));
}

void ScanUntrackedUpdate(ID3D11Resource* resource, const D3D11_BOX* box, const void* data)
{
    if (!box && data && g_scanning.load())
    {
        if (const UINT bytes = ScanConstantBufferBytes(resource))
        {
            ScanUpload(bytes, static_cast<const float*>(data), bytes / sizeof(float));
        }
    }
}

using SizeCount = std::pair<UINT, uint64_t>;
using HitCount = std::pair<ScanKey, ScanHitEntry>;

bool SizeOrder(const SizeCount& a, const SizeCount& b)
{
    if (a.second != b.second)
    {
        return a.second > b.second;
    }
    return a.first < b.first;
}

bool HitOrder(const HitCount& a, const HitCount& b)
{
    if (a.second.count != b.second.count)
    {
        return a.second.count > b.second.count;
    }
    return a.first < b.first;
}

std::vector<SizeCount> TopSizes(const std::map<UINT, uint64_t>& uploads)
{
    std::vector<SizeCount> sorted(uploads.begin(), uploads.end());
    std::sort(sorted.begin(), sorted.end(), SizeOrder);
    if (sorted.size() > kScanTopSizes)
    {
        sorted.resize(kScanTopSizes);
    }
    return sorted;
}

std::vector<HitCount> TopHits(const std::map<ScanKey, ScanHitEntry>& hits)
{
    std::vector<HitCount> sorted(hits.begin(), hits.end());
    std::sort(sorted.begin(), sorted.end(), HitOrder);
    if (sorted.size() > kScanTopHits)
    {
        sorted.resize(kScanTopHits);
    }
    return sorted;
}

std::string FormatScanSummary(const ScanTallies& tallies)
{
    uint64_t total = 0;
    for (const auto& upload : tallies.uploads)
    {
        total += upload.second;
    }
    std::string line = "cbscan: " + std::to_string(total) + " uploads in " + std::to_string(kScanWindowFrames)
        + " frames; sizes:";
    for (const auto& [bytes, count] : TopSizes(tallies.uploads))
    {
        line += " " + std::to_string(bytes) + "x" + std::to_string(count);
    }
    return line;
}

std::string FormatScanHit(const ScanKey& key, const ScanHitEntry& entry)
{
    std::string line = "cbscan hit bytes=" + std::to_string(key.bytes) + " off=" + std::to_string(key.offset) + " T="
        + (key.transposed ? "1" : "0") + " strict=" + (key.strict ? "1" : "0") + " patched="
        + (key.patched ? "1" : "0") + " count=" + std::to_string(entry.count)
        + " zrow=" + std::to_string(entry.zRowRatio) + " w=" + std::to_string(entry.row2w) + " m=";
    for (size_t i = 0; i < entry.matrix.size(); ++i)
    {
        line += (i == 0 ? "" : " ") + std::to_string(entry.matrix[i]);
    }
    return line;
}

void LogScanHits(const ScanTallies& tallies)
{
    for (const auto& [key, entry] : TopHits(tallies.hits))
    {
        Log(FormatScanHit(key, entry));
    }
}

void LogScanUnmatched208(const ScanTallies& tallies)
{
    for (size_t k = 0; k < tallies.unmatched208.size(); ++k)
    {
        std::string line = "cbscan unmatched208 #" + std::to_string(k) + ":";
        for (float value : tallies.unmatched208[k])
        {
            line += " " + std::to_string(value);
        }
        Log(line);
    }
}

void LogScanReport(const ScanTallies& tallies)
{
    Log(FormatScanSummary(tallies));
    LogScanHits(tallies);
    LogScanUnmatched208(tallies);
}

ScanTallies TakeScanTallies()
{
    std::lock_guard lock(g_scanMutex);
    ScanTallies tallies;
    tallies.uploads.swap(g_scanTallies.uploads);
    tallies.hits.swap(g_scanTallies.hits);
    tallies.unmatched208.swap(g_scanTallies.unmatched208);
    return tallies;
}

void EndScanWindow()
{
    g_scanning.store(false);
    LogScanReport(TakeScanTallies());
}

bool ConsumeScanTrigger()
{
    const auto trigger = AbsolutePathInThisDLLDirectory("ACUUpscale-cbscan.txt");
    std::error_code error;
    if (!std::filesystem::exists(trigger, error))
    {
        return false;
    }
    std::filesystem::remove(trigger, error);
    return true;
}

HRESULT STDMETHODCALLTYPE HookMap(ID3D11DeviceContext* self, ID3D11Resource* resource, UINT sub, D3D11_MAP type,
    UINT flags, D3D11_MAPPED_SUBRESOURCE* mapped)
{
    using Fn = decltype(&HookMap);
    const HRESULT result = reinterpret_cast<Fn>(g_originalMap)(self, resource, sub, type, flags, mapped);
    if (SUCCEEDED(result) && mapped && mapped->pData
        && (type == D3D11_MAP_WRITE_DISCARD || type == D3D11_MAP_WRITE_NO_OVERWRITE || type == D3D11_MAP_WRITE))
    {
        RememberMapped(self, resource, mapped->pData);
    }
    return result;
}

void STDMETHODCALLTYPE HookUnmap(ID3D11DeviceContext* self, ID3D11Resource* resource, UINT sub)
{
    if (sub == 0 && t_mapped && t_mapped->context == self && t_mapped->resource == resource)
    {
        const MappedBuffer mapped = *t_mapped;
        t_mapped.reset();
        ScanMappedUpload(mapped);
        if (mapped.bytes == kBytes208 || mapped.bytes == kBytes272 || mapped.bytes == kBytes608)
        {
            PatchData(self, std::span<float>(static_cast<float*>(mapped.data), mapped.bytes / sizeof(float)), g_viaMap);
        }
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
        ScanUntrackedUpdate(resource, box, data);
        original(self, resource, sub, box, data, rowPitch, depthPitch);
        return;
    }
    ScanUpload(bytes, static_cast<const float*>(data), bytes / sizeof(float));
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

void Tick()
{
    if (g_scanWindowLeft > 0)
    {
        if (--g_scanWindowLeft == 0)
        {
            EndScanWindow();
        }
        return;
    }
    if (--g_scanPollCountdown > 0)
    {
        return;
    }
    g_scanPollCountdown = kScanPollFrames;
    if (ConsumeScanTrigger())
    {
        g_scanWindowLeft = kScanWindowFrames;
        g_scanning.store(true);
        Log("cbscan: armed");
    }
}

std::string TakeStats()
{
    const int camera608 = g_camera608.exchange(0);
    const int vp208 = g_vp208.exchange(0);
    const int vp272 = g_vp272.exchange(0);
    const int map = g_viaMap.exchange(0);
    const int update = g_viaUpdate.exchange(0);
    const int unmatched608 = g_unmatched608.exchange(0);
    const int unmatched208 = g_unmatched208.exchange(0);
    const int unmatched272 = g_unmatched272.exchange(0);
    return "camera608 " + std::to_string(camera608) + " vp208 " + std::to_string(vp208) + " vp272 "
        + std::to_string(vp272) + " via map " + std::to_string(map) + " update " + std::to_string(update)
        + " unmatched 608/208/272 " + std::to_string(unmatched608) + "/" + std::to_string(unmatched208) + "/"
        + std::to_string(unmatched272);
}
}
