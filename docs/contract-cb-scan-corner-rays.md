# Contract: find frustum corner rays in the one-shot buffer scan (ACUUpscale)

## Why

Full-screen lighting passes often rebuild world positions from depth with four frustum-corner rays (camera-relative
or view-space directions to the screen corners) interpolated across the quad, not with a matrix. Those rays are
float4 vectors, so none of the matrix scans can see them. If the sun pass uses unjittered rays, every reconstructed
position is off by the jitter, which under a constant offset (`cb 32 0`) is the shadow acne on the sunlit roof and
under Halton jitter is the per-frame shadow flicker on near surfaces.

A corner ray `d` (camera-relative world direction, any length) projects with the camera-relative VP (`rel`, the
608-byte buffer at float 72, no translation) to the screen corner: `c = rel * (d.x, d.y, d.z, 0)` gives
`(c.x / c.w, c.y / c.w) = (+-1, +-1)`. A view-space ray does the same with the projection `p` (608 at float 40).

## What

1. `CameraConstants.h/.cpp` (pure):
   - `struct CornerRayHit { size_t offset; size_t reference; float ndcX; float ndcY; };`
   - `std::vector<CornerRayHit> ScanCornerRays(std::span<const float> data, std::span<const std::array<float, 16>> references);`
     For `offset = 0, 4, 8, ...` while `offset + 4 <= data.size()`: `v = data[offset..offset+2]` (ignore the 4th
     float); skip when any of the three is not finite or `|v| < 1e-6`. For each reference `R` (row-major 4x4):
     `c = R * (v, 0)` in double; skip unless `c.w` is finite and `|c.w| > 1e-9 * |v| * max|R|`; `ndc = c.xy / c.w`;
     a hit when `| |ndc.x| - 1 | <= 0.02` and `| |ndc.y| - 1 | <= 0.02`. Report `{offset, k, ndc.x, ndc.y}`.
   - Small helpers, CRAP < 10.
2. `CameraBufferJitter.cpp`:
   - While scanning, run `ScanCornerRays` on unpatched uploads only (skip when `ClassifyCameraBuffer` recognises the
     upload) with the references `p` and `rel` (and `vp`, `vp272` too; they simply will not hit).
   - Tally by `(bytes, cb, offset, reference)` with a count, the last `ndc`, and the 4 floats at `offset` of the
     first sighting.
   - Report after the affine lines, top 32 by count:
     `cbscan ray bytes=N cb=C off=O ref=... count=K ndc=X,Y v=<4 floats>`.
   Same `g_scanMutex` discipline and reset-on-arm as the other tallies.
3. No change to patching.

## Tests (`tests/CameraConstantsTests.cpp`)

With the file's `TestProjection()` (and its relative VP from `TestView()` without translation):

- Build the 4 view-space corner rays `(+-1/p00, +-1/p11, -1)` (the test projection maps view `-z` forward; derive
  the sign from `TestProjection()` so that `c.w > 0`), store them at floats 8, 12, 16, 20 of a 32-float buffer
  (w = 0): with references `{P}` -> exactly 4 hits at those offsets with `ndc` signs matching each corner.
- A ray to the screen centre `(0, 0, -1)` -> no hit; a zero vector -> no hit; a NaN -> no hit.
- The same rays scaled by 37 -> still 4 hits (length does not matter).

## Gates

`tools/build-upscale.ps1` compiles with `/W4 /WX` and all unit tests pass. Keep functions short (CRAP < 10). Only
`CameraConstants.h/.cpp`, `CameraBufferJitter.cpp` and `tests/CameraConstantsTests.cpp`. No git commands.
