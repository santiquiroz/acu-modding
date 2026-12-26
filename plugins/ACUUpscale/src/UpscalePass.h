#pragma once

namespace UpscalePass
{
void Tick();
bool IsEnabled();
void DrawMenu();
bool Present12Requested();
bool FrameGenerationRequested();
bool HudlessRequested();
bool WarmupRequested();
}
