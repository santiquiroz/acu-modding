#pragma once

#include <optional>

struct ID3D11RenderTargetView;
struct ID3D11DepthStencilView;

namespace SceneSize
{
struct Size
{
    unsigned width = 0;
    unsigned height = 0;
};

// The swapchain can be larger than the 3D scene (a borderless window bigger than the game resolution), so the
// scene size comes from the largest HDR (RGBA16F) target the immediate context binds with a depth of its size.
void Observe(unsigned count, ID3D11RenderTargetView* const* views, ID3D11DepthStencilView* depth);
void EndFrame();
std::optional<Size> Current();
std::optional<Size> Swapchain();
bool Matches(unsigned width, unsigned height);
bool MatchesSwapchain(unsigned width, unsigned height);
}
