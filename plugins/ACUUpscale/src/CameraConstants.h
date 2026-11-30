#pragma once

#include <span>

#include "UpscaleMath.h"

enum class CameraBufferKind { None, Camera608, ViewProjection208 };

struct ClipOffset
{
    float x;
    float y;
};

CameraBufferKind ClassifyCameraBuffer(std::span<const float> data, float p00, float p11);
void ApplyClipJitter(std::span<float> data, CameraBufferKind kind, ClipOffset offset);
ClipOffset PixelToClipOffset(PixelOffset offset, unsigned width, unsigned height);
