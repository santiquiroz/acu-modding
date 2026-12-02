# Contract: full-screen stretch for the borderless strip (ACUUpscale)

## Why

Internal-resolution mode (`ACU.ini` `WindowMode=1` + `Stretching=1`, scene 1760x990, swapchain 2560x1440) hits
the engine's borderless bug with three monitors: it believes the display is 48:9 and stretches its 16:9 frame
(texture 5, scene + UI) into a centered strip of the back buffer, viewport `853,0,853x1440`. `UpscaleComposite`
hides it during gameplay by overwriting the back buffer with FSR + UI, but only on frames where FSR ran. Every
other frame keeps the squashed strip: the title screen (`ACU_TitleScreen.bk2`), loading screens
(`ACU_Loading.bk2`) and every story video (`SQxx_*_WR.bk2` white rooms, `*_CIN_*.bk2`, `HE*` rifts). Captured
2026-12-02: title and loading render squashed in the middle third. Widening that one viewport to the full back
buffer fixes all of them, and the mode without FSR too.

## 1. Pure function (in `UpscaleMath.h/.cpp`, tests in `tests/UpscaleMathTests.cpp`; write the tests first)

```cpp
struct ViewportRect { float x; float y; float width; float height; };
// The engine stretches its 16:9 frame into a centered full-height strip in borderless mode with several
// monitors; returns the full-target viewport for such a strip and nullopt for anything else.
std::optional<ViewportRect> WidenCentralStrip(const ViewportRect& viewport, unsigned targetWidth, unsigned targetHeight);
```

Strip = target non-zero, `|y| <= 1`, `|height - targetHeight| <= 1`, `width >= targetWidth / 8`,
`width <= targetWidth - 8`, and centered: `|x + width / 2 - targetWidth / 2| <= 2`. Result `{0, 0, W, H}`.

Tests (`TestWidenCentralStrip()`, added to the `main` chain), target 2560x1440 unless stated:
- `{853.333f, 0, 853.333f, 1440}` → `{0, 0, 2560, 1440}`; `{853, 0, 853, 1440}` → full.
- `{320, 0, 1920, 1440}` (centered pillarbox) → full.
- `{0, 0, 2560, 1440}` → nullopt (already full).
- `{0, 0, 1280, 1440}` (left half) → nullopt; `{100, 0, 853, 1440}` (off-center) → nullopt.
- `{853, 10, 853, 1420}` → nullopt; `{1270, 0, 20, 1440}` (narrower than 1/8) → nullopt.
- target 0x0 → nullopt.

## 2. New module `src/StripViewport.h/.cpp` (add the .cpp to `ACUUpscale.vcxproj`)

```cpp
namespace StripViewport
{
void Tick();
}
```

- `Tick()` (called from `main.cpp` next to `SceneControl::Tick()`): installs the hooks once, when
  `GetImmediateContext()` returns a context and `!FrameProbe::IsCapturing()`. Same pattern as
  `CameraJitter::InstallHooks`: read the immediate context vtable, save the current `D::RSSetViewports` and
  `D::OMSetRenderTargets` slots as the originals, `WriteVtableSlot` our hooks (they chain with the other
  modules' hooks on the same slots). Log once: `strip viewport: hooks installed` or the failure.
- `HookOMSetRenderTargets`: call the original. For the immediate context only, record whether `views[0]`
  (count >= 1) is the swapchain back buffer (`GameSwapchain()->GetBuffer(0, ...)` compared with
  `views[0]->GetResource`) and its size. When it is, read the current viewport (`RSGetViewports`) and, if
  `WidenCentralStrip` matches viewport 0, call `self->RSSetViewports` with it (the call goes through the hook
  below, which widens it).
- `HookRSSetViewports`: for the immediate context with the back buffer bound and `count >= 1`, copy the
  viewports, replace viewport 0 by the `WidenCentralStrip` result when it matches (keep MinDepth/MaxDepth),
  and call the original with the copy. Everything else passes through untouched.
- First widening logs once: `strip viewport: widened <x>,<y> <w>x<h> to <W>x<H>`.
- Immediate context only (deferred contexts never draw to the back buffer). No options, no menu entries.

## Verification

- `tools/build-upscale.ps1` (no `-Deploy`: the game may be running) builds with `/W4 /WX`; every suite passes.
- Do not run git add/commit/checkout; leave changes in the working tree. Do not touch other files.

## In-game check (orchestrator)

Deploy with ACU closed; launch in internal mode: title screen and loading screen captures fill the screen
(no black side bars), log shows the widening line, gameplay with FSR unchanged (composite still writes), and
the same with `ACUUpscale-fsr.txt` = `off` (engine stretch now full screen).
