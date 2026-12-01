# Contract: find screen-to-world-space matrices (A * VP^-1) in the one-shot buffer scan (ACUUpscale)

## Why

After jittering every camera matrix and inverse the scans found (608, 208, 272, 496, 4912), a constant offset
(`cb 32 0`) still breaks the sunlit near roof into a binary black/white cobble pattern that is stable from frame to
frame: shadow acne. The sun pass most likely maps screen positions straight into shadow-map space with a combined
matrix `L * VP^-1` (L = world-to-light, orthographic, last row `0 0 0 1`), uploaded unjittered. Under Halton jitter
the same half-pixel mismatch flips the shadow test from frame to frame on near surfaces, which is the texture flicker
with `on jitter`. The inverse scan only detects `M * R = s * I`; a combined matrix gives `M * R = L`, an affine
matrix, so it is invisible today. Samples of the 272-byte uploads we do not patch are exactly such `L` matrices
(world-to-cascade), e.g. rows `(-0.2212 0.3044 0 109.2373) (-0.1522 -0.1106 0.3258 77.5879)
(-0.0027 -0.0020 -0.0020 2.0879) (0 0 0 1)`.

## What

1. `CameraConstants.h/.cpp` (pure):
   - `struct AffineScanHit { size_t offset; bool transposed; size_t reference; };`
   - `std::vector<AffineScanHit> ScanScreenToAffine(std::span<const float> data, std::span<const std::array<float, 16>> references);`
     Same walk as `ScanInverseOf` (offsets step 4, skip non-finite windows, window as stored and transposed, every
     reference). `Q = W * R` (double accumulation, like `MultiplyWindow`); with `big = max |Q[i][j]|` over all 16,
     `A` = the upper-left 3x3 of `Q` and `lin = max |A[i][j]|`, a hit when all of: every `Q` entry is finite;
     `big > 1e-6`; `lin >= 1e-6 * big`; `|det(A)| >= 1e-4 * lin^3` (rejects rank-deficient products, which windows
     straddling zero padding or read transposed produce); `|Q[3][0]|, |Q[3][1]|, |Q[3][2]| <= 1e-3 * lin` (relative
     to the linear part, not to `big`, which the translation column dominates); `|Q[3][3]| >= 1e-6 * big`. (Checked
     offline against the test scene: the first version, relative to `big`, also hit transposed windows at offsets 12
     and 24.) Do NOT report a window
     that `ScanInverseOf` would report for the same reference (exact inverses are listed already): skip it when `Q`
     is also a scaled identity under `IsScaledIdentity`.
     Reuse the existing helpers (`IsFiniteWindow`, `TransposeWindow`, `MultiplyWindow`, `IsScaledIdentity`); new
     helpers small (CRAP < 10).
2. `CameraBufferJitter.cpp`:
   - For each scanned upload, run `ScanScreenToAffine` with the same references as the inverse scan and tally by
     `(bytes, cb, offset, transposed, reference, patched)` with a count and the window (16 floats as stored) of the
     first sighting, plus `Q` (16 floats) of the first sighting.
   - Report after the inverse lines, top 32 by count:
     `cbscan aff bytes=N cb=C off=O T=t ref=vp|p|rel|vp272 patched=P count=K m=<16 floats> q=<16 floats>`.
3. No change to patching, `ClassifyCameraBuffer` or `ApplyClipJitter`.

## Tests (`tests/CameraConstantsTests.cpp`)

With `VP` from `TestProjection()` / `TestView()` and `InvertTestMatrix`, and an orthographic
`L = [[0.01,0,0,3],[0,0.02,0,-1],[0,0,0.005,0.5],[0,0,0,1]]`:

- 64-float buffer with `L * inverse(VP)` at float 20, references `{VP}` -> exactly one hit `{20, false, 0}`; stored
  transposed -> `{20, true, 0}`.
- `inverse(VP)` itself at float 20 -> no affine hit (it is an exact inverse).
- `VP` itself -> no hit; an all-zero window -> no hit; a NaN window -> no hit.
- A random-looking full matrix (e.g. entries `1..16` with `Q` last row not affine) -> no hit.

## Gates

`tools/build-upscale.ps1` compiles with `/W4 /WX` and all unit tests pass (the orchestrator runs it and the in-game
scan). Keep functions short (CRAP < 10). Only `CameraConstants.h/.cpp`, `CameraBufferJitter.cpp` and
`tests/CameraConstantsTests.cpp`. No git commands.
