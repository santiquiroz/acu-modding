# Contract: history rejection for the async NR edit (ghosting on moving things)

## Why

The user sees ghosting when the NR filter is on. The network runs asynchronously: the edit applied to frame t
(`netOut - netIn` of slot s) was computed 2 to 4 frames earlier and is moved to frame t with the accumulated motion
(`accumulate.comp`). That motion comes from `UpscalePass::kMotionShader`: camera reprojection of the depth only. ACU
has no per-object motion vectors (`docs/upscale-plan.md`). So for anything that moves by itself (Arno while the camera
follows him, crowds, cloth) the edit lands where the object was 2-4 frames ago: a trailing copy of its edges.
`apply_delta.comp` adds the edit everywhere with no check. FSR has its own history rejection; the NR path has none.

Fix: TAA-style neighbourhood test. The edit is applied only where the colour it was made from (`netIn` at the
reprojected uv) still exists in the current frame's 3x3 neighbourhood. To compare like with like, the current frame is
sampled to the network size exactly like `snapshot.comp` samples `in`.

Do not run the game or git: the orchestrator builds, runs the harness and tests in game. Small functions with names
that say what they do; no doc comments; one-line comments only for a non-obvious why.

## Read first (all under C:\personal\acu-modding)

`plugins/ACUUpscale/nr_bridge/acu_nr_bridge.cpp` (`build_async`, `build_apply_pipeline`, `build_snapshot_pipeline`,
`write_apply_set`, `write_snap_set`, `build_desc_sets`, `record_snapshot`, `record_apply`, the per-frame recording in
`acu_nr_run`, image creation/release of `in`/`out`), `acu_nr_bridge.h`, `apply_delta.comp`, `snapshot.comp`,
`tools/nr/build_nr_bridge.py`, `plugins/ACUUpscale/src/FsrBridge.h/.cpp` (where `AcuNrFrame` is filled),
`plugins/ACUUpscale/src/UpscalePass.cpp` (`Options`, `ReadControlFile` options parsing with `FloatOption`,
`PollControlFile`, `Describe`, `BuildFrame`).

## 1. ABI (`acu_nr_bridge.h`)

Append to `AcuNrFrame`, after `jitterY`:
`float reject; /* history rejection tolerance: 0 off, 1 default, larger keeps more of the edit where content changed */`.
The bridge reads it only when `frame->size >= offsetof(AcuNrFrame, reject) + sizeof(float)`, otherwise uses 1.0;
clamp to [0, 4].

## 2. Shaders (`plugins/ACUUpscale/nr_bridge/`, compiled by `build_nr_bridge.py` like the others)

- New `current.comp`: local_size 8x8; bindings 0 `sampler2D colourSrc` (the imported render colour, linear clamp,
  same descriptor contents as the snapshot set's binding 0), 1 `layout(rgba32f) image2D curImg`. Push:
  `uvec2 netSize; vec2 invNetSize;`. Per net pixel p: `imageStore(curImg, p, texture(colourSrc, (vec2(p) + 0.5) *
  invNetSize))`. build_nr_bridge.py compiles it to `current_spv.h` / `kCurrentSpv`.
- `apply_delta.comp`: add `layout(binding = 4) uniform sampler2D cur;`; rename push field `pad` to `reject` (same
  layout). New function `float historyWeight(vec2 uv, vec3 old)`: `ivec2 size = textureSize(cur, 0); ivec2 q =
  clamp(ivec2(uv * vec2(size)), ivec2(0), size - 1)`; min/max (`lo`, `hi`) of `texelFetch(cur, clamp(q + ivec2(dx, dy),
  ivec2(0), size - 1), 0).rgb` over dx, dy in -1..1; `vec3 outside = max(lo - old, old - hi)`;
  `float m = max(max(outside.r, outside.g), max(outside.b, 0.0))`; return `1.0 - smoothstep(0.02 * pc.reject,
  0.08 * pc.reject, m)`. In `main`: `vec3 old = texture(netIn, luv).rgb; vec3 edit = texture(netOut, luv).rgb - old;
  float w = pc.reject > 0.0 ? historyWeight(uv, old) : 1.0; c.rgb = clamp(c.rgb + pc.strength * w * edit, 0.0, 1.0);`

## 3. Bridge (`acu_nr_bridge.cpp`)

- New net-size image `cur`: `kNetColourFormat`, usage sampled | storage | transfer, layout GENERAL, created and
  released next to `in`/`out`.
- `current` pipeline (set layout: binding 0 combined image sampler, binding 1 storage image; push 16 bytes), built in
  `build_async` like the snapshot pipeline; one descriptor set `currentSet` written once (imported colour view +
  linear sampler, `cur` view). Destroyed with the others.
- Apply set layout gets binding 4 (combined image sampler, `cur` view, linear sampler); `write_apply_set` writes it.
- `build_desc_sets`: storage images 32, combined samplers 48, maxSets 16.
- `record_current(nr, cmd)`: bind, push `{netW, netH, 1/netW, 1/netH}`, dispatch `(netW+7)/8, (netH+7)/8`.
- Per-frame recording: wherever `record_apply` runs today, record `record_current`, then `mem_barrier`, then
  `record_apply`. It must stay after the snapshot (if this frame launches a job) and before apply writes the colour.
- `ApplyPush.pad` becomes `reject`, filled from the frame (section 1).

## 4. ACUUpscale

- `UpscalePass.cpp`: `Options` gets `float neuralReject = 1.0f;`, parsed with
  `FloatOption(words, "nr_rej=", 0.0f, 4.0f, 1.0f)` next to `nr_int=`; added to the `changed` test in
  `PollControlFile`; `Describe` appends `" nr-reject " + std::to_string(options.neuralReject)` when `options.neural`;
  `BuildFrame` sets `frame.neuralReject`.
- `FsrBridge.h` `Frame`: `float neuralReject = 1.0f;`. `FsrBridge.cpp`: `nrFrame.reject = frame.neuralReject;` where the
  other `nrFrame` fields are set (keep `nrFrame.size = sizeof(AcuNrFrame)`).
- Not a menu word: the menu keeps unknown tokens of the control file.

## Verification (delegate)

- `pwsh -NoProfile -File tools/build-upscale.ps1` (no `-Deploy`): /W4 /WX, all suites OK.
- `python -I tools/nr/build_nr_bridge.py --test` (venv python `%LOCALAPPDATA%\acu-modding\venv\Scripts\python.exe`):
  shaders, bridge and harness compile.
- Do not run git add/commit/checkout; leave the changes in the working tree. Do not touch other files.

## Verification (orchestrator)

- Harness on a still image (`nr_bridge_test.exe ... in_1280x720.rgba8 1280 720 out 50 0`): baseline before the change
  run-to-run max 8/255, mean 0.41; edit vs input mean 10.6. After: same edit size, difference to baseline within that
  noise (a still image must keep the whole edit).
- In game: crowd with the camera still, `nr_int=2` with `nr_rej=0` vs default: no trailing edges with the default.
