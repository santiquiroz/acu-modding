# Contract: frame dump of N consecutive frames

## Why

To find where the NR filter's vibration and ghosting come from, we replay a real gameplay sequence through the NR
bridge offline. The plugin already dumps 2 frames (scene colour before NR and FSR, motion, depth, jitter) when
`ACUUpscale-dumpframe.txt` appears next to the DLL. We need it to dump N consecutive frames.

## Files

- `plugins/ACUUpscale/src/UpscaleMath.h` / `UpscaleMath.cpp`: new pure function.
- `plugins/ACUUpscale/src/UpscalePass.cpp`: `PollFrameDumpTrigger` only.
- `plugins/ACUUpscale/tests/UpscaleMathTests.cpp`: new test, added to `main`.

Touch nothing else. No git commands.

## 1. `int ParseFrameDumpCount(const std::string& text)` (UpscaleMath)

Returns the frame count the trigger file asks for, or 0 when it asks for none:

- Strip leading and trailing whitespace (space, tab, `\r`, `\n`).
- The rest must be only decimal digits (no sign, no other characters), at most 3 digits.
- Value in `[1, 240]` → that value. Anything else (empty, `0`, `241`, `-5`, `abc`, `12x`, `1 2`) → 0.

## 2. `PollFrameDumpTrigger` (UpscalePass)

Before removing the trigger file, read its whole content (`std::ifstream`, binary, into a string; a read failure
means empty content). Then remove it as today. If the remove succeeded:

```cpp
const int asked = ParseFrameDumpCount(content);
g_pass.frameDumpsLeft = asked > 0 ? asked : kFrameDumpFrames;
g_pass.frameDumpIndex = 0;
Log("upscale: dumping the next " + std::to_string(g_pass.frameDumpsLeft) + " frames");
```

An empty trigger file keeps today's behaviour (2 frames).

## 3. Test `TestFrameDumpCount` (UpscaleMathTests.cpp)

Same style as the other tests (`return Fail("...")` on mismatch, 0 on success). Cases:
`""`→0, `"   "`→0, `"60"`→60, `" 60\r\n"`→60, `"\t7\n"`→7, `"0"`→0, `"240"`→240, `"241"`→0, `"1000"`→0,
`"-5"`→0, `"abc"`→0, `"12x"`→0, `"1 2"`→0. Add `|| TestFrameDumpCount()` to the condition in `main`.

## Acceptance

`pwsh -NoProfile -File tools/build-upscale.ps1` builds with /W4 /WX and every suite passes.

## Report

Files changed and anything you could not satisfy.
