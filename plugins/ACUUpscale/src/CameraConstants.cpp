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
constexpr size_t kFloats128 = 32;
constexpr size_t kFloats112 = 28;
constexpr size_t kFloats7008 = 1752;
constexpr size_t kFloats5200 = 1300;
constexpr size_t kViewProjection272 = 4;
constexpr size_t kInverseViewProjection496 = 44;
constexpr size_t kViewProjection4912 = 1192;
constexpr size_t kTan112Start = 2;
constexpr size_t kTan112Max = 4;
constexpr size_t kTile7008Start = 4;
constexpr size_t kTile7008Step = 6;
constexpr size_t kTile5200Start0 = 1280;
constexpr size_t kTile5200Step0 = 1282;
constexpr size_t kTile5200Start1 = 1284;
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

float XyzDot(const float* a, const float* b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

float ScreenBias(const float* row, const float* t, float tSquared)
{
    return XyzDot(row, t) / tSquared;
}

void ScreenResidual(const float* row, const float* t, float bias, float* residual)
{
    residual[0] = row[0] - bias * t[0];
    residual[1] = row[1] - bias * t[1];
    residual[2] = row[2] - bias * t[2];
}

float ScreenScale(float residualNorm, float p, float tNorm)
{
    return residualNorm / (p * tNorm);
}

bool ScreenRowMatches(float bias, float scale)
{
    return scale >= 0.25f && std::fabs(bias - scale) <= 0.01f * scale;
}

bool ScreenResidualsOrthogonal(const float* r0, const float* r1, float n0, float n1)
{
    return std::fabs(XyzDot(r0, r1)) <= 1e-3f * n0 * n1;
}

float ScreenTripleProduct(const float* r0, const float* r1, const float* t)
{
    const float cx = r0[1] * r1[2] - r0[2] * r1[1];
    const float cy = r0[2] * r1[0] - r0[0] * r1[2];
    const float cz = r0[0] * r1[1] - r0[1] * r1[0];
    return cx * t[0] + cy * t[1] + cz * t[2];
}

float ScreenScaleSignY(const float* rows)
{
    const float* t = rows + 12;
    const float tNorm = XyzNorm(t);
    if (tNorm <= 1e-3f)
    {
        return -1.0f;
    }
    const float tSquared = tNorm * tNorm;
    const float a0 = ScreenBias(rows, t, tSquared);
    const float a1 = ScreenBias(rows + 4, t, tSquared);
    float r0[3]{};
    float r1[3]{};
    ScreenResidual(rows, t, a0, r0);
    ScreenResidual(rows + 4, t, a1, r1);
    return ScreenTripleProduct(r0, r1, t) < 0.0f ? 1.0f : -1.0f;
}

bool ScreenDecompositionMatches(const float* rows, float p00, float p11, float tNorm)
{
    const float* t = rows + 12;
    const float tSquared = tNorm * tNorm;
    const float a0 = ScreenBias(rows, t, tSquared);
    const float a1 = ScreenBias(rows + 4, t, tSquared);
    float r0[3]{};
    float r1[3]{};
    ScreenResidual(rows, t, a0, r0);
    ScreenResidual(rows + 4, t, a1, r1);
    const float n0 = XyzNorm(r0);
    const float n1 = XyzNorm(r1);
    const float s0 = ScreenScale(n0, p00, tNorm);
    const float s1 = ScreenScale(n1, p11, tNorm);
    if (!ScreenRowMatches(a0, s0))
    {
        return false;
    }
    if (!ScreenRowMatches(a1, s1))
    {
        return false;
    }
    return ScreenResidualsOrthogonal(r0, r1, n0, n1);
}

void JitterScreenScaled(std::span<float> data, ClipOffset jitter)
{
    const float* rows = data.data();
    const float* t = rows + 12;
    const float tNorm = XyzNorm(t);
    if (tNorm <= 1e-3f)
    {
        return;
    }
    const float tSquared = tNorm * tNorm;
    const float a0 = ScreenBias(rows, t, tSquared);
    const float a1 = ScreenBias(rows + 4, t, tSquared);
    const float signY = ScreenScaleSignY(rows);
    for (size_t component = 0; component < 4; ++component)
    {
        data[component] += a0 * jitter.x * data[12 + component];
        data[4 + component] += signY * a1 * jitter.y * data[12 + component];
    }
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

void JitterTanStart(std::span<float> data, size_t offset, ClipOffset jitter)
{
    const float magX = std::fabs(data[offset]);
    const float magY = std::fabs(data[offset + 1]);
    data[offset] -= jitter.x * magX;
    data[offset + 1] += jitter.y * magY;
}

void ApplyTanTileJitter(std::span<float> data, CameraBufferKind kind, ClipOffset jitter)
{
    if (kind == CameraBufferKind::TanFrustum112)
    {
        if (data.size() < kTan112Max + 2)
        {
            return;
        }
        JitterTanStart(data, kTan112Start, jitter);
        JitterTanStart(data, kTan112Max, jitter);
    }
    if (kind == CameraBufferKind::TileLighting7008)
    {
        if (data.size() < kTile7008Start + 2)
        {
            return;
        }
        JitterTanStart(data, kTile7008Start, jitter);
    }
    if (kind == CameraBufferKind::TileLighting5200)
    {
        if (data.size() < kTile5200Start1 + 2)
        {
            return;
        }
        JitterTanStart(data, kTile5200Start0, jitter);
        JitterTanStart(data, kTile5200Start1, jitter);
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

bool IsScreenScaledCameraProjection(std::span<const float> data, size_t offset, float p00, float p11)
{
    if (offset + kMatrixFloats > data.size())
    {
        return false;
    }
    if (!(p00 > 0.0f && p11 > 0.0f))
    {
        return false;
    }
    const float* rows = data.data() + offset;
    if (!IsFiniteWindow(rows))
    {
        return false;
    }
    const float tNorm = XyzNorm(rows + 12);
    if (tNorm <= 1e-3f)
    {
        return false;
    }
    return ScreenDecompositionMatches(rows, p00, p11, tNorm);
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

bool IsInverseCameraProjection(std::span<const float> data, size_t offset, float p00, float p11)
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
    return IsCameraProjection(inverse, 0, p00, p11);
}

bool IsCamera608Layout(std::span<const float> data, float p00, float p11)
{
    return IsCameraProjection(data, kProjection, p00, p11)
        && IsCameraProjection(data, kViewProjection, p00, p11)
        && IsNegativeUnitZRow(data.data() + kProjection + 12);
}

bool IsCamera608AltLayout(std::span<const float> data, float p00, float p11)
{
    return IsCameraProjection(data, kProjection, p00, p11)
        && IsNegativeUnitZRow(data.data() + kProjection + 12)
        && IsInverseCameraProjection(data, kInverseViewProjection, p00, p11);
}

bool TanNear(float actual, float expected)
{
    return std::fabs(actual - expected) <= 1e-4f * std::fabs(expected);
}

bool MatchesTanPair(std::span<const float> data, size_t offset, float expectedX, float expectedY)
{
    if (offset + 2 > data.size())
    {
        return false;
    }
    const float x = data[offset];
    const float y = data[offset + 1];
    return std::isfinite(x) && std::isfinite(y) && TanNear(x, expectedX) && TanNear(y, expectedY);
}

bool MatchesTanStart(std::span<const float> data, size_t offset, float p00, float p11)
{
    return p00 != 0.0f && p11 != 0.0f && MatchesTanPair(data, offset, -1.0f / p00, -1.0f / p11);
}

bool MatchesTanEnd(std::span<const float> data, size_t offset, float p00, float p11)
{
    return p00 != 0.0f && p11 != 0.0f && MatchesTanPair(data, offset, 1.0f / p00, 1.0f / p11);
}

bool MatchesTanStep(std::span<const float> data, size_t offset)
{
    if (offset + 2 > data.size())
    {
        return false;
    }
    const float stepX = data[offset];
    const float stepY = data[offset + 1];
    if (!std::isfinite(stepX) || !std::isfinite(stepY))
    {
        return false;
    }
    if (!(stepX > 0.0f))
    {
        return false;
    }
    return std::fabs(stepX - stepY) <= 1e-4f * stepX;
}

bool IsTanFrustum112(std::span<const float> data, float p00, float p11)
{
    return MatchesTanStart(data, kTan112Start, p00, p11) && MatchesTanEnd(data, kTan112Max, p00, p11);
}

bool IsTileLighting7008(std::span<const float> data, float p00, float p11)
{
    return MatchesTanStart(data, kTile7008Start, p00, p11) && MatchesTanStep(data, kTile7008Step);
}

bool IsTileLighting5200(std::span<const float> data, float p00, float p11)
{
    return MatchesTanStart(data, kTile5200Start0, p00, p11) && MatchesTanStep(data, kTile5200Step0)
        && MatchesTanStart(data, kTile5200Start1, p00, p11) && MatchesTanStep(data, kTile5200Start1 + 2);
}

CameraBufferKind ClassifyTanTileBuffer(std::span<const float> data, float p00, float p11)
{
    if (data.size() == kFloats112)
    {
        return IsTanFrustum112(data, p00, p11) ? CameraBufferKind::TanFrustum112 : CameraBufferKind::None;
    }
    if (data.size() == kFloats7008)
    {
        return IsTileLighting7008(data, p00, p11) ? CameraBufferKind::TileLighting7008 : CameraBufferKind::None;
    }
    if (data.size() == kFloats5200)
    {
        return IsTileLighting5200(data, p00, p11) ? CameraBufferKind::TileLighting5200 : CameraBufferKind::None;
    }
    return CameraBufferKind::None;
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

double UpperLeftMax(const float* product)
{
    double lin = 0.0;
    for (size_t row = 0; row < 3; ++row)
    {
        for (size_t column = 0; column < 3; ++column)
        {
            const double magnitude = std::fabs(static_cast<double>(product[row * 4 + column]));
            if (magnitude > lin)
            {
                lin = magnitude;
            }
        }
    }
    return lin;
}

double AffineDeterminant(const float* product)
{
    const double a00 = static_cast<double>(product[0]);
    const double a01 = static_cast<double>(product[1]);
    const double a02 = static_cast<double>(product[2]);
    const double a10 = static_cast<double>(product[4]);
    const double a11 = static_cast<double>(product[5]);
    const double a12 = static_cast<double>(product[6]);
    const double a20 = static_cast<double>(product[8]);
    const double a21 = static_cast<double>(product[9]);
    const double a22 = static_cast<double>(product[10]);
    return a00 * (a11 * a22 - a12 * a21) - a01 * (a10 * a22 - a12 * a20) + a02 * (a10 * a21 - a11 * a20);
}

bool HasAffineLastRow(const float* product, double lin, double big)
{
    const double rowThreshold = 1e-3 * lin;
    const double cornerThreshold = 1e-6 * big;
    return std::fabs(product[12]) <= rowThreshold && std::fabs(product[13]) <= rowThreshold
        && std::fabs(product[14]) <= rowThreshold && std::fabs(product[15]) >= cornerThreshold;
}

bool HasAffineUpper(const float* product, double lin, double big)
{
    if (!(lin >= 1e-6 * big))
    {
        return false;
    }
    const double determinant = AffineDeterminant(product);
    return std::fabs(determinant) >= 1e-4 * lin * lin * lin;
}

bool IsAffineShape(const float* product, double big)
{
    const double lin = UpperLeftMax(product);
    return HasAffineUpper(product, lin, big) && HasAffineLastRow(product, lin, big);
}

bool IsInverseProduct(const float* product)
{
    const float scale = TraceScale(product);
    return std::isfinite(scale) && std::fabs(scale) > 1e-6f && IsScaledIdentity(product, scale);
}

bool IsDenseWindow(const float* window)
{
    const double threshold = 1e-6 * MaxAbsEntry(window);
    size_t dense = 0;
    for (size_t i = 0; i < kMatrixFloats; ++i)
    {
        if (std::fabs(static_cast<double>(window[i])) > threshold)
        {
            ++dense;
        }
    }
    return dense >= 10;
}

bool IsScreenToAffineOfReference(const float* window, const float* reference)
{
    if (!IsDenseWindow(window))
    {
        return false;
    }
    std::array<float, kMatrixFloats> product{};
    MultiplyWindow(window, reference, product.data());
    if (!IsFiniteWindow(product.data()))
    {
        return false;
    }
    const double big = MaxAbsEntry(product.data());
    if (!(big > 1e-6))
    {
        return false;
    }
    if (!IsAffineShape(product.data(), big))
    {
        return false;
    }
    return !IsInverseProduct(product.data());
}

void ScanAffineOrientation(std::vector<AffineScanHit>& hits, const float* window, size_t offset, bool transposed,
    std::span<const std::array<float, 16>> references)
{
    for (size_t k = 0; k < references.size(); ++k)
    {
        if (IsScreenToAffineOfReference(window, references[k].data()))
        {
            hits.push_back({offset, transposed, k});
        }
    }
}

void ScanAffineWindow(std::vector<AffineScanHit>& hits, std::span<const float> data, size_t offset,
    std::span<const std::array<float, 16>> references)
{
    const float* rows = data.data() + offset;
    if (!IsFiniteWindow(rows))
    {
        return;
    }
    ScanAffineOrientation(hits, rows, offset, false, references);
    std::array<float, kMatrixFloats> transposed{};
    TransposeWindow(rows, transposed.data());
    ScanAffineOrientation(hits, transposed.data(), offset, true, references);
}

size_t CountSignificantEntries(const float* rows)
{
    size_t significant = 0;
    for (size_t i = 0; i < kMatrixFloats; ++i)
    {
        if (std::fabs(static_cast<double>(rows[i])) > 1e-6)
        {
            ++significant;
        }
    }
    return significant;
}

bool HasEnoughSignificantEntries(const float* window, const float* reference)
{
    return CountSignificantEntries(window) >= CountSignificantEntries(reference);
}

bool IsForwardAffineProduct(const float* product)
{
    if (!IsFiniteWindow(product))
    {
        return false;
    }
    const double big = MaxAbsEntry(product);
    if (!(big > 1e-6))
    {
        return false;
    }
    if (!IsAffineShape(product, big))
    {
        return false;
    }
    return !IsInverseProduct(product);
}

bool IsForwardAffineOfReference(const float* window, const float* inverse, const float* reference)
{
    if (!HasEnoughSignificantEntries(window, reference))
    {
        return false;
    }
    std::array<float, kMatrixFloats> product{};
    MultiplyWindow(window, inverse, product.data());
    return IsForwardAffineProduct(product.data());
}

struct InvertedScanReference
{
    std::array<float, kMatrixFloats> inverse{};
    bool valid = false;
};

std::vector<InvertedScanReference> InvertScanReferences(std::span<const std::array<float, 16>> references)
{
    std::vector<InvertedScanReference> inverted(references.size());
    for (size_t k = 0; k < references.size(); ++k)
    {
        inverted[k].valid = InvertWindow(references[k].data(), inverted[k].inverse);
    }
    return inverted;
}

void ScanForwardAffineOrientation(std::vector<AffineScanHit>& hits, const float* window, size_t offset,
    bool transposed, std::span<const std::array<float, 16>> references,
    std::span<const InvertedScanReference> inverted)
{
    for (size_t k = 0; k < references.size(); ++k)
    {
        if (!inverted[k].valid)
        {
            continue;
        }
        if (IsForwardAffineOfReference(window, inverted[k].inverse.data(), references[k].data()))
        {
            hits.push_back({offset, transposed, k});
        }
    }
}

void ScanForwardAffineWindow(std::vector<AffineScanHit>& hits, std::span<const float> data, size_t offset,
    std::span<const std::array<float, 16>> references, std::span<const InvertedScanReference> inverted)
{
    const float* rows = data.data() + offset;
    if (!IsFiniteWindow(rows))
    {
        return;
    }
    ScanForwardAffineOrientation(hits, rows, offset, false, references, inverted);
    std::array<float, kMatrixFloats> transposed{};
    TransposeWindow(rows, transposed.data());
    ScanForwardAffineOrientation(hits, transposed.data(), offset, true, references, inverted);
}

double CornerRayLength(const float* ray)
{
    const double x = static_cast<double>(ray[0]);
    const double y = static_cast<double>(ray[1]);
    const double z = static_cast<double>(ray[2]);
    return std::sqrt(x * x + y * y + z * z);
}

bool IsCornerRayCandidate(const float* ray, double& length)
{
    if (!std::isfinite(ray[0]) || !std::isfinite(ray[1]) || !std::isfinite(ray[2]))
    {
        return false;
    }
    length = CornerRayLength(ray);
    return length >= 1e-6;
}

void ProjectCornerRay(const float* reference, const float* ray, double* clip)
{
    const double x = static_cast<double>(ray[0]);
    const double y = static_cast<double>(ray[1]);
    const double z = static_cast<double>(ray[2]);
    for (size_t row = 0; row < 4; ++row)
    {
        clip[row] = static_cast<double>(reference[row * 4]) * x
            + static_cast<double>(reference[row * 4 + 1]) * y + static_cast<double>(reference[row * 4 + 2]) * z;
    }
}

bool IsCornerRayWValid(double w, double length, double referenceMax)
{
    return std::isfinite(w) && std::fabs(w) > 1e-9 * length * referenceMax;
}

bool IsCornerNdc(double x, double y)
{
    return std::fabs(std::fabs(x) - 1.0) <= 0.02 && std::fabs(std::fabs(y) - 1.0) <= 0.02;
}

bool CornerNdcForReference(const float* reference, const float* ray, double length, float& ndcX, float& ndcY)
{
    std::array<double, 4> clip{};
    ProjectCornerRay(reference, ray, clip.data());
    if (!IsCornerRayWValid(clip[3], length, MaxAbsEntry(reference)))
    {
        return false;
    }
    const double x = clip[0] / clip[3];
    const double y = clip[1] / clip[3];
    if (!IsCornerNdc(x, y))
    {
        return false;
    }
    ndcX = static_cast<float>(x);
    ndcY = static_cast<float>(y);
    return true;
}

void ScanCornerRayWindow(std::vector<CornerRayHit>& hits, std::span<const float> data, size_t offset,
    std::span<const std::array<float, 16>> references)
{
    const float* ray = data.data() + offset;
    double length = 0.0;
    if (!IsCornerRayCandidate(ray, length))
    {
        return;
    }
    for (size_t k = 0; k < references.size(); ++k)
    {
        float ndcX = 0.0f;
        float ndcY = 0.0f;
        if (CornerNdcForReference(references[k].data(), ray, length, ndcX, ndcY))
        {
            hits.push_back({offset, k, ndcX, ndcY});
        }
    }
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
        if (IsCamera608Layout(data, p00, p11))
        {
            return CameraBufferKind::Camera608;
        }
        if (IsCamera608AltLayout(data, p00, p11))
        {
            return CameraBufferKind::Camera608Alt;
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
    if (data.size() == kFloats128)
    {
        return IsScreenScaledCameraProjection(data, 0, p00, p11) ? CameraBufferKind::ScreenViewProjection128
                                                                : CameraBufferKind::None;
    }
    return ClassifyTanTileBuffer(data, p00, p11);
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

std::vector<AffineScanHit> ScanScreenToAffine(
    std::span<const float> data, std::span<const std::array<float, 16>> references)
{
    std::vector<AffineScanHit> hits;
    for (size_t offset = 0; offset + kMatrixFloats <= data.size(); offset += 4)
    {
        ScanAffineWindow(hits, data, offset, references);
    }
    return hits;
}

std::vector<AffineScanHit> ScanForwardAffine(
    std::span<const float> data, std::span<const std::array<float, 16>> references)
{
    std::vector<AffineScanHit> hits;
    const std::vector<InvertedScanReference> inverted = InvertScanReferences(references);
    for (size_t offset = 0; offset + kMatrixFloats <= data.size(); offset += 4)
    {
        ScanForwardAffineWindow(hits, data, offset, references, inverted);
    }
    return hits;
}

std::vector<CornerRayHit> ScanCornerRays(
    std::span<const float> data, std::span<const std::array<float, 16>> references)
{
    std::vector<CornerRayHit> hits;
    for (size_t offset = 0; offset + 4 <= data.size(); offset += 4)
    {
        ScanCornerRayWindow(hits, data, offset, references);
    }
    return hits;
}

void ApplyCamera608Jitter(std::span<float> data, ClipOffset offset, uint32_t matrixMask)
{
    if (data.size() < kInverseViewProjection + kMatrixFloats)
    {
        return;
    }
    if ((matrixMask & 0x01u) != 0)
    {
        JitterDirect(data, kProjection, offset);
    }
    if ((matrixMask & 0x02u) != 0)
    {
        JitterDirect(data, kViewProjection, offset);
    }
    if ((matrixMask & 0x04u) != 0)
    {
        JitterDirect(data, kRelativeViewProjection, offset);
    }
    if ((matrixMask & 0x08u) != 0)
    {
        JitterInverse(data, kInverseProjection, offset);
    }
    if ((matrixMask & 0x10u) != 0)
    {
        JitterInverse(data, kInverseViewProjection, offset);
    }
}

void ApplyClipJitter(std::span<float> data, CameraBufferKind kind, ClipOffset offset)
{
    if (kind == CameraBufferKind::Camera608)
    {
        ApplyCamera608Jitter(data, offset, 0x1F);
        return;
    }
    if (kind == CameraBufferKind::Camera608Alt)
    {
        if (data.size() < kInverseViewProjection + kMatrixFloats)
        {
            return;
        }
        JitterDirect(data, kProjection, offset);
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
    if (kind == CameraBufferKind::ScreenViewProjection128)
    {
        if (data.size() < kMatrixFloats)
        {
            return;
        }
        JitterScreenScaled(data, offset);
    }
    ApplyTanTileJitter(data, kind, offset);
}

ClipOffset PixelToClipOffset(PixelOffset offset, unsigned width, unsigned height)
{
    if (width == 0 || height == 0)
    {
        return {};
    }
    return {2.0f * offset.x / static_cast<float>(width), -2.0f * offset.y / static_cast<float>(height)};
}
