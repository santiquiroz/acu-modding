# Contract: keep jitter for render-size fractions (ACUUpscale)

## Why

`contract-upscale-target-jitter.md` jitters camera uploads only for render-size targets. That fixed the minimap,
but the log shows it also stopped jittering half/quarter/eighth render-size passes (880x495, 440x247, 220x123
at render 1760x990), which read the jittered full-size depth and must stay aligned with it. Only targets that
are not the render size or a power-of-two fraction of it (minimap 512x256 / 1024x512, 1x1, 8x8...) should lose
the jitter.

## What

1. `plugins/ACUUpscale/src/UpscaleMath.h` / `.cpp`: add
   `bool IsRenderScaleTarget(unsigned width, unsigned height, unsigned renderWidth, unsigned renderHeight);`
   true when, for some k in {0, 1, 2, 3}, `width == renderWidth >> k && height == renderHeight >> k`
   (floor division: 1760x990 -> 880x495, 440x247, 220x123). Zero render size -> false.
2. `plugins/ACUUpscale/src/CameraJitter.cpp`, `IsRenderSizeTarget`: replace the final
   `return desc.Width == renderWidth && desc.Height == renderHeight;` with
   `return IsRenderScaleTarget(desc.Width, desc.Height, renderWidth, renderHeight);`. Nothing else.
3. `plugins/ACUUpscale/tests/UpscaleMathTests.cpp`: `TestRenderScaleTarget()` called from `main`:
   true for (1760,990), (880,495), (440,247), (220,123) at render 1760x990; false for (110,61) (k=4),
   (512,256), (1024,512), (1,1), (8,8), (2560,1440), (880,494), and for any size with render 0x0.

## Gates

`tools/build-upscale.ps1` clean with `/W4 /WX`, all suites pass (orchestrator runs it). No git commands.
