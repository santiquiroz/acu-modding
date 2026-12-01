#pragma once

#include <cstddef>
#include <span>
#include <vector>

#include "UpscaleMath.h"

enum class CameraBufferKind { None, Camera608, ViewProjection208, ViewProjection272 };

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

CameraBufferKind ClassifyCameraBuffer(std::span<const float> data, float p00, float p11);
std::vector<CameraScanHit> ScanCameraLike(std::span<const float> data, float p00, float p11);
void ApplyClipJitter(std::span<float> data, CameraBufferKind kind, ClipOffset offset);
ClipOffset PixelToClipOffset(PixelOffset offset, unsigned width, unsigned height);
