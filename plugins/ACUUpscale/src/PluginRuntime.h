#pragma once

#include <optional>
#include <string>

#include "ProbeFormat.h"
#include "vmath/vmath.h"

struct ID3D11DeviceContext;
struct IDXGISwapChain;

void Log(const std::string& line);
bool WriteVtableSlot(void** vtable, size_t slot, void* value);
IDXGISwapChain* GameSwapchain();
ID3D11DeviceContext* GetImmediateContext();
Matrix16 ToMatrix16(const Matrix4f& source);
std::optional<Matrix16> ReadCameraViewProjection();
std::optional<Matrix16> ReadCameraProjection();
std::optional<Matrix16> ReadCameraTransform();
std::optional<float> ReadCameraFov();
