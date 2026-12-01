# Contract: raw constant-buffer dump during the buffer scan (ACUUpscale)

## Why

Every camera matrix the scans recognise is jittered now (608, 608 alt, 208, 272, 496, 4912, pixel VP 128), yet with
`on jitter` the sunlit near roof still flickers 7x more than plain `on`, and under a constant offset (`cb 32 0`) the
roof shows large flat cream polygons and dark silhouettes that do not move with the geometry. Each new hypothesis
(pixel-to-world inverses `(S * VP)^-1`, pixel-to-ray 3x3 rotations, previous-frame matrices, the second matrix of
the 128-byte buffer, matrices hidden inside buffers we already patch, which the faff and ray scans skip) costs a
build and a game run today. A raw dump of what the game uploads lets us test them all offline in Python.

## What

Only `plugins/ACUUpscale/src/CameraBufferJitter.cpp`.

1. Arming: when `ConsumeScanTrigger()` arms the scan in `Tick()`, also consume (check and delete, same pattern) a
   second trigger file `AbsolutePathInThisDLLDirectory("ACUUpscale-cbdump.txt")`; store the result in
   `std::atomic<bool> g_dumping`. Reset the dump buffer and a frame counter at arm time.
2. Frame index: `std::atomic<int> g_scanFrame`, set to 0 at arm, incremented once per `Tick()` while the window is
   open (where `g_scanWindowLeft` is decremented).
3. Recording, in `ScanUpload`, under the existing `g_scanMutex` lock and after the existing `g_scanning` re-check:
   when `g_dumping` and `g_scanFrame < kDumpFrames` (`constexpr int kDumpFrames = 4`) and the dump buffer is below
   `kDumpMaxBytes` (`32 * 1024 * 1024`), append one record to a `std::vector<uint8_t>`:
   - `uint32_t frame` (g_scanFrame), `uint32_t bytes`, `uint8_t constant` (0/1), `uint8_t kind`
     (`static_cast<uint8_t>(CameraBufferKind)` from the classification `ScanUpload` already computes),
     `uint16_t reserved = 0`, then `bytes` raw bytes of the upload exactly as received (before patching, which is
     what `ScanUpload` sees). Little-endian, packed, no padding (write fields with `memcpy`).
   - `bytes` is the upload size `ScanUpload` receives (`floatCount * 4` when they differ, use `floatCount * 4`).
4. Writing: in `EndScanWindow()`, when `g_dumping`, write the buffer to
   `AbsolutePathInThisDLLDirectory("ACUUpscale-cbdump.bin")` (binary, truncate) with a 4-byte magic `CBD1` first,
   then log one line `cbscan dump: <records> records <bytes> bytes -> ACUUpscale-cbdump.bin`; clear the buffer and
   set `g_dumping` false. A write failure logs `cbscan dump: write failed` and nothing else.
5. No change to patching, classification or the existing scan report. Small named helpers (CRAP < 10): e.g.
   `ConsumeDumpTrigger`, `AppendDumpRecord`, `WriteDump`.

## Gates

`tools/build-upscale.ps1` compiles with `/W4 /WX` and all unit tests pass (the orchestrator runs it and the in-game
dump). Only `CameraBufferJitter.cpp`. No git commands.
