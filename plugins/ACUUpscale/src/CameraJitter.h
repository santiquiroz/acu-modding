#pragma once

#include <optional>

#include "ProbeFormat.h"
#include "UpscaleMath.h"

namespace CameraJitter
{
void Tick();
void SetHaltonMode(bool enabled);
void SetConstantBufferMethod(bool enabled);
void NoteSceneEvaluated();
std::optional<PixelOffset> FrameOffset();
std::optional<Matrix16> FrameViewProjection();
}
