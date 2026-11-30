#include "pch.h"

#include "SceneSize.h"

#include "PluginRuntime.h"

#include <wrl/client.h>

#include <atomic>

using Microsoft::WRL::ComPtr;

namespace
{
std::atomic<uint64_t> g_frameLargest{0};
std::atomic<uint64_t> g_published{0};

uint64_t Pack(unsigned width, unsigned height)
{
    return (static_cast<uint64_t>(width) << 32) | height;
}

SceneSize::Size Unpack(uint64_t packed)
{
    return {static_cast<unsigned>(packed >> 32), static_cast<unsigned>(packed & 0xFFFFFFFFu)};
}

uint64_t Area(uint64_t packed)
{
    const SceneSize::Size size = Unpack(packed);
    return static_cast<uint64_t>(size.width) * size.height;
}

std::optional<D3D11_TEXTURE2D_DESC> DescOf(ID3D11View* view)
{
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(resource.As(&texture)))
    {
        return std::nullopt;
    }
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    return desc;
}

std::optional<SceneSize::Size> SwapchainSize()
{
    IDXGISwapChain* swapchain = GameSwapchain();
    DXGI_SWAP_CHAIN_DESC desc{};
    if (!swapchain || FAILED(swapchain->GetDesc(&desc)))
    {
        return std::nullopt;
    }
    return SceneSize::Size{desc.BufferDesc.Width, desc.BufferDesc.Height};
}
}

namespace SceneSize
{
void Observe(unsigned count, ID3D11RenderTargetView* const* views, ID3D11DepthStencilView* depth)
{
    if (count == 0 || !views || !views[0] || !depth)
    {
        return;
    }
    const auto target = DescOf(views[0]);
    const auto depthDesc = DescOf(depth);
    if (!target || !depthDesc || target->Format != DXGI_FORMAT_R16G16B16A16_FLOAT
        || target->Width != depthDesc->Width || target->Height != depthDesc->Height)
    {
        return;
    }
    const uint64_t packed = Pack(target->Width, target->Height);
    uint64_t largest = g_frameLargest.load();
    while (Area(packed) > Area(largest) && !g_frameLargest.compare_exchange_weak(largest, packed))
    {
    }
}

void EndFrame()
{
    const uint64_t largest = g_frameLargest.exchange(0);
    if (largest == 0 || largest == g_published.load())
    {
        return;
    }
    g_published.store(largest);
    const Size size = Unpack(largest);
    const auto swapchain = SwapchainSize().value_or(Size{});
    Log("scene size " + std::to_string(size.width) + "x" + std::to_string(size.height) + " (swapchain "
        + std::to_string(swapchain.width) + "x" + std::to_string(swapchain.height) + ")");
}

std::optional<Size> Current()
{
    const uint64_t published = g_published.load();
    return published ? std::optional<Size>(Unpack(published)) : SwapchainSize();
}

std::optional<Size> Swapchain()
{
    return SwapchainSize();
}

bool Matches(unsigned width, unsigned height)
{
    const auto size = Current();
    return size && size->width == width && size->height == height;
}

bool MatchesSwapchain(unsigned width, unsigned height)
{
    const auto size = SwapchainSize();
    return size && size->width == width && size->height == height;
}
}
