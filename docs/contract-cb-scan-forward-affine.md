# Contract: find screen-scaled camera projections (S * VP) and unhooked uploads in the buffer scan (ACUUpscale)

## Why

With `on jitter` the top of the sunlit parapet next to Arno flips every frame between blown-out white and dark blobs
(captures in `%LOCALAPPDATA%\acu-modding\flicker\20261130-221715`, frame-diff 25 vs 1 with plain `on`); the same
happens on the wall seen at a grazing angle at the left edge. Grazing surfaces have a large depth change per pixel,
so a pass that compares the jittered depth buffer with an unjittered projection flips there first. Brighter than lit
plus holes looks like screen-space reflections, which project reflected rays to screen UV (or pixels) with a matrix
`U = S * VP` or `U = S * P`, where `S` is an affine clip-to-UV scale/bias such as
`[[0.5,0,0,0.5],[0,-0.5,0,0.5],[0,0,1,0],[0,0,0,1]]` (or the same times the render size). No scan detects that:
the forward scan needs row ratios equal to p00/p11 (the bias term breaks it), the inverse and affine scans look for
`W * R` being a scaled identity or affine, which covers `A * R^-1`, not `S * R`. `U * R^-1 = S` is affine.

Also invisible today: constant buffers uploaded with `ID3D11DeviceContext1::UpdateSubresource1` (not hooked) and
constant buffers larger than 64 KiB (skipped by the scan cap; engines use them as ring buffers bound with
`*SetConstantBuffers1`). Count them so we know whether the camera can hide there.

## What

1. `CameraConstants.h/.cpp` (pure):
   - `std::vector<AffineScanHit> ScanForwardAffine(std::span<const float> data, std::span<const std::array<float, 16>> references);`
     Invert each reference once (`InvertWindow`; skip references that do not invert). Same walk as
     `ScanScreenToAffine` (offsets step 4, skip non-finite windows, window as stored and transposed). `Q = W * Rinv`
     (double accumulation). A hit when `Q` passes exactly the same affine test as `ScanScreenToAffine`
     (`IsAffineShape`-style: finite, `big > 1e-6`, `lin >= 1e-6 * big`, `|det(A)| >= 1e-4 * lin^3`,
     `|Q[3][0..2]| <= 1e-3 * lin`, `|Q[3][3]| >= 1e-6 * big`), `Q` is NOT a scaled identity (`IsScaledIdentity`: those
     are exact copies, already covered by the forward scan), and the window has at least as many entries with
     `|x| > 1e-6` as the reference (rejects permutation and padding windows against dense references while still
     allowing `S * P` against the sparse `P`). Reuse the existing helpers; new helpers small (CRAP < 10).
2. `CameraBufferJitter.cpp`:
   - Run `ScanForwardAffine` on unpatched scanned uploads only, with the same references as the affine scan; tally by
     `(bytes, cb, offset, transposed, reference)` with a count, the window (16 floats as stored) and `Q` of the first
     sighting. Report after the corner-ray lines, top 32 by count:
     `cbscan faff bytes=N cb=C off=O T=t ref=vp|p|rel|vp272 count=K m=<16 floats> q=<16 floats>`.
   - Hook `ID3D11DeviceContext1::UpdateSubresource1` (vtable slot from `offsetof(ID3D11DeviceContext1Vtbl,
     UpdateSubresource1) / sizeof(void*)`, add it to `D3D11VtableIndices` next to the others, using `<d3d11_1.h>`;
     install it only when the context answers `QueryInterface(__uuidof(ID3D11DeviceContext1))`). Behaviour: while
     scanning, feed it to the scan exactly like `UpdateSubresource` (boxed -> boxed tally, unboxed -> `ScanUpload`);
     always count calls on constant buffers in a new stat; forward to the original. Do NOT patch through it yet.
   - While scanning, in `RememberMapped`: a mapped buffer with the constant-buffer bind flag and
     `ByteWidth > kScanMaxBytes` is not read; tally its size only. Report one line
     `cbscan big: <bytes>x<count> ...` (sizes sorted by count) after the summary line, and one line
     `cbscan update1: cb <count> other <count>` with the `UpdateSubresource1` calls seen during the window.
   Same `g_scanMutex` discipline and reset-on-arm as the other tallies.
3. No change to patching or `ClassifyCameraBuffer`.

## Tests (`tests/CameraConstantsTests.cpp`)

With the file's `TestProjection()` / `TestView()` (VP = P * V) and `S = [[0.5,0,0,0.5],[0,-0.5,0,0.5],[0,0,1,0],[0,0,0,1]]`:

- 64-float buffer with `S * VP` at float 20, references `{VP}` -> exactly one hit `{20, false, 0}`; stored
  transposed -> `{20, true, 0}`.
- `S * P` at float 20 with references `{P}` -> one hit; `diag(880, 495, 1, 1) * S * VP` with `{VP}` -> one hit.
- `VP` itself -> no hit (scaled identity); a permutation matrix (e.g. rows `e0, e2, e1, e3`) with `{VP}` -> no hit;
  an all-zero window and a NaN window -> no hit; `inverse(VP)` with `{VP}` -> no hit.
- A reference that does not invert (all zeros) is skipped without crashing and gives no hits.

## Gates

`tools/build-upscale.ps1` compiles with `/W4 /WX` and all unit tests pass (the orchestrator runs it and the in-game
scan). Keep functions short (CRAP < 10). Only `CameraConstants.h/.cpp`, `CameraBufferJitter.cpp`,
`D3D11VtableIndices.h/.cpp` and `tests/CameraConstantsTests.cpp`. No git commands.
