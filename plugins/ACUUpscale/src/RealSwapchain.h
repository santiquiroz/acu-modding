#pragma once

#include <windows.h>

struct IDXGISwapChain;

namespace RealSwapchain
{
IDXGISwapChain* Find(IDXGISwapChain* outer);
bool InstallPresentHook(IDXGISwapChain* real);
using PresentHandler = bool (*)(IDXGISwapChain* real, UINT sync, UINT flags);
void SetPresentHandler(PresentHandler handler);
}
