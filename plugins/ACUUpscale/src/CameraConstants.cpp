#include "CameraConstants.h"

#include <cmath>

namespace
{
constexpr size_t kFloats608 = 152;
constexpr size_t kFloats208 = 52;
constexpr size_t kProjection = 40;
constexpr size_t kViewProjection = 56;
constexpr size_t kRelativeViewProjection = 72;
constexpr size_t kInverseProjection = 92;
constexpr size_t kInverseViewProjection = 108;
constexpr size_t kMatrixFloats = 16;

float XyzNorm(const float* row)
{
    return std::sqrt(row[0] * row[0] + row[1] * row[1] + row[2] * row[2]);
}

bool MatchesScale(float actual, float expected)
{
    return std::fabs(actual - expected) <= 0.01f * std::fabs(expected);
}

bool IsCameraProjection(std::span<const float> data, size_t offset, float p00, float p11)
{
    if (offset + kMatrixFloats > data.size())
    {
        return false;
    }
    const float* rows = data.data() + offset;
    const float row3 = XyzNorm(rows + 12);
    if (row3 <= 1e-3f)
    {
        return false;
    }
    if (XyzNorm(rows + 8) > 1e-3f * row3)
    {
        return false;
    }
    const float row2w = rows[11];
    if (!(row2w > 0.0f && row2w < 10.0f))
    {
        return false;
    }
    return MatchesScale(XyzNorm(rows) / row3, p00) && MatchesScale(XyzNorm(rows + 4) / row3, p11);
}

bool IsNegativeUnitZRow(const float* row)
{
    return std::fabs(row[0]) <= 1e-6f && std::fabs(row[1]) <= 1e-6f && std::fabs(row[2] + 1.0f) <= 1e-6f
        && std::fabs(row[3]) <= 1e-6f;
}

void JitterDirect(std::span<float> data, size_t offset, ClipOffset jitter)
{
    for (size_t component = 0; component < 4; ++component)
    {
        data[offset + component] += jitter.x * data[offset + 12 + component];
        data[offset + 4 + component] += jitter.y * data[offset + 12 + component];
    }
}

void JitterInverse(std::span<float> data, size_t offset, ClipOffset jitter)
{
    for (size_t row = 0; row < 4; ++row)
    {
        data[offset + row * 4 + 3] -= jitter.x * data[offset + row * 4] + jitter.y * data[offset + row * 4 + 1];
    }
}
}

CameraBufferKind ClassifyCameraBuffer(std::span<const float> data, float p00, float p11)
{
    if (data.size() == kFloats608)
    {
        if (IsCameraProjection(data, kProjection, p00, p11) && IsCameraProjection(data, kViewProjection, p00, p11)
            && IsNegativeUnitZRow(data.data() + kProjection + 12))
        {
            return CameraBufferKind::Camera608;
        }
        return CameraBufferKind::None;
    }
    if (data.size() == kFloats208)
    {
        return IsCameraProjection(data, 0, p00, p11) ? CameraBufferKind::ViewProjection208 : CameraBufferKind::None;
    }
    return CameraBufferKind::None;
}

void ApplyClipJitter(std::span<float> data, CameraBufferKind kind, ClipOffset offset)
{
    if (kind == CameraBufferKind::Camera608)
    {
        if (data.size() < kInverseViewProjection + kMatrixFloats)
        {
            return;
        }
        JitterDirect(data, kProjection, offset);
        JitterDirect(data, kViewProjection, offset);
        JitterDirect(data, kRelativeViewProjection, offset);
        JitterInverse(data, kInverseProjection, offset);
        JitterInverse(data, kInverseViewProjection, offset);
        return;
    }
    if (kind == CameraBufferKind::ViewProjection208)
    {
        if (data.size() < kMatrixFloats)
        {
            return;
        }
        JitterDirect(data, 0, offset);
    }
}

ClipOffset PixelToClipOffset(PixelOffset offset, unsigned width, unsigned height)
{
    if (width == 0 || height == 0)
    {
        return {};
    }
    return {2.0f * offset.x / static_cast<float>(width), -2.0f * offset.y / static_cast<float>(height)};
}
