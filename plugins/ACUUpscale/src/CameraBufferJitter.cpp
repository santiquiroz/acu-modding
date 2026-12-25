#include "pch.h"

#include <d3d11_1.h>

#include "CameraBufferJitter.h"

#include "CameraConstants.h"
#include "D3D11VtableIndices.h"
#include "FrameProbe.h"
#include "PluginRuntime.h"
#include "ShadowMap.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "Common_Plugins/Common_PluginSide.h"

namespace
{
namespace D = D3D11VtableIndices;

constexpr UINT kBytes208 = 208;
constexpr UINT kBytes272 = 272;
constexpr UINT kBytes496 = 496;
constexpr UINT kBytes4912 = 4912;
constexpr UINT kBytes608 = 608;
constexpr UINT kBytes128 = 128;
constexpr UINT kBytes112 = 112;
constexpr UINT kBytes5200 = 5200;
constexpr UINT kBytes7008 = 7008;
constexpr size_t kFloatsMax = 152;
constexpr size_t kCopyFloatsMax = 1752;
constexpr UINT kScanMaxBytes = 65536;  // 1 MiB stalled the game: big dynamic buffers are mapped many times per frame
constexpr int kScanPollFrames = 30;
constexpr int kScanWindowFrames = 60;
constexpr size_t kScanTopSizes = 12;
constexpr size_t kScanTopHits = 32;
constexpr size_t kScanUnmatched208 = 4;
constexpr size_t kFloats208 = 52;
constexpr size_t kFloats272 = 68;
constexpr size_t kFloats496 = 124;
constexpr size_t kFloats4912 = 1228;
constexpr size_t kFloats128 = 32;
constexpr size_t kScanMatrixFloats = 16;
constexpr size_t kScanRayFloats = 4;
constexpr size_t kScanReferenceCount = 4;
constexpr size_t kScanReferenceVp = 0;
constexpr size_t kScanReferenceProjection = 1;
constexpr size_t kScanReferenceRelative = 2;
constexpr size_t kScanReferenceVp272 = 3;
constexpr int kDumpFrames = 4;
constexpr size_t kDumpMaxBytes = 32 * 1024 * 1024;
constexpr size_t kScanVp208Offset = 0;
constexpr size_t kScanProjection608Offset = 40;
constexpr size_t kScanRelative608Offset = 72;
constexpr size_t kScanVp272Offset = 4;

void* g_originalMap = nullptr;
void* g_originalUnmap = nullptr;
void* g_originalUpdateSubresource = nullptr;
void* g_originalUpdateSubresource1 = nullptr;
bool g_installed = false;
std::atomic<CameraBufferJitter::OffsetForUpload> g_offsetForUpload{nullptr};
std::atomic<float> g_p00{0.0f};
std::atomic<float> g_p11{0.0f};
std::atomic<int> g_camera608{0};
std::atomic<int> g_camera608alt{0};
std::atomic<int> g_vp208{0};
std::atomic<int> g_vp272{0};
std::atomic<int> g_inv496{0};
std::atomic<int> g_vp4912{0};
std::atomic<int> g_pixel128{0};
std::atomic<int> g_tan112{0};
std::atomic<int> g_tile7008{0};
std::atomic<int> g_tile5200{0};
std::atomic<uint32_t> g_kindMask{0xFFFFFFFF};
std::atomic<int> g_masked{0};
std::atomic<int> g_viaMap{0};
std::atomic<int> g_viaUpdate{0};
std::atomic<int> g_unmatched608{0};
std::atomic<int> g_unmatched208{0};
std::atomic<int> g_unmatched272{0};
std::atomic<int> g_unmatched496{0};
std::atomic<int> g_unmatched4912{0};
std::atomic<int> g_unmatched128{0};

struct MappedBuffer
{
    ID3D11DeviceContext* context;
    ID3D11Resource* resource;
    void* data;
    UINT bytes;
    bool constant;
};

struct ScanKey
{
    UINT bytes;
    bool cb;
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

struct InverseScanKey
{
    UINT bytes;
    bool cb;
    size_t offset;
    bool transposed;
    size_t reference;
    bool patched;
    auto operator<=>(const InverseScanKey&) const = default;
};

struct InverseScanHitEntry
{
    uint64_t count = 0;
    float scale = 0.0f;
    std::array<float, kScanMatrixFloats> matrix{};
};

struct AffineScanKey
{
    UINT bytes;
    bool cb;
    size_t offset;
    bool transposed;
    size_t reference;
    bool patched;
    auto operator<=>(const AffineScanKey&) const = default;
};

struct AffineScanHitEntry
{
    uint64_t count = 0;
    std::array<float, kScanMatrixFloats> matrix{};
    std::array<float, kScanMatrixFloats> q{};
};

struct CornerRayScanKey
{
    UINT bytes;
    bool cb;
    size_t offset;
    size_t reference;
    auto operator<=>(const CornerRayScanKey&) const = default;
};

struct CornerRayScanHitEntry
{
    uint64_t count = 0;
    float ndcX = 0.0f;
    float ndcY = 0.0f;
    std::array<float, kScanRayFloats> v{};
};

struct ForwardAffineScanKey
{
    UINT bytes;
    bool cb;
    size_t offset;
    bool transposed;
    size_t reference;
    auto operator<=>(const ForwardAffineScanKey&) const = default;
};

struct ForwardAffineScanHitEntry
{
    uint64_t count = 0;
    std::array<float, kScanMatrixFloats> matrix{};
    std::array<float, kScanMatrixFloats> q{};
};

struct ScanReferences
{
    std::array<std::array<float, kScanMatrixFloats>, kScanReferenceCount> matrices{};
    std::array<bool, kScanReferenceCount> seen{};
};

struct ScanTallies
{
    std::map<UINT, uint64_t> uploads;
    std::map<ScanKey, ScanHitEntry> hits;
    std::map<InverseScanKey, InverseScanHitEntry> inverseHits;
    std::map<AffineScanKey, AffineScanHitEntry> affineHits;
    std::map<CornerRayScanKey, CornerRayScanHitEntry> cornerRayHits;
    std::map<ForwardAffineScanKey, ForwardAffineScanHitEntry> forwardAffineHits;
    std::map<UINT, uint64_t> boxed;
    std::map<UINT, uint64_t> bigSizes;
    uint64_t update1Cb = 0;
    uint64_t update1Other = 0;
    std::vector<std::array<float, kFloats208>> unmatched208;
};

thread_local std::optional<MappedBuffer> t_mapped;
ShadowMap::Pool<ID3D11DeviceContext*> g_shadowMaps;

std::atomic<bool> g_scanning{false};
int g_scanPollCountdown = 0;
int g_scanWindowLeft = 0;
std::mutex g_scanMutex;
ScanTallies g_scanTallies;
ScanReferences g_scanReferences;
std::atomic<bool> g_dumping{false};
std::atomic<int> g_scanFrame{0};
std::vector<uint8_t> g_dumpBuffer;
size_t g_dumpRecords = 0;

bool IsPatchedConstantBufferSize(UINT bytes)
{
    return bytes == kBytes208 || bytes == kBytes272 || bytes == kBytes496 || bytes == kBytes4912
        || bytes == kBytes608 || bytes == kBytes128 || bytes == kBytes112 || bytes == kBytes5200
        || bytes == kBytes7008;
}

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
    if ((desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) == 0 || !IsPatchedConstantBufferSize(desc.ByteWidth))
    {
        return 0;
    }
    return desc.ByteWidth;
}

struct ScanBuffer
{
    UINT bytes = 0;
    bool constant = false;
};

bool IsScannableBindFlags(UINT bindFlags)
{
    return (bindFlags & (D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER)) == 0;
}

ScanBuffer ScanAnyBuffer(ID3D11Resource* resource)
{
    if (!resource)
    {
        return {};
    }
    D3D11_RESOURCE_DIMENSION dimension{};
    resource->GetType(&dimension);
    if (dimension != D3D11_RESOURCE_DIMENSION_BUFFER)
    {
        return {};
    }
    D3D11_BUFFER_DESC desc{};
    static_cast<ID3D11Buffer*>(resource)->GetDesc(&desc);
    if (!IsScannableBindFlags(desc.BindFlags) || desc.ByteWidth == 0 || desc.ByteWidth > kScanMaxBytes)
    {
        return {};
    }
    return {desc.ByteWidth, (desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) != 0};
}

UINT BigConstantBufferBytes(ID3D11Resource* resource)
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
    if ((desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) == 0 || desc.ByteWidth <= kScanMaxBytes)
    {
        return 0;
    }
    return desc.ByteWidth;
}

void RememberBigMapped(ID3D11Resource* resource)
{
    const UINT big = BigConstantBufferBytes(resource);
    if (big == 0)
    {
        return;
    }
    std::lock_guard lock(g_scanMutex);
    if (!g_scanning.load())
    {
        return;
    }
    ++g_scanTallies.bigSizes[big];
}

void RememberMappedWhileScanning(ID3D11DeviceContext* self, ID3D11Resource* resource, void* data)
{
    const ScanBuffer scan = ScanAnyBuffer(resource);
    if (scan.bytes != 0)
    {
        t_mapped = MappedBuffer{self, resource, data, scan.bytes, scan.constant};
        return;
    }
    RememberBigMapped(resource);
}

void RememberMapped(ID3D11DeviceContext* self, ID3D11Resource* resource, void* data)
{
    if (g_scanning.load())
    {
        RememberMappedWhileScanning(self, resource, data);
        return;
    }
    if (const UINT bytes = ConstantBufferBytes(resource))
    {
        t_mapped = MappedBuffer{self, resource, data, bytes, true};
    }
}

void TallyUnmatched(size_t floatCount)
{
    if (floatCount == kFloatsMax)
    {
        g_unmatched608.fetch_add(1);
    }
    else if (floatCount == kFloats272)
    {
        g_unmatched272.fetch_add(1);
    }
    else if (floatCount == kFloats496)
    {
        g_unmatched496.fetch_add(1);
    }
    else if (floatCount == kFloats4912)
    {
        g_unmatched4912.fetch_add(1);
    }
    else if (floatCount == kFloats128)
    {
        g_unmatched128.fetch_add(1);
    }
    else
    {
        g_unmatched208.fetch_add(1);
    }
}

void TallyPatchedTanFrustum(CameraBufferKind kind)
{
    if (kind == CameraBufferKind::TanFrustum112)
    {
        g_tan112.fetch_add(1);
    }
    else if (kind == CameraBufferKind::TileLighting7008)
    {
        g_tile7008.fetch_add(1);
    }
    else if (kind == CameraBufferKind::TileLighting5200)
    {
        g_tile5200.fetch_add(1);
    }
}

void TallyPatched(CameraBufferKind kind)
{
    if (kind == CameraBufferKind::Camera608)
    {
        g_camera608.fetch_add(1);
    }
    else if (kind == CameraBufferKind::Camera608Alt)
    {
        g_camera608alt.fetch_add(1);
    }
    else if (kind == CameraBufferKind::ViewProjection208)
    {
        g_vp208.fetch_add(1);
    }
    else if (kind == CameraBufferKind::ViewProjection272)
    {
        g_vp272.fetch_add(1);
    }
    else if (kind == CameraBufferKind::InverseViewProjection496)
    {
        g_inv496.fetch_add(1);
    }
    else if (kind == CameraBufferKind::ViewProjection4912)
    {
        g_vp4912.fetch_add(1);
    }
    else if (kind == CameraBufferKind::ScreenViewProjection128)
    {
        g_pixel128.fetch_add(1);
    }
    else
    {
        TallyPatchedTanFrustum(kind);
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
        TallyUnmatched(data.size());
        return;
    }
    // Asked only for camera buffers: asking tags the frame with the jitter it was drawn with.
    const std::optional<ClipOffset> offset = offsetForUpload(self);
    if (!offset)
    {
        return;
    }
    if ((g_kindMask.load() & (1u << static_cast<uint32_t>(kind))) == 0)
    {
        g_masked.fetch_add(1);
        return;
    }
    if (kind == CameraBufferKind::Camera608)
    {
        ApplyCamera608Jitter(data, *offset, (g_kindMask.load() >> 16) & 0x1F);
    }
    else
    {
        ApplyClipJitter(data, kind, *offset);
    }
    TallyPatched(kind);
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

void TallyHit(UINT bytes, bool constant, std::span<const float> data, const CameraScanHit& hit, bool patched)
{
    const ScanKey key{bytes, constant, hit.offset, hit.transposed, hit.strict, patched};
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

void StoreScanReference(size_t slot, std::span<const float> data, size_t offset)
{
    if (offset + kScanMatrixFloats > data.size())
    {
        return;
    }
    std::copy_n(data.data() + offset, kScanMatrixFloats, g_scanReferences.matrices[slot].data());
    g_scanReferences.seen[slot] = true;
}

void CaptureScanReferences(std::span<const float> data, CameraBufferKind kind)
{
    if (kind == CameraBufferKind::ViewProjection208)
    {
        StoreScanReference(kScanReferenceVp, data, kScanVp208Offset);
        return;
    }
    if (kind == CameraBufferKind::ViewProjection272)
    {
        StoreScanReference(kScanReferenceVp272, data, kScanVp272Offset);
        return;
    }
    if (kind == CameraBufferKind::Camera608)
    {
        StoreScanReference(kScanReferenceProjection, data, kScanProjection608Offset);
        StoreScanReference(kScanReferenceRelative, data, kScanRelative608Offset);
    }
}

struct InverseScanReferences
{
    std::vector<std::array<float, kScanMatrixFloats>> matrices;
    std::vector<size_t> slots;
};

InverseScanReferences CurrentScanReferences()
{
    InverseScanReferences references;
    for (size_t slot = 0; slot < kScanReferenceCount; ++slot)
    {
        if (g_scanReferences.seen[slot])
        {
            references.matrices.push_back(g_scanReferences.matrices[slot]);
            references.slots.push_back(slot);
        }
    }
    return references;
}

void TallyInverseHit(UINT bytes, bool constant, std::span<const float> data, const InverseScanHit& hit, size_t slot,
    bool patched)
{
    const InverseScanKey key{bytes, constant, hit.offset, hit.transposed, slot, patched};
    const auto found = g_scanTallies.inverseHits.find(key);
    if (found != g_scanTallies.inverseHits.end())
    {
        ++found->second.count;
        found->second.scale = hit.scale;
        return;
    }
    InverseScanHitEntry entry{};
    entry.count = 1;
    entry.scale = hit.scale;
    std::copy_n(data.data() + hit.offset, kScanMatrixFloats, entry.matrix.data());
    g_scanTallies.inverseHits.emplace(key, entry);
}

void TallyInverseUpload(UINT bytes, bool constant, std::span<const float> data, bool patched)
{
    const InverseScanReferences references = CurrentScanReferences();
    if (references.matrices.empty())
    {
        return;
    }
    for (const InverseScanHit& hit : ScanInverseOf(data, references.matrices))
    {
        TallyInverseHit(bytes, constant, data, hit, references.slots[hit.reference], patched);
    }
}

void TransposeAffineWindow(const float* window, float* oriented)
{
    for (size_t row = 0; row < 4; ++row)
    {
        for (size_t column = 0; column < 4; ++column)
        {
            oriented[row * 4 + column] = window[column * 4 + row];
        }
    }
}

void MultiplyAffineWindow(const float* window, const float* reference, float* product)
{
    for (size_t row = 0; row < 4; ++row)
    {
        for (size_t column = 0; column < 4; ++column)
        {
            double sum = 0.0;
            for (size_t k = 0; k < 4; ++k)
            {
                sum += static_cast<double>(window[row * 4 + k]) * reference[k * 4 + column];
            }
            product[row * 4 + column] = static_cast<float>(sum);
        }
    }
}

void AffineProductForHit(
    std::span<const float> data, const AffineScanHit& hit, const float* reference, float* product)
{
    const float* window = data.data() + hit.offset;
    if (!hit.transposed)
    {
        MultiplyAffineWindow(window, reference, product);
        return;
    }
    std::array<float, kScanMatrixFloats> oriented{};
    TransposeAffineWindow(window, oriented.data());
    MultiplyAffineWindow(oriented.data(), reference, product);
}

void TallyAffineHit(UINT bytes, bool constant, std::span<const float> data, const AffineScanHit& hit,
    const float* reference, size_t slot, bool patched)
{
    const AffineScanKey key{bytes, constant, hit.offset, hit.transposed, slot, patched};
    const auto found = g_scanTallies.affineHits.find(key);
    if (found != g_scanTallies.affineHits.end())
    {
        ++found->second.count;
        return;
    }
    AffineScanHitEntry entry{};
    entry.count = 1;
    std::copy_n(data.data() + hit.offset, kScanMatrixFloats, entry.matrix.data());
    AffineProductForHit(data, hit, reference, entry.q.data());
    g_scanTallies.affineHits.emplace(key, entry);
}

void TallyAffineUpload(UINT bytes, bool constant, std::span<const float> data, bool patched)
{
    if (patched)
    {
        return;
    }
    const InverseScanReferences references = CurrentScanReferences();
    if (references.matrices.empty())
    {
        return;
    }
    for (const AffineScanHit& hit : ScanScreenToAffine(data, references.matrices))
    {
        TallyAffineHit(bytes, constant, data, hit, references.matrices[hit.reference].data(),
            references.slots[hit.reference], patched);
    }
}

void TallyCornerRayHit(
    UINT bytes, bool constant, std::span<const float> data, const CornerRayHit& hit, size_t slot)
{
    const CornerRayScanKey key{bytes, constant, hit.offset, slot};
    const auto found = g_scanTallies.cornerRayHits.find(key);
    if (found != g_scanTallies.cornerRayHits.end())
    {
        ++found->second.count;
        found->second.ndcX = hit.ndcX;
        found->second.ndcY = hit.ndcY;
        return;
    }
    CornerRayScanHitEntry entry{};
    entry.count = 1;
    entry.ndcX = hit.ndcX;
    entry.ndcY = hit.ndcY;
    std::copy_n(data.data() + hit.offset, kScanRayFloats, entry.v.data());
    g_scanTallies.cornerRayHits.emplace(key, entry);
}

void TallyCornerRayUpload(UINT bytes, bool constant, std::span<const float> data, bool patched)
{
    if (patched)
    {
        return;
    }
    const InverseScanReferences references = CurrentScanReferences();
    if (references.matrices.empty())
    {
        return;
    }
    for (const CornerRayHit& hit : ScanCornerRays(data, references.matrices))
    {
        TallyCornerRayHit(bytes, constant, data, hit, references.slots[hit.reference]);
    }
}

bool InvertScanReference(const float* reference, float* inverse)
{
    Matrix16 matrix{};
    std::copy_n(reference, kScanMatrixFloats, matrix.m);
    const std::optional<Matrix16> inverted = Invert(matrix);
    if (!inverted)
    {
        return false;
    }
    std::copy_n(inverted->m, kScanMatrixFloats, inverse);
    return true;
}

void ForwardAffineProductForHit(
    std::span<const float> data, const AffineScanHit& hit, const float* inverse, float* product)
{
    const float* window = data.data() + hit.offset;
    if (!hit.transposed)
    {
        MultiplyAffineWindow(window, inverse, product);
        return;
    }
    std::array<float, kScanMatrixFloats> oriented{};
    TransposeAffineWindow(window, oriented.data());
    MultiplyAffineWindow(oriented.data(), inverse, product);
}

void TallyForwardAffineHit(UINT bytes, bool constant, std::span<const float> data, const AffineScanHit& hit,
    const float* reference, size_t slot)
{
    const ForwardAffineScanKey key{bytes, constant, hit.offset, hit.transposed, slot};
    const auto found = g_scanTallies.forwardAffineHits.find(key);
    if (found != g_scanTallies.forwardAffineHits.end())
    {
        ++found->second.count;
        return;
    }
    std::array<float, kScanMatrixFloats> inverse{};
    if (!InvertScanReference(reference, inverse.data()))
    {
        return;
    }
    ForwardAffineScanHitEntry entry{};
    entry.count = 1;
    std::copy_n(data.data() + hit.offset, kScanMatrixFloats, entry.matrix.data());
    ForwardAffineProductForHit(data, hit, inverse.data(), entry.q.data());
    g_scanTallies.forwardAffineHits.emplace(key, entry);
}

void TallyForwardAffineUpload(UINT bytes, bool constant, std::span<const float> data, bool patched)
{
    if (patched)
    {
        return;
    }
    const InverseScanReferences references = CurrentScanReferences();
    if (references.matrices.empty())
    {
        return;
    }
    for (const AffineScanHit& hit : ScanForwardAffine(data, references.matrices))
    {
        TallyForwardAffineHit(bytes, constant, data, hit, references.matrices[hit.reference].data(),
            references.slots[hit.reference]);
    }
}

void TallyBoxedUpdate(UINT bytes)
{
    ++g_scanTallies.boxed[bytes];
}

void TallyUpload(UINT bytes, bool constant, std::span<const float> data, const std::vector<CameraScanHit>& hits,
    bool patched)
{
    ++g_scanTallies.uploads[bytes];
    for (const CameraScanHit& hit : hits)
    {
        TallyHit(bytes, constant, data, hit, patched);
    }
    TallyInverseUpload(bytes, constant, data, patched);
    TallyAffineUpload(bytes, constant, data, patched);
    TallyCornerRayUpload(bytes, constant, data, patched);
    TallyForwardAffineUpload(bytes, constant, data, patched);
    TallyUnmatched208(bytes, data, patched);
}

void AppendDumpBytes(const void* data, size_t size)
{
    const uint8_t* begin = static_cast<const uint8_t*>(data);
    g_dumpBuffer.insert(g_dumpBuffer.end(), begin, begin + size);
}

void AppendDumpRecord(UINT bytes, bool constant, const float* floats, size_t floatCount, CameraBufferKind kind)
{
    if (!g_dumping.load() || g_scanFrame.load() >= kDumpFrames)
    {
        return;
    }
    if (g_dumpBuffer.size() >= kDumpMaxBytes)
    {
        return;
    }
    const uint32_t frame = static_cast<uint32_t>(g_scanFrame.load());
    uint32_t recordBytes = bytes;
    if (recordBytes != static_cast<uint32_t>(floatCount * sizeof(float)))
    {
        recordBytes = static_cast<uint32_t>(floatCount * sizeof(float));
    }
    const uint8_t constantByte = constant ? static_cast<uint8_t>(1) : static_cast<uint8_t>(0);
    const uint8_t kindByte = static_cast<uint8_t>(kind);
    const uint16_t reserved = 0;
    AppendDumpBytes(&frame, sizeof(frame));
    AppendDumpBytes(&recordBytes, sizeof(recordBytes));
    AppendDumpBytes(&constantByte, sizeof(constantByte));
    AppendDumpBytes(&kindByte, sizeof(kindByte));
    AppendDumpBytes(&reserved, sizeof(reserved));
    AppendDumpBytes(floats, recordBytes);
    ++g_dumpRecords;
}

void ScanUpload(UINT bytes, bool constant, const float* floats, size_t floatCount)
{
    if (!g_scanning.load())
    {
        return;
    }
    const float p00 = g_p00.load();
    const float p11 = g_p11.load();
    const std::span<const float> data(floats, floatCount);
    std::vector<CameraScanHit> hits;
    CameraBufferKind kind = CameraBufferKind::None;
    if (p00 != 0.0f && p11 != 0.0f)
    {
        hits = ScanCameraLike(data, p00, p11);
        kind = ClassifyCameraBuffer(data, p00, p11);
    }
    std::lock_guard lock(g_scanMutex);
    if (!g_scanning.load())
    {
        return;
    }
    AppendDumpRecord(bytes, constant, floats, floatCount, kind);
    if (kind != CameraBufferKind::None)
    {
        CaptureScanReferences(data, kind);
    }
    TallyUpload(bytes, constant, data, hits, kind != CameraBufferKind::None);
}

void ScanMappedUpload(const MappedBuffer& mapped)
{
    ScanUpload(
        mapped.bytes, mapped.constant, static_cast<const float*>(mapped.data), mapped.bytes / sizeof(float));
}

bool IsConstantBufferResource(ID3D11Resource* resource)
{
    if (!resource)
    {
        return false;
    }
    D3D11_RESOURCE_DIMENSION dimension{};
    resource->GetType(&dimension);
    if (dimension != D3D11_RESOURCE_DIMENSION_BUFFER)
    {
        return false;
    }
    D3D11_BUFFER_DESC desc{};
    static_cast<ID3D11Buffer*>(resource)->GetDesc(&desc);
    return (desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) != 0;
}

void TallyUpdateSubresource1(ID3D11Resource* resource)
{
    const bool constant = IsConstantBufferResource(resource);
    std::lock_guard lock(g_scanMutex);
    if (constant)
    {
        ++g_scanTallies.update1Cb;
        return;
    }
    ++g_scanTallies.update1Other;
}

void ScanUntrackedUpdate(ID3D11Resource* resource, const D3D11_BOX* box, const void* data)
{
    if (!g_scanning.load())
    {
        return;
    }
    const ScanBuffer scan = ScanAnyBuffer(resource);
    if (scan.bytes == 0)
    {
        return;
    }
    if (box)
    {
        std::lock_guard lock(g_scanMutex);
        if (!g_scanning.load())
        {
            return;
        }
        TallyBoxedUpdate(scan.bytes);
        return;
    }
    if (data)
    {
        ScanUpload(scan.bytes, scan.constant, static_cast<const float*>(data), scan.bytes / sizeof(float));
    }
}

using SizeCount = std::pair<UINT, uint64_t>;
using HitCount = std::pair<ScanKey, ScanHitEntry>;
using InverseHitCount = std::pair<InverseScanKey, InverseScanHitEntry>;
using AffineHitCount = std::pair<AffineScanKey, AffineScanHitEntry>;
using CornerRayHitCount = std::pair<CornerRayScanKey, CornerRayScanHitEntry>;
using ForwardAffineHitCount = std::pair<ForwardAffineScanKey, ForwardAffineScanHitEntry>;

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

bool InverseHitOrder(const InverseHitCount& a, const InverseHitCount& b)
{
    if (a.second.count != b.second.count)
    {
        return a.second.count > b.second.count;
    }
    return a.first < b.first;
}

std::vector<InverseHitCount> TopInverseHits(const std::map<InverseScanKey, InverseScanHitEntry>& hits)
{
    std::vector<InverseHitCount> sorted(hits.begin(), hits.end());
    std::sort(sorted.begin(), sorted.end(), InverseHitOrder);
    if (sorted.size() > kScanTopHits)
    {
        sorted.resize(kScanTopHits);
    }
    return sorted;
}

bool AffineHitOrder(const AffineHitCount& a, const AffineHitCount& b)
{
    if (a.second.count != b.second.count)
    {
        return a.second.count > b.second.count;
    }
    return a.first < b.first;
}

std::vector<AffineHitCount> TopAffineHits(const std::map<AffineScanKey, AffineScanHitEntry>& hits)
{
    std::vector<AffineHitCount> sorted(hits.begin(), hits.end());
    std::sort(sorted.begin(), sorted.end(), AffineHitOrder);
    if (sorted.size() > kScanTopHits)
    {
        sorted.resize(kScanTopHits);
    }
    return sorted;
}

bool CornerRayHitOrder(const CornerRayHitCount& a, const CornerRayHitCount& b)
{
    if (a.second.count != b.second.count)
    {
        return a.second.count > b.second.count;
    }
    return a.first < b.first;
}

std::vector<CornerRayHitCount> TopCornerRayHits(const std::map<CornerRayScanKey, CornerRayScanHitEntry>& hits)
{
    std::vector<CornerRayHitCount> sorted(hits.begin(), hits.end());
    std::sort(sorted.begin(), sorted.end(), CornerRayHitOrder);
    if (sorted.size() > kScanTopHits)
    {
        sorted.resize(kScanTopHits);
    }
    return sorted;
}

bool ForwardAffineHitOrder(const ForwardAffineHitCount& a, const ForwardAffineHitCount& b)
{
    if (a.second.count != b.second.count)
    {
        return a.second.count > b.second.count;
    }
    return a.first < b.first;
}

std::vector<ForwardAffineHitCount> TopForwardAffineHits(
    const std::map<ForwardAffineScanKey, ForwardAffineScanHitEntry>& hits)
{
    std::vector<ForwardAffineHitCount> sorted(hits.begin(), hits.end());
    std::sort(sorted.begin(), sorted.end(), ForwardAffineHitOrder);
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

void LogScanBig(const ScanTallies& tallies)
{
    std::string line = "cbscan big:";
    for (const auto& [bytes, count] : TopSizes(tallies.bigSizes))
    {
        line += " " + std::to_string(bytes) + "x" + std::to_string(count);
    }
    Log(line);
}

void LogScanUpdate1(const ScanTallies& tallies)
{
    Log("cbscan update1: cb " + std::to_string(tallies.update1Cb) + " other "
        + std::to_string(tallies.update1Other));
}

std::string FormatScanHit(const ScanKey& key, const ScanHitEntry& entry)
{
    std::string line = "cbscan hit bytes=" + std::to_string(key.bytes) + " cb=" + (key.cb ? "1" : "0") + " off="
        + std::to_string(key.offset) + " T=" + (key.transposed ? "1" : "0") + " strict="
        + (key.strict ? "1" : "0") + " patched=" + (key.patched ? "1" : "0") + " count="
        + std::to_string(entry.count) + " zrow=" + std::to_string(entry.zRowRatio) + " w="
        + std::to_string(entry.row2w) + " m=";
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

const char* InverseReferenceName(size_t reference)
{
    switch (reference)
    {
    case kScanReferenceVp:
        return "vp";
    case kScanReferenceProjection:
        return "p";
    case kScanReferenceRelative:
        return "rel";
    default:
        break;
    }
    return "vp272";
}

std::string FormatInverseScanHit(const InverseScanKey& key, const InverseScanHitEntry& entry)
{
    std::string line = "cbscan inv bytes=" + std::to_string(key.bytes) + " cb=" + (key.cb ? "1" : "0") + " off="
        + std::to_string(key.offset) + " T=" + (key.transposed ? "1" : "0") + " ref="
        + InverseReferenceName(key.reference) + " patched=" + (key.patched ? "1" : "0") + " count="
        + std::to_string(entry.count) + " s=" + std::to_string(entry.scale) + " m=";
    for (size_t i = 0; i < entry.matrix.size(); ++i)
    {
        line += (i == 0 ? "" : " ") + std::to_string(entry.matrix[i]);
    }
    return line;
}

void LogInverseScanHits(const ScanTallies& tallies)
{
    for (const auto& [key, entry] : TopInverseHits(tallies.inverseHits))
    {
        Log(FormatInverseScanHit(key, entry));
    }
}

std::string FormatAffineScanHit(const AffineScanKey& key, const AffineScanHitEntry& entry)
{
    std::string line = "cbscan aff bytes=" + std::to_string(key.bytes) + " cb=" + (key.cb ? "1" : "0") + " off="
        + std::to_string(key.offset) + " T=" + (key.transposed ? "1" : "0") + " ref="
        + InverseReferenceName(key.reference) + " patched=" + (key.patched ? "1" : "0") + " count="
        + std::to_string(entry.count) + " m=";
    for (size_t i = 0; i < entry.matrix.size(); ++i)
    {
        line += (i == 0 ? "" : " ") + std::to_string(entry.matrix[i]);
    }
    line += " q=";
    for (size_t i = 0; i < entry.q.size(); ++i)
    {
        line += (i == 0 ? "" : " ") + std::to_string(entry.q[i]);
    }
    return line;
}

void LogAffineScanHits(const ScanTallies& tallies)
{
    for (const auto& [key, entry] : TopAffineHits(tallies.affineHits))
    {
        Log(FormatAffineScanHit(key, entry));
    }
}

std::string FormatCornerRayScanHit(const CornerRayScanKey& key, const CornerRayScanHitEntry& entry)
{
    std::string line = "cbscan ray bytes=" + std::to_string(key.bytes) + " cb=" + (key.cb ? "1" : "0") + " off="
        + std::to_string(key.offset) + " ref=" + InverseReferenceName(key.reference) + " count="
        + std::to_string(entry.count) + " ndc=" + std::to_string(entry.ndcX) + "," + std::to_string(entry.ndcY)
        + " v=";
    for (size_t i = 0; i < entry.v.size(); ++i)
    {
        line += (i == 0 ? "" : " ") + std::to_string(entry.v[i]);
    }
    return line;
}

void LogCornerRayScanHits(const ScanTallies& tallies)
{
    for (const auto& [key, entry] : TopCornerRayHits(tallies.cornerRayHits))
    {
        Log(FormatCornerRayScanHit(key, entry));
    }
}

std::string FormatForwardAffineScanHit(const ForwardAffineScanKey& key, const ForwardAffineScanHitEntry& entry)
{
    std::string line = "cbscan faff bytes=" + std::to_string(key.bytes) + " cb=" + (key.cb ? "1" : "0") + " off="
        + std::to_string(key.offset) + " T=" + (key.transposed ? "1" : "0") + " ref="
        + InverseReferenceName(key.reference) + " count=" + std::to_string(entry.count) + " m=";
    for (size_t i = 0; i < entry.matrix.size(); ++i)
    {
        line += (i == 0 ? "" : " ") + std::to_string(entry.matrix[i]);
    }
    line += " q=";
    for (size_t i = 0; i < entry.q.size(); ++i)
    {
        line += (i == 0 ? "" : " ") + std::to_string(entry.q[i]);
    }
    return line;
}

void LogForwardAffineScanHits(const ScanTallies& tallies)
{
    for (const auto& [key, entry] : TopForwardAffineHits(tallies.forwardAffineHits))
    {
        Log(FormatForwardAffineScanHit(key, entry));
    }
}

void LogScanBoxed(const ScanTallies& tallies)
{
    if (tallies.boxed.empty())
    {
        return;
    }
    std::string line = "cbscan boxed:";
    for (const auto& [bytes, count] : TopSizes(tallies.boxed))
    {
        line += " " + std::to_string(bytes) + "x" + std::to_string(count);
    }
    Log(line);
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
    LogScanBig(tallies);
    LogScanUpdate1(tallies);
    LogScanHits(tallies);
    LogInverseScanHits(tallies);
    LogAffineScanHits(tallies);
    LogCornerRayScanHits(tallies);
    LogForwardAffineScanHits(tallies);
    LogScanBoxed(tallies);
    LogScanUnmatched208(tallies);
}

ScanTallies TakeScanTallies()
{
    std::lock_guard lock(g_scanMutex);
    ScanTallies tallies;
    tallies.uploads.swap(g_scanTallies.uploads);
    tallies.hits.swap(g_scanTallies.hits);
    tallies.inverseHits.swap(g_scanTallies.inverseHits);
    tallies.affineHits.swap(g_scanTallies.affineHits);
    tallies.cornerRayHits.swap(g_scanTallies.cornerRayHits);
    tallies.forwardAffineHits.swap(g_scanTallies.forwardAffineHits);
    tallies.boxed.swap(g_scanTallies.boxed);
    tallies.bigSizes.swap(g_scanTallies.bigSizes);
    tallies.update1Cb = g_scanTallies.update1Cb;
    tallies.update1Other = g_scanTallies.update1Other;
    g_scanTallies.update1Cb = 0;
    g_scanTallies.update1Other = 0;
    tallies.unmatched208.swap(g_scanTallies.unmatched208);
    return tallies;
}

void ResetScanReferences()
{
    std::lock_guard lock(g_scanMutex);
    g_scanReferences = ScanReferences{};
}

void ResetUpdate1Tallies()
{
    std::lock_guard lock(g_scanMutex);
    g_scanTallies.update1Cb = 0;
    g_scanTallies.update1Other = 0;
}

bool ConsumeDumpTrigger()
{
    const auto trigger = AbsolutePathInThisDLLDirectory("ACUUpscale-cbdump.txt");
    std::error_code error;
    if (!std::filesystem::exists(trigger, error))
    {
        return false;
    }
    std::filesystem::remove(trigger, error);
    return true;
}

void ResetDump()
{
    std::lock_guard lock(g_scanMutex);
    g_dumpBuffer.clear();
    g_dumpRecords = 0;
    g_scanFrame.store(0);
}

bool WriteDumpFile(const std::vector<uint8_t>& buffer)
{
    std::ofstream out(
        AbsolutePathInThisDLLDirectory("ACUUpscale-cbdump.bin"), std::ios::binary | std::ios::trunc);
    if (!out)
    {
        return false;
    }
    out.write("CBD1", 4);
    if (!buffer.empty())
    {
        out.write(
            reinterpret_cast<const char*>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
    }
    out.flush();
    return static_cast<bool>(out);
}

void WriteDump()
{
    if (!g_dumping.load())
    {
        return;
    }
    std::vector<uint8_t> buffer;
    size_t records = 0;
    {
        std::lock_guard lock(g_scanMutex);
        buffer.swap(g_dumpBuffer);
        records = g_dumpRecords;
        g_dumpRecords = 0;
        g_dumping.store(false);
    }
    const size_t bytes = buffer.size();
    if (!WriteDumpFile(buffer))
    {
        Log("cbscan dump: write failed");
        return;
    }
    Log("cbscan dump: " + std::to_string(records) + " records " + std::to_string(bytes)
        + " bytes -> ACUUpscale-cbdump.bin");
}

void EndScanWindow()
{
    g_scanning.store(false);
    LogScanReport(TakeScanTallies());
    WriteDump();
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

bool RedirectShadowMap(ID3D11DeviceContext* self, ID3D11Resource* resource, D3D11_MAPPED_SUBRESOURCE& mapped)
{
    const UINT bytes = ConstantBufferBytes(resource);
    if (bytes == 0)
    {
        return false;
    }
    auto* slot = g_shadowMaps.Claim(self, resource, mapped.pData, bytes);
    if (!slot)
    {
        return false;
    }
    mapped.pData = slot->data;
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
        if (sub == 0 && type == D3D11_MAP_WRITE_DISCARD && !g_scanning.load()
            && RedirectShadowMap(self, resource, *mapped))
        {
            return result;
        }
        RememberMapped(self, resource, mapped->pData);
    }
    return result;
}

void STDMETHODCALLTYPE HookUnmap(ID3D11DeviceContext* self, ID3D11Resource* resource, UINT sub)
{
    auto* shadow = sub == 0 ? g_shadowMaps.Find(self, resource) : nullptr;
    if (shadow)
    {
        ScanMappedUpload({self, resource, shadow->data, static_cast<UINT>(shadow->bytes), true});
        PatchData(self, std::span<float>(reinterpret_cast<float*>(shadow->data), shadow->bytes / sizeof(float)), g_viaMap);
        std::memcpy(shadow->real, shadow->data, shadow->bytes);
        g_shadowMaps.Release(*shadow);
    }
    else if (sub == 0 && t_mapped && t_mapped->context == self && t_mapped->resource == resource)
    {
        const MappedBuffer mapped = *t_mapped;
        t_mapped.reset();
        ScanMappedUpload(mapped);
        if (mapped.constant && IsPatchedConstantBufferSize(mapped.bytes))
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
    ScanUpload(bytes, true, static_cast<const float*>(data), bytes / sizeof(float));
    // The source belongs to the caller and may be reused, so patch a copy.
    std::array<float, kCopyFloatsMax> copy{};
    std::memcpy(copy.data(), data, bytes);
    PatchData(self, std::span<float>(copy.data(), bytes / sizeof(float)), g_viaUpdate);
    original(self, resource, sub, box, copy.data(), rowPitch, depthPitch);
}

void STDMETHODCALLTYPE HookUpdateSubresource1(ID3D11DeviceContext* self, ID3D11Resource* resource, UINT sub,
    const D3D11_BOX* box, const void* data, UINT rowPitch, UINT depthPitch, UINT copyFlags)
{
    using Fn = decltype(&HookUpdateSubresource1);
    const Fn original = reinterpret_cast<Fn>(g_originalUpdateSubresource1);
    TallyUpdateSubresource1(resource);
    ScanUntrackedUpdate(resource, box, data);
    original(self, resource, sub, box, data, rowPitch, depthPitch, copyFlags);
}

bool SupportsUpdateSubresource1(ID3D11DeviceContext* context)
{
    ID3D11DeviceContext1* context1 = nullptr;
    const HRESULT result
        = context->QueryInterface(__uuidof(ID3D11DeviceContext1), reinterpret_cast<void**>(&context1));
    if (FAILED(result) || !context1)
    {
        return false;
    }
    // The hook writes into the base context vtable, so the 11.1 interface must be the same object.
    const bool sameObject = static_cast<void*>(context1) == static_cast<void*>(context);
    context1->Release();
    return sameObject;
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
    const bool hasUpdateSubresource1 = SupportsUpdateSubresource1(context);
    context->Release();
    g_originalMap = vtable[D::Map];
    g_originalUnmap = vtable[D::Unmap];
    g_originalUpdateSubresource = vtable[D::UpdateSubresource];
    g_offsetForUpload.store(offsetForUpload);
    g_installed = WriteVtableSlot(vtable, D::Map, reinterpret_cast<void*>(&HookMap))
        && WriteVtableSlot(vtable, D::Unmap, reinterpret_cast<void*>(&HookUnmap))
        && WriteVtableSlot(vtable, D::UpdateSubresource, reinterpret_cast<void*>(&HookUpdateSubresource));
    if (g_installed && hasUpdateSubresource1)
    {
        g_originalUpdateSubresource1 = vtable[D::UpdateSubresource1];
        g_installed
            = WriteVtableSlot(vtable, D::UpdateSubresource1, reinterpret_cast<void*>(&HookUpdateSubresource1));
    }
    return g_installed;
}

void SetProjectionScale(float p00, float p11)
{
    g_p00.store(p00);
    g_p11.store(p11);
}

void SetKindMask(uint32_t mask)
{
    g_kindMask.store(mask);
}

void Tick()
{
    if (g_scanWindowLeft > 0)
    {
        g_scanFrame.fetch_add(1);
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
        ResetScanReferences();
        ResetUpdate1Tallies();
        ResetDump();
        g_dumping.store(ConsumeDumpTrigger());
        g_scanWindowLeft = kScanWindowFrames;
        g_scanning.store(true);
        Log("cbscan: armed");
    }
}

std::string TakeStats()
{
    const int camera608 = g_camera608.exchange(0);
    const int alt608 = g_camera608alt.exchange(0);
    const int vp208 = g_vp208.exchange(0);
    const int vp272 = g_vp272.exchange(0);
    const int inv496 = g_inv496.exchange(0);
    const int vp4912 = g_vp4912.exchange(0);
    const int px128 = g_pixel128.exchange(0);
    const int tan112 = g_tan112.exchange(0);
    const int tile7008 = g_tile7008.exchange(0);
    const int tile5200 = g_tile5200.exchange(0);
    const int masked = g_masked.exchange(0);
    const int map = g_viaMap.exchange(0);
    const int update = g_viaUpdate.exchange(0);
    const int unmatched608 = g_unmatched608.exchange(0);
    const int unmatched208 = g_unmatched208.exchange(0);
    const int unmatched272 = g_unmatched272.exchange(0);
    const int unmatched496 = g_unmatched496.exchange(0);
    const int unmatched4912 = g_unmatched4912.exchange(0);
    const int unmatched128 = g_unmatched128.exchange(0);
    return "camera608 " + std::to_string(camera608) + " alt608 " + std::to_string(alt608) + " vp208 "
        + std::to_string(vp208) + " vp272 " + std::to_string(vp272) + " inv496 " + std::to_string(inv496) + " vp4912 "
        + std::to_string(vp4912) + " px128 " + std::to_string(px128) + " tan112 " + std::to_string(tan112)
        + " tile7008 " + std::to_string(tile7008) + " tile5200 " + std::to_string(tile5200) + " masked "
        + std::to_string(masked) + " via map "
        + std::to_string(map) + " update "
        + std::to_string(update) + " unmatched 608/208/272/496/4912/128 " + std::to_string(unmatched608) + "/"
        + std::to_string(unmatched208) + "/" + std::to_string(unmatched272) + "/" + std::to_string(unmatched496) + "/"
        + std::to_string(unmatched4912) + "/" + std::to_string(unmatched128);
}
}
