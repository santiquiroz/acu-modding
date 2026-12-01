# Contract: jitter the pixel-space camera projection in the 128-byte constant buffer (ACUUpscale)

## Why

With `on jitter` the sunlit parapet top and the grazing wall flip every frame between blown-out white and dark
blobs (screen-space reflections or another screen-space trace comparing the jittered depth with an unjittered
projection). The forward-affine scan (commit 74980c9, `cbscan-inv\20261130-225427`) found an unpatched 128-byte
constant buffer, uploaded once per frame, whose float 0..15 is the camera view-projection mapped to render-target
pixels: `U = S * VP` with `S = [[880,0,0,880],[0,495,0,495],[0,0,-1,2],[0,0,0,1]]` (880 x 495 = half of the
1760 x 990 render size). Sample (row-major):

```
-1375.608276  -515.836792  -210.058487  765667.312500
 -198.272949  -740.093323  1042.154053  106666.648438
   -0.503072    -1.875808    -0.477863     349.448792
   -0.251533    -0.937893    -0.238929     174.772461
```

It can be recognised without any reference matrix. For rows `i = 0, 1` (with `p = p00, p11`), let `t = row3.xyz`,
`a_i = dot(row_i.xyz, t) / |t|^2`, `r_i = row_i.xyz - a_i * t` and `s_i = |r_i| / (p * |t|)`. For `S * VP` with a
camera VP (whose rows 0 and 1 are orthogonal to row 3 and have norms `p00 |t|`, `p11 |t|`), `a_i` is the bias
`S[i][3]` and `s_i` is `|S[i][i]|`, and both are equal (the bias maps clip -1..1 to 0..size). Checked offline on the
sample: `a0 = s0 = 880.0004`, `a1 = s1 = 495.0001` (relative difference < 1e-7), `r0` orthogonal to `r1` (cosine
3e-8). A plain VP gives `a = 0`, `s = 1` and fails.

Jittering: the camera jitter adds `j.x * w` and `j.y * w` to clip x and y, so `U' = S * J * VP` gives
`row0 += S00 * j.x * row3` and `row1 += S11 * j.y * row3` (all four components; `S` row 3 is `(0,0,0,1)`, so
`row3` of `U` is the VP's row 3). `|S00| = a0`, `|S11| = a1`. The sign of `S11` (y flipped or not) follows from
handedness: a camera VP built from a projection whose row 3 is `(0,0,-1,0)` (ACU's, see `IsNegativeUnitZRow`) and a
proper rotation view has `dot(cross(VP0.xyz, VP1.xyz), VP3.xyz) < 0`; a positive `S00` keeps the sign of that
product for `(r0, r1, t)` when `S11 > 0` and flips it when `S11 < 0`. The sample gives a negative product, so here
`S11 = +495`. Assume `S00 > 0` (bias and scale positive in x).

## What

1. `CameraConstants.h`: add `ScreenViewProjection128` to `CameraBufferKind`.
2. `CameraConstants.cpp`:
   - Pure helpers (anonymous namespace, small, CRAP < 10): the row decomposition above
     (`a_i`, `r_i`, `s_i`), and
     `bool IsScreenScaledCameraProjection(std::span<const float> data, size_t offset, float p00, float p11)`: false
     when the window does not fit or is not finite or `|t| <= 1e-3`; true when for both rows `s_i >= 0.25`,
     `|a_i - s_i| <= 0.01 * s_i`, and `|dot(r0, r1)| <= 1e-3 * |r0| * |r1|`.
   - `float ScreenScaleSignY(const float* rows)`: `+1` when `dot(cross(r0, r1), t) < 0`, else `-1`.
   - `ClassifyCameraBuffer`: when `data.size() == 32` (128 bytes): `ScreenViewProjection128` if
     `IsScreenScaledCameraProjection(data, 0, p00, p11)`, else `None`.
   - `ApplyClipJitter`: `ScreenViewProjection128` -> compute `a0`, `a1` and the y sign from the stored (unjittered)
     rows first, then for each component `c`: `data[c] += a0 * offset.x * data[12 + c]`,
     `data[4 + c] += signY * a1 * offset.y * data[12 + c]`. Floats 16..31 unchanged. Size guard `>= 16`.
3. `CameraBufferJitter.cpp`:
   - `kBytes128 = 128` accepted by `ConstantBufferBytes` and `HookUnmap`'s patch condition (constant buffers only).
     `UpdateSubresource`'s copy buffer already fits.
   - Stats: `g_pixel128` counter and `g_unmatched128`; `TakeStats` becomes
     `"camera608 A alt608 F vp208 B vp272 C inv496 D vp4912 E px128 G via map M update U unmatched 608/208/272/496/4912/128 v/w/x/y/z/q"`.
     Make `TallyUnmatched` count 128 separately (today every unknown size falls into the 208 bucket).

## Tests (`tests/CameraConstantsTests.cpp`)

With the file's `TestProjection()` (row 3 `(0,0,-1,0)`) and `TestView()` (VP = P * V):

- 32-float buffer with `S * VP` at float 0, `S = [[880,0,0,880],[0,495,0,495],[0,0,-1,2],[0,0,0,1]]` ->
  `ScreenViewProjection128`. Same with the UV `S = [[0.5,0,0,0.5],[0,0.5,0,0.5],[0,0,1,0],[0,0,0,1]]` and with the
  y-flipped `S = [[880,0,0,880],[0,-495,0,495],[0,0,-1,2],[0,0,0,1]]` -> `ScreenViewProjection128`.
- `VP` itself in a 32-float buffer -> `None`; a NaN at float 5 -> `None`; `S * VP` at float 4 -> `None`; the same
  matrix in a 52-float (208-byte) buffer is still classified by the 208 rules only (unchanged behaviour).
- `ApplyClipJitter(ScreenViewProjection128, {0.25, -0.5})` on each of the three `S * VP` buffers gives
  `S * Jvp` where `Jvp` is `VP` with `row0 += 0.25 * row3` and `row1 -= 0.5 * row3` (tolerance 1e-4 relative to each
  entry's magnitude, or 1e-3 absolute); floats 16..31 unchanged.

## Gates

`tools/build-upscale.ps1` compiles with `/W4 /WX` and all unit tests pass (the orchestrator runs it, then in game:
the `on jitter` flicker on the parapet must fall). Keep functions short (CRAP < 10). Only `CameraConstants.h/.cpp`,
`CameraBufferJitter.cpp` and `tests/CameraConstantsTests.cpp`. No git commands.
