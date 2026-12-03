# Contract: NR harness replays a dumped frame sequence

## Why

The NR filter shows vibration and ghosting in motion. To test causes and fixes offline with the real network, the
harness must replay a gameplay sequence dumped by the plugin (scene colour before NR, camera motion, depth and
jitter per frame) through the bridge exactly as the game feeds it, and save the bridge output of every frame.

## Files

- `tools/nr/nr_bridge_test.cpp` only. No git commands.

## Current behaviour to keep

The existing call `nr_bridge_test <bridge.dll> <root> <in.rgba8> <w> <h> <out.rgba8> [timed] [reuse] [net=WxH]`
must behave exactly as today (same frames, same `AcuNrFrame` values: zero jitter, `reject` 0).

## New mode

```
nr_bridge_test --seq <bridge.dll> <root> <dump_dir> <w> <h> <count> <out_dir> [key=value ...]
```

Optional keys, any order, each at most once; an unknown key or a bad value prints a usage error and returns 1:

| key | type | default | meaning |
|---|---|---|---|
| `reuse` | int >= 0 | 0 | `AcuNrConfig.reuseEvery` |
| `reject` | float 0..4 | 1 | `AcuNrFrame.reject` |
| `jit` | float | 1 | multiplies the dumped jitter before it goes in `AcuNrFrame.jitterX/jitterY` |
| `frame_ms` | int >= 0 | 24 | minimum wall time per frame (sleep the rest), so the async job latency matches the game (~42 fps) |
| `net` | `WxH` | 0x0 | `AcuNrConfig.networkWidth/networkHeight` |
| `network` | 0 or 1 | 0 | `AcuNrConfig.network` (1 = small network) |
| `intensity` | float 0..2 | 1 | `AcuNrFrame.intensity` |

Inputs in `<dump_dir>` (written by the plugin, raw rows with no padding, 4 bytes per pixel, `w*h*4` bytes each):

- `ACUUpscale-frame-in<i>.raw`: RGBA8 scene colour (upload to the colour texture).
- `ACUUpscale-frame-motion<i>.raw`: R16G16_FLOAT motion in render pixels (upload to the motion texture).
- `ACUUpscale-frame-depth<i>.raw`: R32_FLOAT device depth, reversed Z (upload to the depth texture).
- `jitter.txt`: one line per frame, `<i> <jx> <jy>` (render pixels, floats). Every `i` in `[0, count)` must be present;
  a missing line or file prints an error and returns 1.

Per frame `i` in `[0, count)`:

1. Note the start time. Upload colour, motion and depth of frame `i` (reuse `UploadTexture`; read each file with the
   existing `ReadFile`, which already checks the size).
2. `acu_nr_run` with: `motionScaleX = 1/w`, `motionScaleY = 1/h`, `depthInverted = 1`, `reset = (i == 0)`,
   `intensity`, `jitterX = jit * jx[i]`, `jitterY = jit * jy[i]`, `reject`. Then `WaitIdle()` (same as `RunFrame`).
   Generalise `RunFrame` with these parameters rather than duplicating it; the static mode passes its current values.
3. Read back the colour texture and write it to `<out_dir>/out<i>.raw` (`w*h*4` bytes). Create `<out_dir>` if missing.
4. Sleep until `frame_ms` has passed since the start time (no sleep if already past).
5. Print `seq <i> <wall_ms with 1 decimal>`.

After the last frame print `g_status(...)` and release everything as the static mode does.

Keep functions small (one job each); split `main` so each mode is its own function.

## Acceptance

`py tools/nr/build_nr_bridge.py --test` builds the bridge and `nr_bridge_test.exe` without errors.

## Report

Files changed and anything you could not satisfy.
