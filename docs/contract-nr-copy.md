# Contract: the NR bridge owns its D3D12 textures and copies in and out

## Why

In the game, D3D11 cannot open D3D12-created textures: `OpenSharedResource1` fails (E_INVALIDARG) even with the flags
that work in a bare probe (ReShade wraps the game's D3D11 and D3D12 devices). The flags that let D3D11 open them
(ALLOW_RENDER_TARGET) also let the driver compress the texture, and Vulkan then reads garbage blocks. So:

- ACUUpscale goes back to the textures it always had: created by D3D11 (`CreateSharedTexture`, SHARED_NTHANDLE) and
  opened on its D3D12 device. That path works in the game today for FSR.
- The bridge receives those textures as `ID3D12Resource*`, creates its OWN three D3D12 committed shared resources with
  the flags the harness verified with Vulkan (colour ALLOW_UNORDERED_ACCESS only, depth and motion NONE), and around
  the network records copies on the caller's queue: game textures -> bridge textures, network, bridge colour -> game
  colour. Three small copies (~0.1 ms at 720p).

This builds on docs/contract-nr-netsize.md (already implemented in acu_nr_bridge.cpp: network size, scaled path).
Do not run builds, the game or git commit: the orchestrator compiles and tests.

## Read first (all under C:\personal\acu-modding)

- `plugins/ACUUpscale/nr_bridge/acu_nr_bridge.h` and `acu_nr_bridge.cpp` (the bridge as it is now).
- `plugins/ACUUpscale/src/FsrBridge.cpp`: `CreateSharedTexture` (~275, D3D11-created, opened on g.device12),
  `CreateSharedTexture12` (~305, to delete), `EnsureTextures` (~346), `EnsureNeural` (~400), `RunOnGpu` (where
  `g.nrRun` is called after `g.queue->Wait(fence12)`).
- `tools/nr/nr_bridge_test.cpp`: the harness.

## 1. ABI (acu_nr_bridge.h)

`AcuNrConfig.colour/depth/motion` become `struct ID3D12Resource*` (forward-declare it like ID3D12CommandQueue): the
caller's render-size textures, R8G8B8A8_UNORM / R32_FLOAT / R16G16_FLOAT, any resource flags, in state COMMON between
uses on the queue, alive until acu_nr_destroy. The bridge AddRefs them and Releases them in destroy. Update the
comments: no NT handles cross the ABI any more; acu_nr_run's "work before this call is what the network reads; work
after sees the result in the colour texture" stays true.

## 2. Bridge (acu_nr_bridge.cpp)

In acu_nr_create (render thread, before the worker starts): with `queue->GetDevice`, create the bridge's three
committed resources (HEAP_TYPE_DEFAULT, HEAP_FLAG_SHARED, initial COMMON, colour flags ALLOW_UNORDERED_ACCESS, depth
and motion NONE, same formats and size as the caller's), `CreateSharedHandle(GENERIC_ALL)` each, and keep the handles
where the duplicated ones were (the worker imports and closes them exactly as now). Also create 3 command allocators
(DIRECT) and 2 command lists (closed after creation): one for copy-in, one for copy-out, plus per-slot allocator use
matching the existing Vulkan ring slot (`frames % 3`; the slot's Vulkan fence wait already proves the previous use of
that slot finished on the GPU because the D3D12 queue waits `done`... it does not prove the copy-out list finished:
add a D3D12 fence value per slot — reuse the bridge fence: record the value signalled after copy-out in the slot and
`fence->GetCompletedValue() >= value` before resetting that slot's allocator; if not, wait on an event up to 2 s, else
FAILED).

acu_nr_run, when READY:
1. Copy-in list on the slot's allocator: barriers caller colour/depth/motion COMMON -> COPY_SOURCE and bridge
   resources COMMON -> COPY_DEST; three `CopyResource(bridge, caller)`; barriers back to COMMON. Close, Execute.
2. Exactly today's Signal(ready) / Vulkan submit / Wait(done).
3. Copy-out list: caller colour COMMON -> COPY_DEST, bridge colour COMMON -> COPY_SOURCE, `CopyResource(caller
   colour, bridge colour)`, back to COMMON. Close, Execute, then `queue->Signal(fence, ++value)` and store it in the slot.
On a Vulkan submit failure keep today's failure path and do not execute the copy-out list.
Release everything new in `release_gpu` / destroy (lists, allocators, the three bridge resources, the caller AddRefs).
Small functions: `create_bridge_textures`, `record_copy_in`, `record_copy_out`, `wait_slot_copies`.

## 3. ACUUpscale (FsrBridge.cpp)

- `EnsureTextures`: colour, depth and motion back to `CreateSharedTexture(...)` (colour with `unordered` as it was
  before the NR work: look at `git show HEAD:plugins/ACUUpscale/src/FsrBridge.cpp` for the original calls).
- Delete `CreateSharedTexture12`, the `shared` member of SharedTexture if nothing else uses it, and ReleaseSharedTexture
  if it becomes `texture = {}` only (then use that directly).
- `EnsureNeural`: `config.colour = g.color.d3d12.Get()` (depth, motion likewise).

## 4. Harness (tools/nr/nr_bridge_test.cpp)

Create the three textures with no special flags (colour ALLOW_UNORDERED_ACCESS only, as the game side would have via
D3D11) and pass the `ID3D12Resource*` instead of shared handles; delete `ShareTexture` if unused.

## Report

Files changed; anything you could not satisfy; any D3D12 call whose parameters you guessed (name the line).
