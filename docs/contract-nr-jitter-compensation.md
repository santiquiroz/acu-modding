# Contract: compensate camera jitter when the NR edit is reused (ACUUpscale + acu_nr_bridge)

## Why

Measured in game with a static camera (tools/flicker-metrics.py, mean frame-to-frame change on static pixels):
`on nr` (no jitter) 0.90, `on jitter` 4.56, `on jitter nr` 7.10, `on jitter nr nr_reuse=3` 10.0. The network is fine
without jitter and adds flicker with it.

Cause in the bridge: the network computes its edit on a snapshot of frame s (latency 2 frames even without
`nr_reuse`). `apply_delta.comp` applies it to frame t at `luv = uv + acc`, where `acc` (accumulate.comp) is the sum of
the game motion vectors from t back to s. Those motion vectors are jitter-free (UpscalePass `kMotionShader` unjitters
the pixel before reprojecting), but the scene in frame s was rendered with jitter `j_s` and frame t with `j_t`
(content moved `+x` right, `+y` down, in render pixels; see `PixelToClipOffset`). A world point at pixel `p` in frame t
sits at `p + acc + (j_s - j_t)` in frame s, so the edit lands up to a pixel off, and differently every frame.

## What

1. `plugins/ACUUpscale/nr_bridge/acu_nr_bridge.h`, `AcuNrFrame`: append after `intensity`
   `float jitterX; float jitterY; /* render pixels this frame's scene was jittered by: content moved +x right, +y down */`.
2. `plugins/ACUUpscale/nr_bridge/acu_nr_bridge.cpp`:
   - `struct AcuNr`: `float slotJitterX[2] = {}; float slotJitterY[2] = {};`
   - In `acu_nr_run`, inside the existing `if (launch) { record_snapshot(nr, cmd, p, ...); ... }` block, store
     `nr->slotJitterX[p] = frame->jitterX; nr->slotJitterY[p] = frame->jitterY;`
   - `struct ApplyPush`: after `strength` add `float pad; float jitterDeltaU, jitterDeltaV;` (the shader's `vec2`
     sits at byte offset 24).
   - `record_apply(AcuNr* nr, VkCommandBuffer cmd, const AcuNrFrame* frame)`: fill
     `jitterDeltaU = (nr->slotJitterX[s] - frame->jitterX) / float(nr->width)`,
     `jitterDeltaV = (nr->slotJitterY[s] - frame->jitterY) / float(nr->height)` (s = `nr->applied`), `pad = 0`.
     Update its call site to pass `frame`.
3. `plugins/ACUUpscale/nr_bridge/apply_delta.comp`: push block becomes
   `uvec2 size; vec2 invSize; float strength; float pad; vec2 jitterDelta;` and
   `vec2 luv = uv + texture(acc, uv).rg + pc.jitterDelta;`. Nothing else changes.
4. `plugins/ACUUpscale/src/FsrBridge.h`, `Frame`: add `float nrJitterX = 0.0f; float nrJitterY = 0.0f;  // render
   pixels the scene was jittered by, times the nr_jit knob`. `FsrBridge.cpp` (where `nrFrame` is filled): set
   `nrFrame.jitterX = frame.nrJitterX; nrFrame.jitterY = frame.nrJitterY;`.
5. `plugins/ACUUpscale/src/UpscalePass.cpp`:
   - `Options`: `float neuralJitter = 1.0f;`
   - `NeuralJitterOption(words)`: same shape as `NeuralIntensityOption`, prefix `"nr_jit="`, clamp to `[-2, 2]`,
     default `1.0f`. Set it in `ReadControlFile`.
   - `BuildFrame`: `frame.nrJitterX = jitter.x * options.neuralJitter; frame.nrJitterY = jitter.y * options.neuralJitter;`
     (the rendered jitter, not the `flipjitter` value handed to FSR).
   - `Describe`: append `" nr-jitter " + std::to_string(options.neuralJitter)` when `options.neural`.
   - `PollControlFile`: add `|| options.neuralJitter != g_options.neuralJitter` to `changed`.
   - `nr_jit=` is not a menu word, so `WriteControlFile` keeps it already; do not touch the menu.
6. `README.md` (the ACUUpscale control-file token list, wherever `nr_int=` is documented): document
   `nr_jit=<x>` (default 1: compensate jitter when the network's edit is reused; 0 off, -1 flipped; measurement knob).

## Tests

No unit test: the change is GPU-side and the honest test is the in-game flicker measurement (orchestrator runs
`flicker-job.ps1` with `nr_jit=1`, `0`, `-1`; `on jitter nr` with compensation should fall from 7.10 toward the
`on jitter` value). Gates: `tools/build-upscale.ps1` (builds the plugin with `/W4 /WX` and runs the existing unit tests)
and `py tools/nr/build_nr_bridge.py` compile clean (orchestrator runs both; your sandbox may not be able to). Keep
functions short (CRAP < 10). Only the files listed. No git commands.
