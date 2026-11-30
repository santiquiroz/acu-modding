#pragma once

#include <optional>
#include <string>

#include "CameraConstants.h"

struct ID3D11DeviceContext;

namespace CameraBufferJitter
{
using OffsetForUpload = std::optional<ClipOffset> (*)(ID3D11DeviceContext* context);
bool Install(OffsetForUpload offsetForUpload);
void SetProjectionScale(float p00, float p11);
void Tick();
std::string TakeStats();
}
