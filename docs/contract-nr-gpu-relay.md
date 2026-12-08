# Contract: run the NR network on a GPU other than the game's (2026-12-08)

Goal: a player with two AMD GPUs runs the game on one and the DLSS-NR network on the other. The bridge keeps
every pass that touches the game's textures (import, snapshot, accumulate, current, apply) on the game's GPU and
moves only the network job to the second GPU, copying its input and result through host memory.

Repo: `C:\personal\acu-modding`. Do not run git add/commit/checkout; leave the files in the working tree.

## Part A — ABI (`plugins/ACUUpscale/nr_bridge/acu_nr_bridge.h`)

Append to `AcuNrConfig`, after `queuePriority`:

```c
    /* The GPU that runs the network, by adapter LUID (DXGI_ADAPTER_DESC1::AdapterLuid, its two fields). Both zero:
       the game's GPU, as before. Another GPU: the bridge copies the network's input and result through host memory
       on every job. Absent (older callers' smaller struct): zero. */
    uint32_t networkLuidLow;
    int32_t networkLuidHigh;
```

In `acu_nr_bridge.cpp`: `config_size_supported` accepts the new `sizeof(AcuNrConfig)` as well as every size it
accepts today. A helper `LUID config_network_luid(const AcuNrConfig*)` returns zero when `size` does not cover both
fields (mirror `config_queue_priority`). `acu_nr_create` stores it in `AcuNr::networkLuid`.

## Part B — relay mode in `acu_nr_bridge.cpp`

`relay` is true when the network LUID is non-zero and differs from the game's adapter LUID (`nr->adapterLuid`), or
when the environment variable `ACU_NR_FORCE_RELAY=1` is set (test hook: relay path with the network on a second
VkDevice of the game's own GPU). Log which. When `relay` is false the bridge must behave exactly as today.

When `relay` is true:

1. `nr->ctx` (game GPU) is created with the new nrvk field `plain = true` (Part D). It keeps every job it has today:
   shared imports, D3D12 fence import, the snapshot/accumulate/current/apply pipelines and all their images.
2. A new `nrvk::Context netCtx` on the network GPU: `want_luid` with the network GPU's Vulkan LUID (resolve the DXGI
   LUID with `pick_vulkan_gpu` + `dxgi_pci_id`, as `choose_vulkan_luid` does for the game's), `timeline_semaphore`,
   the same `queue_priority_request`, no `async_compute`. `nr::Runtime` is built on `netCtx` (HostDevice from
   `netCtx`, `queue = netCtx.queue`). `warm_up` runs on `netCtx` (its private images too). On failure to create it,
   `log_vulkan_devices` and fail with a message that names the GPU asked for.
3. On `netCtx`: images `netColour` (`kNetColourFormat`), `netMotion` (`kMotionFormat`), `netDepth` (`kDepthFormat`),
   `netW` x `netH`, created with the same flags as `out[]`/`snapMotion`/`snapDepth`, layout GENERAL.
4. Four persistently mapped staging buffers:
   - `upA` on ctx, colour+motion+depth bytes, memory HOST_VISIBLE|HOST_CACHED (fallback HOST_VISIBLE|HOST_COHERENT);
   - `upB` on netCtx, same size, HOST_VISIBLE|HOST_COHERENT;
   - `downB` on netCtx, colour bytes, HOST_VISIBLE|HOST_CACHED (fallback coherent);
   - `downA` on ctx, colour bytes, HOST_VISIBLE|HOST_COHERENT.
   Colour at offset 0, motion and depth after it, each offset rounded up to 256. Call
   `vkInvalidateMappedMemoryRanges` before the CPU reads a non-coherent buffer.
5. `acu_nr_run`, on a launch in relay mode: after the snapshot (and its barrier) the q0 command buffer copies
   `out[p]`, `snapMotion`, `snapDepth` into `upA` (`vkCmdCopyImageToBuffer`, GENERAL) followed by a barrier to
   HOST_READ. The network job is not recorded on `ctx.queue2`; instead the render thread hands the relay thread one job
   `{q0Sig, jobSig, slot p, fence index js, reset = needReset || !hasHistory, depthInverted, intensity}` and sets
   `jobTarget/jobInFlight/jobSlot/...` exactly as today. Keep the existing wait on `jobFences[js]` before a launch.
   At most one job is ever in flight, so a single slot (mutex + condition variable) is enough.
6. The relay thread (started at the end of the build in relay mode):
   ```
   wait for a job or stop
   vkWaitSemaphores(ctx.device, q0Timeline >= q0Sig, 2 s)
   memcpy upA -> upB
   record on its own netCtx command pool: barrier; copy upB -> netColour/netMotion/netDepth; barrier;
       runtime->record_engine(cmd, frame built from the net images, controls); barrier; copy netColour -> downB;
       barrier to HOST_READ
   submit on netCtx.queue with its fence; wait for the fence (2 s)
   memcpy downB -> downA
   record on its own ctx command pool (not nr->pool: a pool is externally synchronised): barrier;
       copy downA -> out[slot]; barrier
   submit on ctx.queue2 signalling jobTimeline = jobSig, fence = jobFences[js]
   store runtime->average_gpu_ms() into std::atomic<float>; add the job's wall time to a relay average
   ```
   Build the `nr::EngineFrame` with one helper shared by `record_job_engine` and the relay (no duplicated field list).
   In relay mode every ctx `vkQueueSubmit` (render thread on `ctx.queue`, relay on `ctx.queue2`) takes one mutex,
   because `queue2` may be the same VkQueue as `queue`.
   The render thread never calls into the runtime in relay mode: status text and the 600-frame log line read the
   atomic instead of `average_gpu_ms()`.
7. A relay error stores the message, sets an atomic flag, host-signals `jobTimeline` to `jobSig`
   (`vkSignalSemaphore`) and submits an empty `vkQueueSubmit(ctx.queue2, 0, nullptr, jobFences[js])`, so nothing waits
   forever. The next `acu_nr_run` sees the flag, calls `fail_nr` with the message and returns 0.
8. `release_gpu`: stop and join the relay thread first; then wait idle; destroy the runtime while `netCtx` is alive;
   then the net images, staging buffers, relay pools and fences, then `netCtx`. Must not crash when the build failed
   half way (any member may be null).
9. Log at build: `red en <netCtx.gpu_name> (relé por memoria del host, <MB> MB por trabajo)`. The ready status line
   names the network GPU in relay mode. The 600-frame log line adds the average relay wall time per job.

## Part C — ACU host option (`plugins/ACUUpscale/src`)

New option word `nr_gpu=<value>` (same mechanism as `nr_prio=`), into `Options` / `FsrBridge` frame / bridge key so
a change recreates the bridge. Values: absent or `game` = the game's GPU; `other` = among DXGI adapters
(`IDXGIFactory1::EnumAdapters1`) that are hardware (not `DXGI_ADAPTER_FLAG_SOFTWARE`), vendor 0x1002 and not the
game's adapter, the one with the most `DedicatedVideoMemory`; any other text = the first such adapter whose
description contains it, case-insensitive (`_` in the word stands for a space). Nothing matches: the game's GPU and
one log line. Put the choice in a pure function over a vector of `{name, vendor, dedicated bytes, luid, software}`
plus the game's LUID and the value, and unit-test it if the plugin has a test target; otherwise add an assert-based
self-check runnable from `tools/nr/test_nr_tools.py` or similar. Fill `networkLuidLow/High` from it. Document the word
next to `nr_prio=` wherever options are documented.

## Part D — `nrvk.hpp` `plain` mode (`tools/nr/nrvk-host.patch`)

Add `bool plain = false;` to `nrvk::Context` next to the other host fields. When true, `create()` skips
`require_matrix_config()` and the `required[]` feature checks, enables only `timelineSemaphore` (plus what the
bridge's own four compute shaders need — check them) and requests only `extra_extensions` and what non-network code
needs. Edit `third_party/DLSSNR-RDNA3/linux/src/core/nrvk.hpp` (it already carries the current host patch), then
regenerate `tools/nr/nrvk-host.patch` from `git -C third_party/DLSSNR-RDNA3 diff linux/src/core/nrvk.hpp`. Set
`HOST_PATCH_MARKER` in `tools/nr/build_nr_bridge.py` to a string only the new patch has (e.g. `bool plain`) and make
`has_older_host_patch` detect a tree with the previous patch (it contains `queue_priority_request` but not the new
marker) so `ensure_host_patch` replaces it.

## Part E — build arch flag

`tools/nr/build_nr_bridge.py --arch rdna3|rdna4` (default rdna3) picks the defines from `linux/build/arch/<arch>.sh`
(today hard-coded to rdna3.sh via `check_rdna3_win.rdna3_defines`) and writes `acu_nr_bridge.dll` for rdna3,
`acu_nr_bridge-rdna4.dll` for rdna4. Only the rdna3 build has to be tested; the rdna4 one only has to compile.

## Acceptance

- `py tools/nr/build_nr_bridge.py --test` builds the DLL and the harness; exports check passes.
- Existing tests in `tools/nr/test_nr_tools.py` pass.
- The orchestrator will run the harness with and without `ACU_NR_FORCE_RELAY=1` on a recorded sequence and compare.
- End your reply with a list of every file changed and anything you could not do.

## Result (2026-12-08)

- Implemented by Muse through bipolar (two review rounds: game LUID through `ID3D12Device::GetAdapterLuid`, the
  `nr_gpu=` word wired in `UpscalePass.cpp`, `VK_WHOLE_SIZE` for non-coherent flush/invalidate). Fixed by hand after:
  `config_size_supported` accepts the 80-byte struct of callers built before Part A (it rejected it), the `--arch`
  flag, and `test_nr_tools.py` (string escapes had turned into real newlines).
- Harness, 60-frame chapter sequence at 1760x990, network 960x540, `frame_ms=100`: relay vs direct 49.1 dB median
  PSNR, two direct runs against each other 48.9 dB (the harness's own timing noise), so the relay changes nothing in
  the picture. Latency 1.0 frame in both. Relay copies 19.8 MB per job (RGBA32F colour + motion + depth up, colour
  down).
- `py tools/nr/build_nr_bridge.py --arch rdna4` compiles `acu_nr_bridge-rdna4.dll`; not run (no RDNA 4 GPU yet).
- Not measured: a real second GPU. Pending until the R9700 is installed.

## Follow-up (2026-12-08, live test in Gears)

- `other` on a PC whose only other AMD adapter is the Radeon iGPU (RDNA 2) picked the iGPU. The driver exposes
  `cooperativeMatrix` there, so the network compiled: 210 s in the harness, then the process crashed (exit 139).
  In game, switching back to `game` while that abandoned build ran left the new bridge compiling for 50 s and more,
  on a card that warms up in 1 s.
- Fix: `NrGpu::PickNetworkGpu` (and gow2's `PickNetworkAdapter`) skip integrated adapters for `other` (D3D12
  `D3D12_FEATURE_ARCHITECTURE.UMA`); the bridge refuses an integrated network GPU at once
  (`VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU`): harness exit 3 after 0 s with the error. A name still selects one.
- The harness takes `NR_TEST_NET_ADAPTER=<dxgi index>` to run the network on another adapter.
- Known: `dlssnr-amd/pipeline.cache` is one file per install for every GPU; the driver rejects a blob from another
  device, so alternating the network between two cards recompiles on each switch.
- DXGI lists the game card twice: a second LUID with the same PCI identity but no PCI address (D3DKMT bus
  0xFFFFFFFF). `NrGpu` (and gow2) rule it the same card via the PCI address through D3DKMT, else the PCI
  identity, so `other` never picks it; the bridge logs "sin relé" when the requested LUID resolves to the game's
  own Vulkan device.
