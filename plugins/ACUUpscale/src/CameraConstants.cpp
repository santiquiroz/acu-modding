#include "CameraConstants.h"

#include <array>
#include <cmath>
#include <vector>

namespace
{
constexpr size_t kFloats608 = 152;
constexpr size_t kFloats208 = 52;
constexpr size_t kFloats272 = 68;
constexpr size_t kFloats496 = 124;
constexpr size_t kFloats4912 = 1228;
constexpr size_t kViewProjection272 = 4;
constexpr size_t kInverseViewProjection496 = 44;
constexpr size_t kViewProjection4912 = 1192;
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

float XyzDistance(const float* a, const float* b)
{
    const float x = a[0] - b[0];
    const float y = a[1] - b[1];
    const float z = a[2] - b[2];
    return std::sqrt(x * x + y * y + z * z);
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

bool LooseMatchesScale(float actual, float expected)
{
    return std::fabs(actual - expected) <= 0.02f * std::fabs(expected);
}

bool IsFiniteWindow(const float* window)
{
    for (size_t i = 0; i < kMatrixFloats; ++i)
    {
        if (!std::isfinite(window[i]))
        {
            return false;
        }
    }
    return true;
}

bool ForwardDepthRowsMatch(const float* rows, float row3)
{
    return XyzDistance(rows + 8, rows + 12) <= 1e-3f * row3;
}

bool ForwardDepthNearTerm(float row2w, float row3w)
{
    const float depth = row3w - row2w;
    return depth > 0.0f && depth < 10.0f;
}

bool IsForwardDepthCameraProjection(std::span<const float> data, size_t offset, float p00, float p11)
{
    if (offset + kMatrixFloats > data.size())
    {
        return false;
    }
    const float* rows = data.data() + offset;
    if (!IsFiniteWindow(rows))
    {
        return false;
    }
    const float row3 = XyzNorm(rows + 12);
    if (row3 <= 1e-3f)
    {
        return false;
    }
    if (!ForwardDepthRowsMatch(rows, row3) || !ForwardDepthNearTerm(rows[11], rows[15]))
    {
        return false;
    }
    return MatchesScale(XyzNorm(rows) / row3, p00) && MatchesScale(XyzNorm(rows + 4) / row3, p11);
}

using Augmented44 = std::array<std::array<double, 8>, 4>;

double MaxAbsEntry(const float* rows)
{
    double largest = 0.0;
    for (size_t i = 0; i < kMatrixFloats; ++i)
    {
        const double magnitude = std::fabs(static_cast<double>(rows[i]));
        if (magnitude > largest)
        {
            largest = magnitude;
        }
    }
    return largest;
}

void AugmentWindow(Augmented44& augmented, const float* rows)
{
    for (size_t row = 0; row < 4; ++row)
    {
        for (size_t column = 0; column < 4; ++column)
        {
            augmented[row][column] = static_cast<double>(rows[row * 4 + column]);
            augmented[row][4 + column] = (row == column) ? 1.0 : 0.0;
        }
    }
}

size_t PivotRowFor(const Augmented44& augmented, size_t column)
{
    size_t pivot = column;
    for (size_t row = column + 1; row < 4; ++row)
    {
        if (std::fabs(augmented[row][column]) > std::fabs(augmented[pivot][column]))
        {
            pivot = row;
        }
    }
    return pivot;
}

void SwapAugmentedRows(Augmented44& augmented, size_t a, size_t b)
{
    if (a != b)
    {
        augmented[a].swap(augmented[b]);
    }
}

void NormalizePivotRow(Augmented44& augmented, size_t column)
{
    const double divisor = augmented[column][column];
    for (size_t k = 0; k < 8; ++k)
    {
        augmented[column][k] /= divisor;
    }
}

void EliminatePivotColumn(Augmented44& augmented, size_t column)
{
    for (size_t row = 0; row < 4; ++row)
    {
        if (row == column)
        {
            continue;
        }
        const double factor = augmented[row][column];
        for (size_t k = 0; k < 8; ++k)
        {
            augmented[row][k] -= factor * augmented[column][k];
        }
    }
}

bool StepPivotColumn(Augmented44& augmented, size_t column, double threshold)
{
    const size_t pivot = PivotRowFor(augmented, column);
    if (std::fabs(augmented[pivot][column]) < threshold)
    {
        return false;
    }
    SwapAugmentedRows(augmented, column, pivot);
    NormalizePivotRow(augmented, column);
    EliminatePivotColumn(augmented, column);
    return true;
}

bool CopyInverseResult(const Augmented44& augmented, std::array<float, 16>& inverse)
{
    for (size_t row = 0; row < 4; ++row)
    {
        for (size_t column = 0; column < 4; ++column)
        {
            const double value = augmented[row][4 + column];
            if (!std::isfinite(value))
            {
                return false;
            }
            inverse[row * 4 + column] = static_cast<float>(value);
        }
    }
    return IsFiniteWindow(inverse.data());
}

bool InvertWindow(const float* rows, std::array<float, 16>& inverse)
{
    Augmented44 augmented{};
    AugmentWindow(augmented, rows);
    const double threshold = 1e-12 * MaxAbsEntry(rows);
    for (size_t column = 0; column < 4; ++column)
    {
        if (!StepPivotColumn(augmented, column, threshold))
        {
            return false;
        }
    }
    return CopyInverseResult(augmented, inverse);
}

bool IsInverseForwardDepthCameraProjection(std::span<const float> data, size_t offset, float p00, float p11)
{
    if (offset + kMatrixFloats > data.size())
    {
        return false;
    }
    const float* rows = data.data() + offset;
    if (!IsFiniteWindow(rows))
    {
        return false;
    }
    std::array<float, 16> inverse{};
    if (!InvertWindow(rows, inverse))
    {
        return false;
    }
    return IsForwardDepthCameraProjection(inverse, 0, p00, p11);
}

bool IsLooseCameraLike(const float* rows, float p00, float p11)
{
    const float row3 = XyzNorm(rows + 12);
    if (row3 <= 1e-3f)
    {
        return false;
    }
    return LooseMatchesScale(XyzNorm(rows) / row3, p00) && LooseMatchesScale(XyzNorm(rows + 4) / row3, p11);
}

void TransposeWindow(const float* rows, float* transposed)
{
    for (size_t row = 0; row < 4; ++row)
    {
        for (size_t column = 0; column < 4; ++column)
        {
            transposed[row * 4 + column] = rows[column * 4 + row];
        }
    }
}

void MultiplyWindow(const float* window, const float* reference, float* product)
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

float TraceScale(const float* product)
{
    return (product[0] + product[5] + product[10] + product[15]) * 0.25f;
}

bool IsScaledIdentity(const float* product, float scale)
{
    const float tolerance = 1e-2f * std::fabs(scale);
    for (size_t i = 0; i < kMatrixFloats; ++i)
    {
        const float expected = (i / 4 == i % 4) ? scale : 0.0f;
        if (std::fabs(product[i] - expected) > tolerance)
        {
            return false;
        }
    }
    return true;
}

bool IsInverseOfReference(const float* window, const float* reference, float& scale)
{
    std::array<float, kMatrixFloats> product{};
    MultiplyWindow(window, reference, product.data());
    if (!IsFiniteWindow(product.data()))
    {
        return false;
    }
    const float s = TraceScale(product.data());
    if (!std::isfinite(s) || std::fabs(s) <= 1e-6f || !IsScaledIdentity(product.data(), s))
    {
        return false;
    }
    scale = s;
    return true;
}

void ScanInverseOrientation(std::vector<InverseScanHit>& hits, const float* window, size_t offset, bool transposed,
    std::span<const std::array<float, 16>> references)
{
    for (size_t k = 0; k < references.size(); ++k)
    {
        float scale = 0.0f;
        if (IsInverseOfReference(window, references[k].data(), scale))
        {
            hits.push_back({offset, transposed, k, scale});
        }
    }
}

void ScanInverseWindow(std::vector<InverseScanHit>& hits, std::span<const float> data, size_t offset,
    std::span<const std::array<float, 16>> references)
{
    const float* rows = data.data() + offset;
    if (!IsFiniteWindow(rows))
    {
        return;
    }
    ScanInverseOrientation(hits, rows, offset, false, references);
    std::array<float, kMatrixFloats> transposed{};
    TransposeWindow(rows, transposed.data());
    ScanInverseOrientation(hits, transposed.data(), offset, true, references);
}

void ScanWindow(std::vector<CameraScanHit>& hits, std::span<const float> data, size_t offset, float p00, float p11)
{
    const float* rows = data.data() + offset;
    if (!IsFiniteWindow(rows))
    {
        return;
    }
    if (IsLooseCameraLike(rows, p00, p11))
    {
        hits.push_back(
            {offset, false, IsCameraProjection(data, offset, p00, p11), XyzNorm(rows + 8) / XyzNorm(rows + 12), rows[11]});
    }
    std::array<float, kMatrixFloats> transposed{};
    TransposeWindow(rows, transposed.data());
    if (IsLooseCameraLike(transposed.data(), p00, p11))
    {
        hits.push_back({offset, true, false, XyzNorm(transposed.data() + 8) / XyzNorm(transposed.data() + 12),
            transposed[11]});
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
    if (data.size() == kFloats272)
    {
        return IsForwardDepthCameraProjection(data, kViewProjection272, p00, p11)
            ? CameraBufferKind::ViewProjection272
            : CameraBufferKind::None;
    }
    if (data.size() == kFloats496)
    {
        return IsInverseForwardDepthCameraProjection(data, kInverseViewProjection496, p00, p11)
            ? CameraBufferKind::InverseViewProjection496
            : CameraBufferKind::None;
    }
    if (data.size() == kFloats4912)
    {
        return IsForwardDepthCameraProjection(data, kViewProjection4912, p00, p11)
            ? CameraBufferKind::ViewProjection4912
            : CameraBufferKind::None;
    }
    return CameraBufferKind::None;
}

std::vector<CameraScanHit> ScanCameraLike(std::span<const float> data, float p00, float p11)
{
    std::vector<CameraScanHit> hits;
    for (size_t offset = 0; offset + kMatrixFloats <= data.size(); offset += 4)
    {
        ScanWindow(hits, data, offset, p00, p11);
    }
    return hits;
}

std::vector<InverseScanHit> ScanInverseOf(
    std::span<const float> data, std::span<const std::array<float, 16>> references)
{
    std::vector<InverseScanHit> hits;
    for (size_t offset = 0; offset + kMatrixFloats <= data.size(); offset += 4)
    {
        ScanInverseWindow(hits, data, offset, references);
    }
    return hits;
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
    if (kind == CameraBufferKind::ViewProjection272)
    {
        if (data.size() < kViewProjection272 + kMatrixFloats)
        {
            return;
        }
        JitterDirect(data, kViewProjection272, offset);
    }
    if (kind == CameraBufferKind::ViewProjection4912)
    {
        if (data.size() < kViewProjection4912 + kMatrixFloats)
        {
            return;
        }
        JitterDirect(data, kViewProjection4912, offset);
    }
    if (kind == CameraBufferKind::InverseViewProjection496)
    {
        if (data.size() < kInverseViewProjection496 + kMatrixFloats)
        {
            return;
        }
        JitterInverse(data, kInverseViewProjection496, offset);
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
