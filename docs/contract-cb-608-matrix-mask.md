# Contract: per-matrix mask inside the Camera608 jitter (ACUUpscale measurement knob)

## Why

The kind-mask bisect (commit ff55add, dumps `%LOCALAPPDATA%\acu-modding\jitter-dumps\20261201-005308`) shows the
broken FSR input under any non-zero constant-buffer offset (burnt-white roofs with black specks, luma 150 vs 128)
comes only from the `Camera608` patch: masking it alone restores the reference image, patching it alone breaks it.
`Camera608` jitters five matrices (projection, view-projection, relative view-projection, inverse projection,
inverse view-projection); the next bisect needs a switch per matrix.

## What

1. `src/CameraConstants.h/.cpp`: `void ApplyCamera608Jitter(std::span<float> data, ClipOffset offset,
   uint32_t matrixMask)`. Same size guard as the `Camera608` branch of `ApplyClipJitter`. Bit 0 -> `JitterDirect` at
   `kProjection`, bit 1 -> `JitterDirect` at `kViewProjection`, bit 2 -> `JitterDirect` at `kRelativeViewProjection`,
   bit 3 -> `JitterInverse` at `kInverseProjection`, bit 4 -> `JitterInverse` at `kInverseViewProjection`; a cleared bit
   skips that matrix. The `Camera608` branch of `ApplyClipJitter` becomes `ApplyCamera608Jitter(data, offset, 0x1F)`
   (behavior unchanged).
2. `src/CameraBufferJitter.cpp` `PatchData`: when `kind == CameraBufferKind::Camera608`, call
   `ApplyCamera608Jitter(data, *offset, (g_kindMask.load() >> 16) & 0x1F)` instead of `ApplyClipJitter`; everything
   else unchanged (the kind bit 1 check that already exists still skips the whole buffer).

Mask bits for `ACUUpscale-jitter.txt` (`mask=<hex>`): 16 projection, 17 view-projection, 18 relative view-projection,
19 inverse projection, 20 inverse view-projection. Example: `mask=fffdffff` keeps everything but the view-projection
of the 608 buffer.

## Tests (`tests/CameraConstantsTests.cpp`, same style as the existing Camera608 tests)

Build a valid 152-float Camera608 buffer the way the existing Camera608 tests do. With offset
`{0.25, -0.5}`:
- mask `0x1F` produces exactly the same floats as `ApplyClipJitter(data, CameraBufferKind::Camera608, offset)`.
- mask `0x02`: only floats `kViewProjection .. kViewProjection + 15` change (and they equal the `0x1F` result there);
  every other float is bit-identical to the input.
- mask `0x10`: only the inverse view-projection range changes.
- mask `0x00`: buffer unchanged.

## Gates

`tools/build-upscale.ps1` compiles with `/W4 /WX` and all unit tests pass (the orchestrator runs it). Short flat
functions (CRAP < 10). Only `CameraConstants.h/.cpp`, `CameraBufferJitter.cpp`, `tests/CameraConstantsTests.cpp`.
No git commands, no build commands.
