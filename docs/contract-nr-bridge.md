# Contract: acu_nr_bridge.dll (DLSS-NR before FSR)

The DLSS-NR network of the vendored DLSSNR-RDNA3 linux tree (Vulkan, RDNA3) runs on ACUUpscale's D3D12 queue,
on the render-resolution scene colour, before FSR and frame generation. ACUUpscale is MSVC; the network runtime only
builds with MinGW g++, so it lives in a separate DLL behind a C ABI.

Do not run builds and do not commit: the orchestrator compiles (MinGW g++ 16, -std=c++20, UCRT) and tests.

## Read first (all under C:\personal\acu-modding)

- `plugins/ACUUpscale/nr_bridge/acu_nr_bridge.h`: THE ABI. Implement it exactly; do not change it.
- `third_party/DLSSNR-RDNA3/linux/test/run_frame.cpp`: template. How `nrvk::Context`, `nr::HostDevice`,
  `nr::RuntimeConfig`, `nr::TemporalConfig`, `nr::Runtime` and `Runtime::record_engine` are wired (the
  RUN_FRAME_ENGINE path). The DLL is the same kind of translation unit: it includes nrvk.hpp and nr_runtime.hpp and is
  linked with nr_runtime.cpp and nr_native_plan.cpp.
- `third_party/DLSSNR-RDNA3/linux/src/core/nr_runtime.hpp`: Controls, RuntimeConfig, TemporalConfig, ColourFrame,
  EngineFrame, Runtime (`average_gpu_ms()`).
- `third_party/DLSSNR-RDNA3/linux/src/core/nrvk.hpp`: `nrvk::Context` (create(), one_shot, image(), teardown); device
  features and extensions around lines 120-310.
- `third_party/DLSSNR-RDNA3/windows/src/pe/nr_pe_bridge.cpp` (MIT, reference only): `import_image` (~line 415: import
  with VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, memory type choice, dedicated allocation), `initial_layout`
  (~376), `import_fence` (a timeline semaphore from a D3D12 fence, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT),
  acquire / release barriers with VK_QUEUE_FAMILY_EXTERNAL (~823), `run_between` (~1110: Signal(ready) on the D3D12
  queue, the Vulkan submit waits `ready` and signals `done`, queue->Wait(done); when the submit fails the D3D12 queue
  signals `done` itself so its wait is met). Copy those patterns and credit the source in a one-line comment.
- `tools/nr/check_rdna3_win.py`: reuse `prepare_env()` and `rdna3_defines(path)`.

## 1. nrvk.hpp (third_party/DLSSNR-RDNA3/linux/src/core/nrvk.hpp), struct nrvk::Context

Minimal additive change. With the new members untouched, behaviour stays exactly as it is.

- `std::vector<const char*> extra_extensions;`: appended to the device extension list in create(), before
  `di.enabledExtensionCount` is set (so the later int4 / stats copies of the list keep them).
- `bool timeline_semaphore = false;`: sets `f12.timelineSemaphore` in create().
- `bool want_luid = false; uint8_t luid[VK_LUID_SIZE]{};`: in the physical-device loop of create(), when `want_luid`
  and NR_GPU is not set, a device is wanted iff vkGetPhysicalDeviceProperties2 with VkPhysicalDeviceIDProperties
  reports `deviceLUIDValid` and `memcmp(deviceLUID, luid, VK_LUID_SIZE) == 0`; otherwise the existing rule.

## 2. plugins/ACUUpscale/nr_bridge/acu_nr_bridge.cpp

- Top: `#define ACU_NR_BUILD`, the header, windows.h, d3d12.h (if MinGW's d3d12.h lacks something,
  `third_party/DLSSNR-RDNA3/linux/src/pe/mingw_d3d12_compat.h` exists), then nrvk.hpp and nr_runtime.hpp.
  VK_USE_PLATFORM_WIN32_KHR comes from the build flags.
- `struct AcuNr` holds: the copied config (root and logPath as std::wstring); the duplicated NT handles
  (DuplicateHandle in acu_nr_create, each closed after its import); the ID3D12CommandQueue* (AddRef / Release); an
  ID3D12Fence made in acu_nr_create (queue->GetDevice, CreateFence(0, D3D12_FENCE_FLAG_SHARED), CreateSharedHandle;
  that handle closed after the Vulkan import); the fence value; std::thread worker; std::atomic<int> state; an
  `abandoned` flag; the status string under a mutex; nrvk::Context; the three imported VkImage + VkDeviceMemory; the
  timeline VkSemaphore; a command pool with 3 command buffers and 3 VkFences (a ring); a frame counter;
  std::unique_ptr<nr::Runtime>.
- `acu_nr_create`: validate (size fields, non-null handles, width and height > 0), else null. Read the adapter LUID
  with queue->GetDevice(...)->GetAdapterLuid(). Start the worker; return.
- Worker (any exception: state FAILED, status "error: <what>", logged):
  1. `ctx.want_luid` / `ctx.luid`, `ctx.timeline_semaphore = true`, `ctx.extra_extensions =
     {VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME, VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME}`, `ctx.create()`.
  2. vkGetMemoryWin32HandlePropertiesKHR and vkImportSemaphoreWin32HandleKHR through vkGetDeviceProcAddr.
  3. Import the three images: colour VK_FORMAT_R8G8B8A8_UNORM with STORAGE, depth VK_FORMAT_R32_SFLOAT, motion
     VK_FORMAT_R16G16_SFLOAT; usage TRANSFER_SRC | TRANSFER_DST | SAMPLED (+ STORAGE for colour). Transition each
     UNDEFINED -> GENERAL once (ctx.one_shot).
  4. Import the fence as a timeline semaphore (VkSemaphoreTypeCreateInfo TIMELINE, then VkImportSemaphoreWin32HandleInfoKHR
     with handleType D3D12_FENCE_BIT).
  5. `nr::Runtime(host, config, nr::ControlMaskConfig{}, temporal)` with RuntimeConfig{root = UTF-8 of the config
     root, width, height, colour_format = VK_FORMAT_R8G8B8A8_UNORM, motion_point = true, reuse = reuseEvery >= 2} and
     TemporalConfig{enable = true, shaders = root + "/dlssnr-amd/shaders/temporal"}.
  6. Warm-up (compiles every pipeline, about 80 s on a cold driver cache): ctx.one_shot(record_engine) with reset=true
     on PRIVATE images of the same formats and extent made with ctx.image. Never the shared ones: the game writes them
     concurrently.
  7. Command pool, buffers, fences; state READY; status "lista (warm-up N s)".
  8. If `abandoned` is set when the worker finishes, it frees everything itself.
- `acu_nr_state` / `acu_nr_status`: building = "compilando la red (N s)"; ready = "activa, GPU X.X ms" from
  runtime->average_gpu_ms(), plus " (reuso cada N)" when reuseEvery >= 2; failed = the error. Return a pointer into a
  std::string member refreshed on each call.
- `acu_nr_run`: 0 unless READY. Ring slot = frames % 3: wait its VkFence (2 s; on timeout: FAILED, return 0), reset it
  and the command buffer. Record: acquire barriers EXTERNAL -> family (GENERAL -> GENERAL) for the three images;
  EngineFrame{colour, motion, depth as ColourFrame with before = after = GENERAL, their usage flags, width, height;
  motion_scale_x / y from the frame; depth_inverted; reset = frame->reset or the first frame; feature = 1};
  `nr::Controls c; c.intensity = frame->intensity; c.reuse_every = reuseEvery;` `runtime->record_engine(cmd, ef, c)`;
  release barriers family -> EXTERNAL. Submit with VkTimelineSemaphoreSubmitInfo exactly as run_between (D3D12
  Signal(ready); Vulkan waits `ready` at VK_PIPELINE_STAGE_ALL_COMMANDS_BIT and signals `done`; D3D12 Wait(done);
  failure path signals `done` from D3D12). Return 1 once submitted.
- `acu_nr_destroy`: null ignored. Worker still building: set `abandoned`, detach, return. Else join, vkQueueWaitIdle,
  destroy the runtime and the Vulkan objects, release fence and queue, delete.
- Log: append UTF-8 lines with a timestamp to logPath (when given): create, ready, failed, and every 600 runs the
  average GPU ms.
- Style: small functions named for what they do, no deep nesting, no doc comments; a one-line comment only where the
  WHY is not obvious.

## 3. tools/nr/build_nr_bridge.py (stdlib only, the repo's Windows Python)

- `build_nr_bridge.py [--out DIR] [--test]`; DIR defaults to `<repo>/build/x64/Release`.
- Imports check_rdna3_win (same folder) for `prepare_env()` and `rdna3_defines(UPSTREAM / "linux/build/arch/rdna3.sh")`.
- DLL: `g++ -std=c++20 -O2 -w -shared -DVK_USE_PLATFORM_WIN32_KHR <rdna3 defines> -I<U>/linux/src/core
  -I<repo>/plugins/ACUUpscale/nr_bridge <repo>/plugins/ACUUpscale/nr_bridge/acu_nr_bridge.cpp
  <U>/linux/src/core/nr_runtime.cpp <U>/linux/src/core/nr_native_plan.cpp -o DIR/acu_nr_bridge.dll -static
  -static-libgcc -static-libstdc++ -lvulkan -ld3d12 -ldxgi`
- With --test also: `g++ -std=c++20 -O2 -w -I<repo>/plugins/ACUUpscale/nr_bridge <repo>/tools/nr/nr_bridge_test.cpp
  -o DIR/nr_bridge_test.exe -static -static-libgcc -static-libstdc++ -ld3d12 -ldxgi -ldxguid`
  (nr_bridge_test.cpp is written separately).
- Prints each command, exits non-zero on failure, and checks the five acu_nr_* exports exist (objdump -p from the same
  WinLibs bin folder).

## Report

Files changed, anything in this contract you could not satisfy, and any nrvk / nr_runtime API you had to assume
(name the line).
