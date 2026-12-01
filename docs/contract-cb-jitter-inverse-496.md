# Contract: jitter the inverse forward-depth camera matrix in the 496-byte constant buffer (ACUUpscale)

## Why

With a constant camera offset (`cb 32 0`) the sunlit near roof breaks while geometry and shadows move: a pass still
reconstructs positions from depth with an unjittered camera, and under Halton jitter that mismatch is the near-surface
texture flicker. The inverse-matrix scan (`cbscan inv`, commit 5e2f3a2) validated itself on the inverses we already
patch (608-byte floats 92 and 108) and found one unpatched inverse: a 496-byte constant buffer holds, at float 44, the
inverse of the forward-depth view-projection we jitter in the 272-byte buffer (`W * VP272 = 0.9999 * I`). Sample
(row-major, as stored, floats 44..59):

```
-0.711052 -0.025316 -5394.848145 5394.715820
 0.191269 -0.094891  -351.992218  351.061890
 0.000384  0.402340  -252.905365  252.673981
 0.000000 -0.000000    -9.998992    9.999214
```

The scan also reported garbage hits with `s = inf` (windows whose product overflows; `inf - inf` is NaN and NaN
comparisons pass the tolerance test). Fix that in the same change.

## What

1. `CameraConstants.h`: add `InverseViewProjection496` to `CameraBufferKind`.
2. `CameraConstants.cpp`:
   - A double-precision 4x4 inverse helper (anonymous namespace), e.g.
     `bool InvertWindow(const float* rows, std::array<float, 16>& inverse)`: Gauss-Jordan with partial pivoting in
     `double`; false when a pivot magnitude is below `1e-12` times the largest absolute input entry, or any result is
     not finite.
   - `bool IsInverseForwardDepthCameraProjection(std::span<const float> data, size_t offset, float p00, float p11)`:
     false when the window does not fit or is not finite; invert it; true when
     `IsForwardDepthCameraProjection(inverse, 0, p00, p11)`.
   - `ClassifyCameraBuffer`: when `data.size() == 124` (496 bytes): `InverseViewProjection496` if
     `IsInverseForwardDepthCameraProjection(data, 44, p00, p11)`, else `None`. Other sizes unchanged.
   - `ApplyClipJitter`: `InverseViewProjection496` -> `JitterInverse(data, 44, offset)` (size guard
     `data.size() >= 60`).
   - `ScanInverseOf`: also reject a window when `s` is not finite or any product entry is not finite.
3. `CameraBufferJitter.cpp`:
   - `kBytes496 = 496` accepted by `ConstantBufferBytes` and by `HookUnmap`'s patch condition (still constant
     buffers only).
   - Stats: `g_inv496` counter for patched uploads and `g_unmatched496` for unmatched 496-byte uploads;
     `TakeStats` becomes `"camera608 A vp208 B vp272 C inv496 D via map M update U unmatched 608/208/272/496 w/x/y/z"`.
   - The `UpdateSubresource` copy buffer (`kFloatsMax` = 152) already fits 124 floats; keep it.

## Tests (`tests/CameraConstantsTests.cpp`)

Use the file's `ForwardDepthMatrix()` and `InvertTestMatrix` helpers:

- 124-float buffer with `inverse(ForwardDepthMatrix())` at float 44 -> `InverseViewProjection496`; the same at float
  40 -> `None`.
- The inverse of the reversed-depth VP at float 44 -> `None`.
- A NaN in the window -> `None`; an all-zero window (singular) -> `None`.
- `ApplyClipJitter(InverseViewProjection496, {0.25, -0.5})`: inverting floats 44..59 afterwards gives
  `ForwardDepthMatrix()` with `row0 += 0.25 * row3` and `row1 -= 0.5 * row3` (tolerance 1e-3 relative to each
  entry's magnitude, or 1e-4 absolute); floats outside 44..59 unchanged.
- `ScanInverseOf` on a window of `1e30` entries with any reference -> no hit.

## Gates

`tools/build-upscale.ps1` compiles with `/W4 /WX` and all unit tests pass (the orchestrator runs it, then in game:
under `cb 32 0` the sunlit roof must keep its texture and move 32 px, and the `on jitter` flicker metric must fall).
Keep functions short (CRAP < 10). Only `CameraConstants.h/.cpp`, `CameraBufferJitter.cpp` and
`tests/CameraConstantsTests.cpp`. No git commands.
