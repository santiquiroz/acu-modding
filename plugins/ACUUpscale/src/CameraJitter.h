#pragma once

#include <optional>

#include "UpscaleMath.h"

namespace CameraJitter
{
void Tick();
void SetHaltonMode(bool enabled);
std::optional<PixelOffset> FrameOffset();
}
