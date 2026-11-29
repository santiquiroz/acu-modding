#include "pch.h"

#include "PluginRuntime.h"

#include <cstring>
#include <fstream>

#include "ACU/HasSwapchain.h"
#include "ACU/RenderValuesHolder.h"
#include "Common_Plugins/Common_PluginSide.h"

void Log(const std::string& line)
{
    std::ofstream(AbsolutePathInThisDLLDirectory("ACUUpscale.log"), std::ios::app) << line << "\n";
}

bool WriteVtableSlot(void** vtable, size_t slot, void* value)
{
    DWORD oldProtect = 0;
    if (!VirtualProtect(&vtable[slot], sizeof(void*), PAGE_READWRITE, &oldProtect))
    {
        return false;
    }
    vtable[slot] = value;
    VirtualProtect(&vtable[slot], sizeof(void*), oldProtect, &oldProtect);
    return true;
}

IDXGISwapChain* GameSwapchain()
{
    HasSwapchain* holder = HasSwapchain::GetSingleton();
    if (!holder || !holder->toSwapchain)
    {
        return nullptr;
    }
    return holder->toSwapchain->swapchain;
}

ID3D11DeviceContext* GetImmediateContext()
{
    IDXGISwapChain* swapchain = GameSwapchain();
    if (!swapchain)
    {
        return nullptr;
    }
    ID3D11Device* device = nullptr;
    if (FAILED(swapchain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device))))
    {
        return nullptr;
    }
    ID3D11DeviceContext* context = nullptr;
    device->GetImmediateContext(&context);
    device->Release();
    return context;
}

Matrix16 ToMatrix16(const Matrix4f& source)
{
    static_assert(sizeof(Matrix4f) == sizeof(float) * 16);
    Matrix16 result{};
    std::memcpy(result.m, &source, sizeof(result.m));
    return result;
}

std::optional<Matrix16> ReadCameraViewProjection()
{
    RenderValuesHolder* holder = RenderValuesHolder::GetSingleton();
    if (!holder)
    {
        return std::nullopt;
    }
    return ToMatrix16(holder->matViewProjection);
}

std::optional<Matrix16> ReadCameraProjection()
{
    RenderValuesHolder* holder = RenderValuesHolder::GetSingleton();
    return holder ? std::optional<Matrix16>(ToMatrix16(holder->matProjection)) : std::nullopt;
}

std::optional<Matrix16> ReadCameraTransform()
{
    RenderValuesHolder* holder = RenderValuesHolder::GetSingleton();
    return holder ? std::optional<Matrix16>(ToMatrix16(holder->cameraTransform)) : std::nullopt;
}

std::optional<float> ReadCameraFov()
{
    RenderValuesHolder* holder = RenderValuesHolder::GetSingleton();
    return holder ? std::optional<float>(holder->fov) : std::nullopt;
}
