#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "UpscaleMath.h"

enum class CameraBufferKind { None, Camera608, Camera608Alt, ViewProjection208, ViewProjection272,
    InverseViewProjection496, ViewProjection4912, ScreenViewProjection128, TanFrustum112, TileLighting7008,
    TileLighting5200 };

struct ClipOffset
{
    float x;
    float y;
};

struct CameraScanHit
{
    size_t offset;
    bool transposed;
    bool strict;
    float zRowRatio;
    float row2w;
};

struct InverseScanHit
{
    size_t offset;
    bool transposed;
    size_t reference;
    float scale;
};

struct AffineScanHit
{
    size_t offset;
    bool transposed;
    size_t reference;
};

struct CornerRayHit
{
    size_t offset;
    size_t reference;
    float ndcX;
    float ndcY;
};

CameraBufferKind ClassifyCameraBuffer(std::span<const float> data, float p00, float p11);
std::vector<CameraScanHit> ScanCameraLike(std::span<const float> data, float p00, float p11);
std::vector<InverseScanHit> ScanInverseOf(
    std::span<const float> data, std::span<const std::array<float, 16>> references);
std::vector<AffineScanHit> ScanScreenToAffine(
    std::span<const float> data, std::span<const std::array<float, 16>> references);
std::vector<AffineScanHit> ScanForwardAffine(
    std::span<const float> data, std::span<const std::array<float, 16>> references);
std::vector<CornerRayHit> ScanCornerRays(
    std::span<const float> data, std::span<const std::array<float, 16>> references);
void ApplyClipJitter(std::span<float> data, CameraBufferKind kind, ClipOffset offset);
void ApplyCamera608Jitter(std::span<float> data, ClipOffset offset, uint32_t matrixMask);
ClipOffset PixelToClipOffset(PixelOffset offset, unsigned width, unsigned height);
