# Contract: per-kind mask for the constant-buffer jitter (ACUUpscale measurement knob)

## Why

With the constant-buffer jitter on, any non-zero offset (even `cb 0.01 0`, a hundredth of a pixel) changes the FSR
input massively (mean luma 148 vs 129, large bright and black blotches on sunlit walls and roofs), while `cb 0 0`
(patching with a zero offset) matches no jitter. A tiny offset can only do that through a pass-to-pass consistency
test, most likely a depth prepass and a G-buffer pass drawn through different camera buffers (one patched, one not)
with an EQUAL / LESS_EQUAL depth test. To find which patched buffer kind takes part, the jitter needs a switch per
`CameraBufferKind` that can be flipped from `ACUUpscale-jitter.txt` while the game runs.

## What

1. `src/UpscaleMath.h/.cpp`: `uint32_t ExtractKindMask(std::string& text)`.
   - Finds the first token `mask=<hex>` (hex digits, case-insensitive, at most 8, no `0x` prefix) in `text`, erases
     that token from `text`, returns its value.
   - Token absent, or malformed (no digits, non-hex digit, more than 8 digits): returns `0xFFFFFFFF`; a malformed
     token is still erased so `ParseJitterSpec` sees only the two numbers.
2. `src/CameraBufferJitter.h/.cpp`: `void SetKindMask(uint32_t mask)` stores an `std::atomic<uint32_t>` (default
   `0xFFFFFFFF`). In `PatchData`, after the `offset` check, when bit `static_cast<uint32_t>(kind)` of the mask is 0:
   increment a new counter `g_masked`, do not call `ApplyClipJitter`, do not call `TallyPatched`, return.
   `TakeStats` appends ` masked N` right after the `tile5200 J` field (and resets it like the others).
3. `src/CameraJitter.cpp` `ReadSpecFile`: call `ExtractKindMask(text)` before the `mrt`/`cb` handling, pass the result
   to `CameraBufferJitter::SetKindMask`. When the file is missing, call `SetKindMask(0xFFFFFFFF)`. Log
   `jitter kind mask: <hex>` (lowercase, no prefix) only when the mask changes.

Bits follow `CameraBufferKind`: 1 Camera608, 2 Camera608Alt, 3 ViewProjection208, 4 ViewProjection272,
5 InverseViewProjection496, 6 ViewProjection4912, 7 ScreenViewProjection128, 8 TanFrustum112, 9 TileLighting7008,
10 TileLighting5200. Example: `cb 0.25 0.25 mask=7f7` disables only bit 3 (ViewProjection208).

## Tests (`tests/UpscaleMathTests.cpp`, same style as the `ParseJitterSpec` tests)

- `"cb 0.25 0.25 mask=7f7"` -> returns `0x7F7`; `text` no longer contains `mask=`; after also erasing `cb` as
  `ReadSpecFile` does, `ParseJitterSpec` returns `{0.25, 0.25}`.
- `"0 0"` -> `0xFFFFFFFF`, text unchanged.
- `"mask=FFFF 1 2"` -> `0xFFFF` and `ParseJitterSpec` of the rest returns `{1, 2}`.
- `"1 2 mask=xyz"` -> `0xFFFFFFFF`, token erased, rest parses to `{1, 2}`.
- `"1 2 mask=123456789"` (9 digits) -> `0xFFFFFFFF`.

## Gates

`tools/build-upscale.ps1` compiles with `/W4 /WX` and every unit test passes (the orchestrator runs it). Functions
short and flat (CRAP < 10). Only `UpscaleMath.h/.cpp`, `CameraBufferJitter.h/.cpp`, `CameraJitter.cpp` and
`tests/UpscaleMathTests.cpp`. No git commands, no build commands.
