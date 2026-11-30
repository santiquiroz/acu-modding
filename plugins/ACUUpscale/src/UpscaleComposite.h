#pragma once

#include <string>

struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;
struct ID3D11Texture2D;

namespace UpscaleComposite
{
// Armed by a good FSR evaluation, fed the UI copy when the game stretches the scene to the back buffer,
// written out from Tick before ImGui draws. Render-thread only, like UpscalePass.
void Arm(ID3D11Texture2D* upscaled, ID3D11Texture2D* preUi, ID3D11Texture2D* sceneColor);
void SetMaskOptions(float gain, bool showMask);
void OnRenderTargets(ID3D11DeviceContext* context, UINT count, ID3D11RenderTargetView* const* views);
void Compose(ID3D11DeviceContext* context);
void Reset();
std::string Status();
}
