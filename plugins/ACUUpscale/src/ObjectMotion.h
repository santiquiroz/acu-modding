#pragma once

struct ID3D11DeviceContext;
struct ID3D11Texture2D;

namespace ObjectMotion
{
ID3D11Texture2D* Refine(ID3D11DeviceContext* context, ID3D11Texture2D* color, ID3D11Texture2D* motion,
    unsigned width, unsigned height, bool reset);
void Reset();
}
