# Contract: the network runs on an async compute queue, one or more frames behind

## Why (measured in the game, 1280x720 internal, FSR + jitter + framegen + hudless, RX 7800 XT)

- Without NR: 52.9 fps. With NR (network at 960x540, runtime reuse every 2 frames): 37 fps. The network costs 17.5 ms
  of GPU per pass and today the game's D3D12 queue waits for it: frame N cannot finish until the network on frame N is
  done, and every other frame takes ~36 ms (uneven pacing).
- The game's 3D engine is ~72 % busy with and without NR (Windows GPU engine counters): about 5 ms of every frame the
  GPU sits idle on synchronisation. A compute-only Vulkan queue runs on the async compute engines, concurrently with
  the game's graphics work, and can fill that idle time.
- Smaller network sizes do not help: 640x360 takes 13.8 ms (-22 %) and is nondeterministic garbage on this driver,
  like 704x396 and 768x432. 960x540 stays.

So: the network always runs on a compute-only queue, as a job that takes one frame's inputs and finishes some frames
later. Every frame, a cheap pass on a second compute-only queue applies the newest finished edit to the current frame,
moved by the motion accumulated since the frame the network saw. The sync path and the runtime's own reuse go away.

Do not run builds, the game or git: the orchestrator compiles and tests. Small functions with names that say what they
do; no doc comments; one-line comments only for a non-obvious why.

## Read first (all under C:\personal\acu-modding)

- `plugins/ACUUpscale/nr_bridge/acu_nr_bridge.cpp`, `acu_nr_bridge.h`, `apply_delta.comp` (the bridge as it is).
- `third_party/DLSSNR-RDNA3/linux/src/core/nrvk.hpp`: `Context::create` (device/queue family pick ~line 140-240),
  `Context::image`, `one_shot`.
- `third_party/DLSSNR-RDNA3/linux/src/core/nr_runtime.hpp`: `RuntimeConfig`, `EngineFrame`, `Controls`,
  `HostDevice`, `record_engine`.
- `tools/nr/build_nr_bridge.py` (how apply_delta.comp is compiled into `apply_delta_spv.h`).
- `tools/nr/nr_bridge_test.cpp` (the harness).

## 1. nrvk::Context (edit third_party/DLSSNR-RDNA3/linux/src/core/nrvk.hpp; the orchestrator regenerates the patch)

Next to the host fields already there (`extra_extensions`, `timeline_semaphore`, `want_luid`, `luid`) add
`bool async_compute = false;` and `VkQueue queue2{};`. In `create()`, when `async_compute` is set: the queue family is
the first one with `VK_QUEUE_COMPUTE_BIT`, without `VK_QUEUE_GRAPHICS_BIT`, and with `queueCount >= 2` (none: throw
`std::runtime_error("no compute-only queue family with two queues")`); the device gets two queues of that family
(priorities 1.0 and 1.0); `queue` is index 0 and `queue2` index 1. `family` is that family. Without `async_compute`
nothing changes. On this GPU family 1 is COMPUTE|TRANSFER with 8 queues.

## 2. Bridge

### Formats and images

- The network's colour is `VK_FORMAT_R32G32B32A32_SFLOAT` (`kNetColourFormat`): the runtime copies it without
  conversion (`Transfer::Identical`), which is the only colour path that runs on a queue without graphics (RGBA8 needs
  vkCmdBlitImage). `RuntimeConfig.colour_format = kNetColourFormat`; `RuntimeConfig.reuse = false` always.
  `check_net_format` it (storage + sampled, linear filter).
- Net-size images, all kept in `VK_IMAGE_LAYOUT_GENERAL` (transition after `ctx.image(...)`, as build_scaled does):
  - `out[2]`, `in[2]`: kNetColourFormat, sampled + storage + transfer. Slot s holds one edit: `out[s] - in[s]`.
  - `snapDepth` (R32_SFLOAT) and `snapMotion` (R16G16_SFLOAT): sampled + storage + transfer; the job's depth and motion.
  - `acc[2][2]`: `VK_FORMAT_R32G32_SFLOAT`, sampled + storage + transfer: per slot, a ping-pong pair holding the
    accumulated motion of that slot's edit (see accumulate.comp). `pp[2]` says which of the pair is current.
- Delete the sync path: `scaled`, `netColour`, `netRef`, `netDepth`, `netMotion`, `blit_full`, `record_downscale`,
  `record_net_ref_copy`, `record_net_engine`, `record_scaled_frame`, `record_direct_frame`, `build_scaled`. When the
  network size equals the render size the snapshot shader is a 1:1 copy; there is no separate direct path.
- `warm_up` uses a kNetColourFormat private colour image.

### Device and queues

`nr->ctx.async_compute = true` before `ctx.create()`. Q0 = `ctx.queue` (the per-frame pass: snapshot, accumulate,
apply). Q1 = `ctx.queue2` (network jobs). `HostDevice.queue = ctx.queue2`, `queue_family = ctx.family`. One command
pool on `ctx.family` with `RESET_COMMAND_BUFFER_BIT` (all recording happens on the render thread): the existing ring of
3 per-frame command buffers + fences (Q0) and a ring of 2 job command buffers + fences (Q1). Two internal (not shared)
Vulkan timeline semaphores: `q0Timeline` (Q0 signals `++q0Value` every frame) and `jobTimeline` (Q1 signals
`++jobValue` per job). The imported D3D12 fence stays as it is for ready/done. Images are only used by queues of one
family, so no queue-family ownership transfers between Q0 and Q1 (EXCLUSIVE sharing); the external acquire/release of
the three imported images stays, with `ctx.family`.

Barriers: a global `VkMemoryBarrier` (src ALL_COMMANDS / MEMORY_WRITE, dst ALL_COMMANDS / MEMORY_READ | MEMORY_WRITE)
at the start of every command buffer and between dependent steps inside it. Simple and cheap at this size.

### Shaders (compute, local_size 8x8, linear clamp-to-edge sampler unless said; compiled like apply_delta.comp)

- `snapshot.comp`: bindings 0 `sampler2D colourSrc` (render RGBA8, imported), 1 `sampler2D depthSrc` (render R32F,
  imported, read with texelFetch), 2 `sampler2D history` (an `acc` image, RG32F), 3 `image2D out` (rgba32f), 4
  `image2D in` (rgba32f), 5 `image2D snapDepth` (r32f), 6 `image2D snapMotion` (rg16f). Push: `uvec2 netSize; vec2
  invNetSize; uvec2 renderSize; uint hasHistory;`. Per net pixel p: `uv = (p + 0.5) * invNetSize`;
  `c = texture(colourSrc, uv)` stored to out and in; `depth = texelFetch(depthSrc, ivec2(uv * renderSize), 0).r`;
  `motion = hasHistory != 0 ? texture(history, uv).rg : vec2(0)` stored to snapMotion.
- `accumulate.comp`: bindings 0 `sampler2D accPrev` (RG32F), 1 `sampler2D motion` (render RG16F, imported), 2
  `image2D accNext` (rg32f). Push: `uvec2 netSize; vec2 invNetSize; vec2 motionScale;`. Per net pixel:
  `uv = (p + 0.5) * invNetSize; m = texture(motion, uv).rg * motionScale; prev = uv + m;
  store accNext = m + texture(accPrev, prev).rg`. The game's motion points from the current to the previous position
  (prev_uv = uv + motion * motionScale), so `uv + acc(uv)` is where the pixel was in the frame the edit was made from.
- `apply_delta.comp` (change it): bindings 0 `image2D colour` (rgba8, render), 1 `sampler2D netOut`, 2 `sampler2D
  netIn`, 3 `sampler2D acc` (RG32F). Push: `uvec2 size; vec2 invSize; float strength;`. Per render pixel:
  `uv = (p + 0.5) * invSize; luv = uv + texture(acc, uv).rg`; if luv is outside [0,1]^2 leave the pixel as it is;
  else `c.rgb = clamp(c.rgb + strength * (texture(netOut, luv).rgb - texture(netIn, luv).rgb), 0, 1)`.
- `strength = netW < width ? 0.49 + 0.52 * netW / width : 1.0`. Upstream's fit (README-RDNA3.md, "Model
  resolution"): the edit of a network run below the frame's size is stronger than the full-size run's.

Descriptor sets, all preallocated in `build_*` from one pool (no per-frame updates):
`applySet[s][q]` (out[s], in[s], acc[s][q]); `accSet[s][q]` (reads acc[s][q], writes acc[s][1-q]);
`snapSet[p][q]` (writes out[p], in[p]; history = acc[1-p][q]; plus snapDepth, snapMotion, imported colour and depth).

### Per-frame logic (acu_nr_run, render thread)

CPU state: `t` (frames), `applied` (slot index or -1), `appliedJob` (jobTimeline value of the edit in `applied`),
`jobInFlight`, `jobSlot`, `jobTarget` (jobTimeline value it signals), `jobDiscard`, `jobLaunchFrame`, `lastLaunch`,
`needReset` (starts true), latency sum/count.

1. As today: wait the Q0 ring fence of `t % 3`, `wait_slot_copies`, copy-in on the D3D12 queue.
2. Poll: if `jobInFlight` and `vkGetSemaphoreCounterValue(jobTimeline) >= jobTarget`: `jobInFlight = false`; unless
   `jobDiscard`: `applied = jobSlot`, `appliedJob = jobTarget`, add `t - jobLaunchFrame` to the latency stats.
3. `frame->reset`: `applied = -1`; if `jobInFlight`, `jobDiscard = true`; `needReset = true`.
4. Record the Q0 command buffer: acquire the imported images; accumulate every live slot (`applied`, and `jobSlot`
   when `jobInFlight && !jobDiscard`) with `accSet[s][pp[s]]`, then flip `pp[s]`; decide the launch:
   `!jobInFlight && (applied == -1 || needReset || t - lastLaunch >= max(1, reuseEvery))`. On launch:
   `p = applied == -1 ? 0 : 1 - applied`; snapshot with `snapSet[p][pp[1 - p]]`, `hasHistory = applied != -1 &&
   !needReset`; then `vkCmdClearColorImage(acc[p][pp[p]], 0)` (the new edit's motion starts at zero this frame).
   If `applied != -1`: apply with `applySet[applied][pp[applied]]`. Release the imported images.
5. Submit Q0: wait the imported timeline at `ready` and, when `appliedJob > 0`, `jobTimeline >= appliedJob` (already
   reached: it gives Q0 the memory visibility of the job's writes); signal the imported timeline at `done` and
   `q0Timeline` at `++q0Value`. Same fence/ring as today.
6. On launch, record and submit the job on Q1 (job ring slot `jobCount % 2`; wait its fence first, it is done):
   `record_engine` with colour = `out[p]` (kNetColourFormat, usage storage|sampled|transfer), depth = `snapDepth`,
   motion = `snapMotion`, `motion_scale_x = motion_scale_y = 1.0f` (snapMotion is in uv units),
   `depth_inverted` from the frame, `reset = needReset || !hasHistory`, `feature = 1`; `Controls.intensity =
   frame->intensity`, `reuse_every = 0`. Submit waiting `q0Timeline >= q0Value` (this frame's) and signalling
   `jobTimeline = jobTarget = ++jobValue`. Then `jobInFlight = true, jobSlot = p, jobDiscard = false,
   jobLaunchFrame = lastLaunch = t, needReset = false`.
7. As today: D3D12 Wait(done), copy-out, signal, `copyValues`, `++frames`.

A record or submit failure keeps today's failure path (fail_nr, D3D12 queue not left waiting on a value nobody
signals). `release_gpu` and destroy wait for both queues (vkDeviceWaitIdle is fine there) and free everything new.

### Status and log

Status when ready: `activa a WxH (asíncrona), GPU X ms, latencia L cuadros` (L = average frames from launch to apply,
one decimal; "-" before the first). Every 600 frames log `runs=N jobs=M avg GPU X ms latencia L`.

### ABI comment (acu_nr_bridge.h)

`reuseEvery`: "0 or 1: a network job starts as soon as the previous one finishes; N >= 2: at most every Nth frame.
Frames between apply the newest finished edit, moved by motion." No struct change.

## 3. build_nr_bridge.py

Compile `snapshot.comp` and `accumulate.comp` like `apply_delta.comp` (same glslang flags, into the build dir,
variables `kSnapshotSpv`, `kAccumulateSpv`, headers `snapshot_spv.h`, `accumulate_spv.h`), included by the bridge.

## 4. Harness (tools/nr/nr_bridge_test.cpp)

The edit arrives some frames late now. After `RunFrame(1)`, run frames for 1 second of wall time, each one
`UploadTexture(colour, input)` then `RunFrame(0)`; then upload once more, `RunFrame(0)`, read back. The timed loop
stays as it is.

## Report

Files changed; anything you could not satisfy; any Vulkan call whose parameters you guessed (name the line).
