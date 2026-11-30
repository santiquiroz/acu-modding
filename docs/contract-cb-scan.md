# Contract: one-shot scan of every constant buffer upload for camera matrices (ACUUpscale diagnostic)

## Why

With FSR `on jitter`, textures flicker in game. FSR input dumps (two consecutive frames, static camera) show that far
buildings move by exactly the jitter difference, but the roof under the player, a chimney and part of the near
cathedral facade do not move at all (per-tile shift / jitter ratio about 0). That geometry is drawn without jitter, so
FSR cannot accumulate it and it flickers.

The jitter is applied only to constant buffers of 208 or 608 bytes recognised by `ClassifyCameraBuffer`
(`CameraConstants.cpp`). The log shows, per 30 frames, about 9200 patched `vp208`, 450 `camera608`, and 5600 208-byte
plus 180 608-byte uploads that do not match. The unjittered geometry probably reads its camera from another constant
buffer (other size, other offset, transposed, or a projection with a different depth row). We need to see every
constant buffer upload that holds a camera-like matrix, once, without changing what is drawn.

## What

### 1. Pure scan (`CameraConstants.h/.cpp`)

```cpp
struct CameraScanHit
{
    size_t offset;      // float index of the 16-float window
    bool transposed;    // matched on columns instead of rows
    bool strict;        // the existing IsCameraProjection test passes on this window (rows only)
    float zRowRatio;    // |row2.xyz| / |row3.xyz| (rows of the matched orientation)
    float row2w;        // row2.w (element [11] of the matched orientation)
};

std::vector<CameraScanHit> ScanCameraLike(std::span<const float> data, float p00, float p11);
```

- Windows start at every multiple of 4 floats with `offset + 16 <= data.size()`.
- Loose match on the 16 floats `m` (row-major: row i = `m[4i..4i+3]`): `r3 = |row3.xyz| > 1e-3`, and
  `|row0.xyz| / r3` within 2 % of `p00`, and `|row1.xyz| / r3` within 2 % of `p11`. No other condition.
- Transposed: build `t[4i + j] = m[4j + i]` and run the same loose test on `t`; report it with `transposed = true`.
  A window can produce two hits (rows and columns).
- `strict` = the existing anonymous `IsCameraProjection(data, offset, p00, p11)` for a non-transposed hit, `false` for
  a transposed one.
- Any non-finite value in the window: no hit for that window.

### 2. Scan window (`CameraBufferJitter.h/.cpp`)

- `void CameraBufferJitter::Tick();` called once per frame from `CameraJitter::Tick()` right after the existing
  `SetProjectionScale` block.
- Trigger: every 30 Ticks, if `AbsolutePathInThisDLLDirectory("ACUUpscale-cbscan.txt")` exists, delete it and start a
  window of 60 Ticks (ignore the trigger while a window runs). Log `cbscan: armed`.
- While the window runs (an `std::atomic<bool>`), the hooks also look at every constant buffer upload, not only 208/608:
  - `HookMap`: accept any `D3D11_BIND_CONSTANT_BUFFER` buffer with `ByteWidth <= 65536` for the scan (keep the existing
    208/608 path exactly as it is; a buffer of another size is remembered only for scanning).
  - `HookUnmap`: scan the mapped bytes **before** `PatchData` runs (so the scan sees the game's values), then the
    existing patch for 208/608. Other sizes: scan only, never modify.
  - `HookUpdateSubresource` (`box == nullptr`, `data != nullptr`, constant buffer `<= 65536` bytes): scan the source
    data; 208/608 keep the existing copy-and-patch path; other sizes call the original untouched.
- Tally under a `std::mutex` (uploads come from several threads; the mutex is only taken while a window runs):
  - Per upload: `uploads[bytes]++` (histogram of constant buffer sizes).
  - Per hit: key `(bytes, offset, transposed, strict, patched)`, where `patched` = `ClassifyCameraBuffer` on the whole
    buffer is not `None` (only meaningful for 208/608; false otherwise). Store `count`, and the 16 floats, `zRowRatio`
    and `row2w` of the first hit seen for that key.
  - For 208-byte uploads whose `ClassifyCameraBuffer` is `None`: keep up to 4 samples of the first 52 floats, a new
    sample only when its first 16 floats differ from every kept sample by more than 1e-3 (relative) in some element.
- When the window ends, write to the log (one `Log` call per line):
  - `cbscan: <n> uploads in 60 frames; sizes: <bytes>x<count> ...` (top 12 sizes by count).
  - `cbscan hit bytes=<b> off=<o> T=<0|1> strict=<0|1> patched=<0|1> count=<c> zrow=<z> w=<w> m=<16 floats>` for the
    top 32 keys by count.
  - `cbscan unmatched208 #<k>: <52 floats>` for each kept sample.
  - Then clear all tallies.
- Cost only matters inside the window; outside it the hooks behave exactly as today (no extra `GetDesc`, no mutex).

## Tests (`tests/CameraConstantsTests.cpp`, CPU, run by `tools/build-upscale.ps1`)

Use the file's `TestProjection()` / `TestView()` helpers (VP = P x V, row-major, as the existing tests build it):

- A 52-float buffer with VP at float 0: one hit at offset 0, `transposed == false`, `strict == true`, `zRowRatio` below
  1e-3.
- The same VP stored transposed at float 20 of a 64-float buffer (zeros elsewhere): a hit at offset 20 with
  `transposed == true`, `strict == false`, and no non-transposed hit at 20.
- VP whose row 2 is replaced by `(0.3, 0.1, 0.2, 0.1)` (depth row with a real xyz part) at float 0: hit at 0 with
  `strict == false` and `zRowRatio > 0.1`.
- A buffer of zeros, and one with an identity matrix: no hits.
- A window containing a NaN: no hit for it.

## Gates

`tools/build-upscale.ps1` compiles with `/W4 /WX` and all unit tests pass (the orchestrator runs it). Keep functions
short (CRAP < 10): split the hook additions into small helpers. Only `CameraConstants.h/.cpp`,
`CameraBufferJitter.h/.cpp`, `CameraJitter.cpp` (the one `Tick` call) and `tests/CameraConstantsTests.cpp`. No git
commands.
