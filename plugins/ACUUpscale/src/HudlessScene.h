#pragma once

struct ID3D11DeviceContext;
struct ID3D11Texture2D;

namespace HudlessScene
{
// Captures the back buffer (FSR scene + game UI, before ReShade) and holds the FSR output for Build.
// Render-thread only, like UpscaleComposite.
void CaptureBeforeReshade(ID3D11DeviceContext* context, ID3D11Texture2D* upscaled);
// Rebuilds the scene without UI but with ReShade into target; consumes the capture. False when there is
// no capture ready or sizes/formats do not match.
bool Build(ID3D11DeviceContext* context, ID3D11Texture2D* presented, ID3D11Texture2D* target);
void Reset();
}
