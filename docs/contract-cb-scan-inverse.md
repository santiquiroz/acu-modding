# Contract: find inverse camera matrices in the one-shot buffer scan (ACUUpscale)

## Why

With a constant camera-buffer offset (`ACUUpscale-jitter.txt` = `cb 32 0`) geometry, Arno and shadows move 32 px, but
the sunlit near roof turns into blown-out white with broken dark shapes (dumps in
`%LOCALAPPDATA%\acu-modding\cb32-dumps\20261130-203140`). Some pass still reconstructs positions from depth with an
unjittered camera. Under the small Halton jitter the same mismatch moves per frame, which is the texture flicker on
near surfaces with `on jitter`. The existing scan (`ACUUpscale-cbscan.txt`) only finds forward camera-like matrices;
an inverse view-projection (or inverse projection) in another buffer is invisible to it. The 608-byte buffer already
holds inverses at floats 92 (inverse P) and 108 (inverse VP) that we patch, so they must show up as hits with
`patched=1`: that validates the detector.

## What

1. `CameraConstants.h/.cpp` (pure, no D3D):
   - `struct InverseScanHit { size_t offset; bool transposed; size_t reference; float scale; };`
   - `std::vector<InverseScanHit> ScanInverseOf(std::span<const float> data, std::span<const std::array<float, 16>> references);`
     For `offset = 0, 4, 8, ...` while `offset + 16 <= data.size()`: skip windows with any non-finite value. For the
     window `W` as stored (row-major 4x4) and for its transpose, and for each reference `R` (row-major 4x4, index `k`):
     `Q = W * R`, `s = trace(Q) / 4`; a hit when `|s| > 1e-6` and every `|Q[i][j] - s * (i == j)| <= 1e-2 * |s|`.
     Report `{offset, transposed, k, s}`; at most one hit per (offset, orientation, reference). Keep it split into
     small helpers (window read, transpose, multiply, near-scaled-identity test) so each stays under CRAP 10.
2. `CameraBufferJitter.cpp`:
   - Scan state gets the latest reference matrices, captured while scanning (before any patch, so unjittered) from
     uploads that `ClassifyCameraBuffer` recognises: `vp` = 208-byte floats 0..15; `p` = 608-byte floats 40..55;
     `rel` = 608-byte floats 72..87; `vp272` = 272-byte floats 4..19. Fixed order `vp, p, rel, vp272`; a reference
     not seen yet is skipped (keep a `seen` flag per slot). Guard with `g_scanMutex` like the tallies.
   - While scanning, scan every D3D11 buffer up to 1 MiB that is not a vertex or index buffer (bind flags without
     `D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER`), not only constant buffers; keep the size summary, and add
     `cb=1|0` to the hit keys and lines so constant buffers and other buffers are told apart. Patching stays
     constant-buffer only (unchanged `ConstantBufferBytes`).
   - For each scanned upload run `ScanInverseOf` with the references seen so far and tally hits by
     `(bytes, cb, offset, transposed, reference, patched)` with a count and the last `s`. `patched` means
     `ClassifyCameraBuffer` recognises that upload (as today for forward hits).
   - `UpdateSubresource` with a box on a scanned buffer: count it per buffer size (no scan of its data).
   - The report adds, after the forward hits (top 32 by count):
     `cbscan inv bytes=N cb=C off=O T=t ref=vp|p|rel|vp272 patched=P count=K s=S m=<16 floats of the window as stored>`
     and one line `cbscan boxed: <bytes>x<count> ...` (top 12 sizes; omit the line when none).
3. Leave the patching path, `ClassifyCameraBuffer` and `ApplyClipJitter` unchanged.

## Tests (`tests/CameraConstantsTests.cpp`)

Build `VP` from the file's `TestProjection()` / `TestView()` like the existing tests and compute its inverse in the
test (a small Gauss-Jordan or adjugate helper in the test file):

- A 64-float buffer with `inverse(VP)` at float 20 and `VP` as the only reference -> exactly one hit
  `{20, false, 0, ~1}`; the same buffer with the inverse stored transposed -> `{20, true, 0, ~1}`.
- `2 * inverse(VP)` -> hit with `s ~ 2`.
- `VP` itself in the buffer -> no hit (VP * VP is not a scaled identity).
- With references `{P, VP}` and `inverse(P)` at float 0 -> one hit with `reference == 0`.
- A NaN inside the window -> no hit for that offset.
- An empty reference list -> no hits.

## Gates

`tools/build-upscale.ps1` compiles with `/W4 /WX` and all unit tests pass (the orchestrator runs it). Keep functions
short (CRAP < 10). Only `CameraConstants.h/.cpp`, `CameraBufferJitter.cpp` and `tests/CameraConstantsTests.cpp`.
No git commands.
