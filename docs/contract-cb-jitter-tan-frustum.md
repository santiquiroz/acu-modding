# Contract: jitter the tangent-space frustum parameters of the tiled lighting and AO buffers (ACUUpscale)

## Why

The raw constant-buffer dump (commit b1413ae, `%LOCALAPPDATA%\acu-modding\cbdump\20261130-233539`) shows three
unpatched buffers that rebuild view positions from pixel coordinates with the camera's tangent extents instead of a
matrix (`1/p00 = 0.736380 = tan(half fov x)`, `1/p11 = 0.414214`), so none of the matrix scans could see them:

```
7008 bytes, 1 upload per frame (tile light culling: 16 px tiles, 0.013389 = 16 * 2/(p00*1760), 0.0625 = 1/16)
  floats 4..7   : -0.736380 -0.414214  0.013389  0.013389
  floats 8..11  :  0.018182 -0.032323 -0.999716  1.000505   (tile size and origin in NDC, top-left origin, y down)
5200 bytes, 1 upload per frame (tiled deferred shading)
  floats 1280..1283: -0.736380 -0.414214  0.013389  0.013389
  floats 1284..1287: -0.736380 -0.414214  0.000837  0.000837   (per-pixel step 2/(p00*1760) = 2/(p11*990))
  floats 1292..1295:  0.018182 -0.032323 -0.999716  1.000505
112 bytes, 5 uploads per frame (AO-like pass)
  floats 0..7   :  s s -0.736380 -0.414214  0.736380  0.414214  4500 0   (s = 0.026777 or 0.10711)
```

The tile origin in NDC (`+1` at the top row, y step negative) says pixel rows go down, so the shaders compute the
view-space direction of pixel `(px, py)` (top-left origin) as `(start.x + px * step, start.y + py * step, 1)` with
`start = (-1/p00, -1/p11)`, i.e. `tan.x = ndc.x / p00` and `tan.y = -ndc.y / p11`. Our camera jitter adds `offset`
to NDC (`clip.xy += offset * w`), so the pixel at `ndc_pixel` shows the point whose true NDC is `ndc_pixel - offset`:
`tan.x = (ndc_pixel.x - offset.x) / p00` and `tan.y = -(ndc_pixel.y - offset.y) / p11`. Unpatched, the deferred
lighting (sun shadows, local lights) and the AO evaluate every pixel at a position shifted by the jitter: under a
constant offset (`cb 32 0`) the near sunlit roof shows large flat light polygons and dark shapes that do not move
with the geometry, and under Halton jitter those surfaces flicker (`on jitter` frame diff 4.66 vs 0.65 with `on`).

Fix: shift every tangent-space start (and, for the 112 rectangle, both edges) by the jitter:
`x -= offset.x * (1/p00)`, `y += offset.y * (1/p11)`, with `1/p00`, `1/p11` read as the magnitude of the stored
value itself (`|data[i]|`). Steps and NDC tile values stay unchanged.

## What

1. `CameraConstants.h`: add `TanFrustum112`, `TileLighting7008`, `TileLighting5200` to `CameraBufferKind`.
2. `CameraConstants.cpp` (anonymous namespace helpers, small, CRAP < 10):
   - `bool MatchesTanStart(std::span<const float> data, size_t offset, float p00, float p11)`: window fits, both finite,
     `data[offset]` within `1e-4` relative of `-1/p00` and `data[offset + 1]` within `1e-4` relative of `-1/p11`.
   - `bool MatchesTanStep(std::span<const float> data, size_t offset)`: fits, finite, `data[offset] > 0` and
     `|data[offset] - data[offset + 1]| <= 1e-4 * data[offset]`.
   - `ClassifyCameraBuffer`:
     - 28 floats: `TanFrustum112` when `MatchesTanStart(data, 2, ...)` and `data[4]`, `data[5]` within `1e-4`
       relative of `+1/p00`, `+1/p11`.
     - 1752 floats: `TileLighting7008` when `MatchesTanStart(data, 4, ...)` and `MatchesTanStep(data, 6)`.
     - 1300 floats: `TileLighting5200` when `MatchesTanStart(data, 1280, ...)`, `MatchesTanStep(data, 1282)`,
       `MatchesTanStart(data, 1284, ...)` and `MatchesTanStep(data, 1286)`.
     - Otherwise `None` for those sizes. Keep the function flat (one helper per size if needed).
   - `void JitterTanStart(std::span<float> data, size_t offset, ClipOffset offset)` (name the second parameter
     differently): `data[o] -= offset.x * |data[o]|`, `data[o + 1] += offset.y * |data[o + 1]|`.
   - `ApplyClipJitter`: `TanFrustum112` -> `JitterTanStart(data, 2)` and, for the max edge,
     `data[4] -= offset.x * |data[4]|`, `data[5] += offset.y * |data[5]|` (size guard `>= 6`). `TileLighting7008` ->
     `JitterTanStart(data, 4)` (guard `>= 6`). `TileLighting5200` -> `JitterTanStart(data, 1280)` and
     `JitterTanStart(data, 1284)` (guard `>= 1286`). Compute each magnitude from the value before changing it.
3. `CameraBufferJitter.cpp`:
   - Sizes 112, 5200, 7008 become patchable constant buffers. Replace the duplicated size lists in
     `ConstantBufferBytes` and in `HookUnmap`'s patch condition with one helper
     `bool IsPatchedConstantBufferSize(UINT bytes)` covering all patched sizes.
   - `kCopyFloatsMax` must hold the largest patched size: 1752 floats (7008 bytes).
   - Stats: counters `g_tan112`, `g_tile7008`, `g_tile5200`; `TakeStats` appends ` tan112 H tile7008 I tile5200 J`
     right after `px128 G`. Check every switch/if over `CameraBufferKind` in the file handles the new values (count
     each in its own counter; none of them is a reference for the scans).

## Tests (`tests/CameraConstantsTests.cpp`)

With the file's test `p00`/`p11` (from `TestProjection()`):

- 28-float buffer, floats 0..7 = `0.026777, 0.026777, -1/p00, -1/p11, 1/p00, 1/p11, 4500, 0` -> `TanFrustum112`;
  float 4 = `+0.9/p00` -> `None`; NaN at float 3 -> `None`; same values in a 32-float buffer -> not `TanFrustum112`.
- 1752-float buffer, floats 4..11 = `-1/p00, -1/p11, 0.013389, 0.013389, 0.018182, -0.032323, -0.999716, 1.000505`
  -> `TileLighting7008`; float 7 = `0.02` -> `None`.
- 1300-float buffer with the two starts and steps at 1280 and 1284 -> `TileLighting5200`; only the first pair ->
  `None`.
- `ApplyClipJitter` with `{0.25, -0.5}`: 112 -> floats 2..5 become `-1/p00 - 0.25/p00`, `-1/p11 - 0.5/p11`,
  `1/p00 - 0.25/p00`, `1/p11 - 0.5/p11`, floats 0, 1, 6, 7 unchanged; 7008 -> floats 4, 5 become
  `-1.25/p00`, `-1.5/p11`, floats 6..11 unchanged; 5200 -> floats 1280, 1281, 1284, 1285 shifted the same way,
  1282, 1283, 1286, 1287 and 1292..1295 unchanged. Tolerance `1e-6` absolute.

## Gates

`tools/build-upscale.ps1` compiles with `/W4 /WX` and all unit tests pass (the orchestrator runs it, then in game:
under `cb 32 0` the near roof keeps its lighting and moves 32 px, and the `on jitter` flicker metric falls). Keep
functions short (CRAP < 10). Only `CameraConstants.h/.cpp`, `CameraBufferJitter.cpp` and
`tests/CameraConstantsTests.cpp`. No git commands.
