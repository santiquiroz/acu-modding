#pragma once

#include <optional>

#include "ProbeFormat.h"
#include "UpscaleMath.h"

namespace CameraJitter
{
void Tick();
void SetHaltonMode(bool enabled);
std::optional<PixelOffset> FrameOffset();
std::optional<Matrix16> FrameViewProjection();
}
