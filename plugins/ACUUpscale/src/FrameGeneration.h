#pragma once

#include <cstdint>
#include <string>
#include <windows.h>

#include "FsrBridge.h"

struct DXGI_SWAP_CHAIN_DESC1;
struct ID3D12Fence;
struct ID3D12GraphicsCommandList;
struct ID3D12Resource;
struct IDXGIFactory2;
struct IDXGISwapChain4;

namespace FrameGeneration
{
IDXGISwapChain4* CreateSwapchain(const FsrBridge::Shared& shared, IDXGIFactory2* factory, HWND hwnd,
    const DXGI_SWAP_CHAIN_DESC1& desc, ID3D12Fence* fence);
void Submitted(uint64_t fenceValue);
bool Prepare(ID3D12GraphicsCommandList* list, const FsrBridge::Shared& shared, uint64_t frameId);
void Configure(uint64_t frameId, bool prepared, ID3D12Resource* hudless);
void Destroy();
std::string Status();
}
