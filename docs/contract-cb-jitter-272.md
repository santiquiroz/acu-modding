# Contract: jitter the forward-depth camera matrix in the 272-byte constant buffer (ACUUpscale)

## Why

With FSR `on jitter`, near geometry (the roof under the player, a chimney, part of a facade) is drawn without jitter,
so FSR cannot accumulate it and it flickers. The one-shot constant buffer scan (`ACUUpscale-cbscan.txt`, 60 frames,
static camera) found the camera's current view-projection in a 272-byte constant buffer at float 4, uploaded about 16
times per frame and never patched. It is the same matrix as the jittered 208-byte buffer (rows 0, 1 and 3 identical)
but with a forward depth row: row 2 = row 3 scaled by 1.000022 with w 175.061 vs 175.157, i.e. `z = w - 0.096`, while
the reversed-depth buffers have row 2 = (~0, ~0, ~0, 0.0961). `IsCameraProjection` rejects it because it requires a
near-zero depth row. Sample from the scan (row-major, floats 4..19):

```
-1.311404  0.352658  0.000521  695.126404
-0.148885 -0.557113  2.344330   40.642200
-0.252267 -0.937735 -0.238867  175.060959
-0.252262 -0.937715 -0.238862  175.157059
```

Not in scope: a 4912-byte buffer at float 1192 holds a forward-depth matrix whose values differ from the current
frame's (probably the previous frame's, for velocities), and a second 608-byte layout with swapped axes; leave both
untouched.

## What

1. `CameraConstants.h`: add `ViewProjection272` to `CameraBufferKind`.
2. `CameraConstants.cpp`:
   - `bool IsForwardDepthCameraProjection(std::span<const float> data, size_t offset, float p00, float p11)` in the
     anonymous namespace: false when `offset + 16 > data.size()` or any of the 16 values is not finite; `r3 =
     |row3.xyz|` must be `> 1e-3`; `|row2.xyz - row3.xyz| <= 1e-3 * r3` (forward depth: the depth row follows the w
     row); `row3.w - row2.w` must be in `(0, 10)` (the near-plane term); rows 0 and 1 scale as in `IsCameraProjection`
     (`MatchesScale(|row0.xyz| / r3, p00)` and the same for row 1 with `p11`, 1 % tolerance).
   - `ClassifyCameraBuffer`: when `data.size() == 68` (272 bytes): `ViewProjection272` if
     `IsForwardDepthCameraProjection(data, 4, p00, p11)`, else `None`. 208 and 608 unchanged.
   - `ApplyClipJitter`: `ViewProjection272` -> `JitterDirect(data, 4, offset)` (size guard `data.size() >= 20`).
3. `CameraBufferJitter.cpp`:
   - `ConstantBufferBytes` also accepts `kBytes272 = 272`.
   - `PatchData` stats: a `g_vp272` counter incremented for that kind; unmatched 272 uploads count in a new
     `g_unmatched272`. `TakeStats` becomes `"camera608 A vp208 B vp272 C via map ... unmatched 608/208/272 x/y/z"`.
   - `HookUnmap`'s patch condition (`mapped.bytes == kBytes208 || mapped.bytes == kBytes608`) also accepts 272.
   - The `UpdateSubresource` copy buffer (`kFloatsMax`) already fits 68 floats; keep it.

## Tests (`tests/CameraConstantsTests.cpp`)

Build the forward-depth matrix from the file's `TestProjection()` / `TestView()` the way the existing tests build VP,
then replace row 2 with row 3 except `row2.w = row3.w - 0.1f` (and `row2.xyz = row3.xyz * 1.00002f`):

- 68-float buffer with it at float 4 -> `ViewProjection272`; at float 0 instead -> `None`.
- The reversed-depth VP (the existing one) at float 4 of a 68-float buffer -> `None`.
- `row3.w - row2.w = 20` -> `None`.
- A NaN in the window -> `None`.
- `ApplyClipJitter(ViewProjection272, {0.25, -0.5})`: floats 4..7 become `row0 + 0.25 * row3`, floats 8..11 become
  `row1 - 0.5 * row3`; floats 0..3 and 12..67 unchanged.

## Gates

`tools/build-upscale.ps1` compiles with `/W4 /WX` and all unit tests pass (the orchestrator runs it, then measures in
game: per-tile jitter-follow ratio on the near geometry should go from about 0 to about 1, and the flicker metric for
`on jitter` should fall toward `on`). Keep functions short (CRAP < 10). Only `CameraConstants.h/.cpp`,
`CameraBufferJitter.cpp` and `tests/CameraConstantsTests.cpp`. No git commands.
