# Contract: the DLSS-NR bridge runs the network at its own size

## Why

The vendored runtime gives random garbage blocks at some sizes on this driver: two runs of `run_frame` on the same
picture differ by 12-28 dB PSNR at 1280x720 (working extent 1344x768) and 1144x644 (1152x704), with visible blotches.
At 960x540 two runs are byte-identical; 880x495, 1760x990 and 1920x1080 differ by ~55 dB (harmless). 960x540 is also
the cheapest useful size (~19.5 ms a network pass vs 27.7 at 720p). So the bridge runs the network at a network size
(960x540 for a 16:9 render larger than that) and carries the network's edit back to the render size:

    colour_render += upsample(network_out - network_in)

The game keeps whatever render size suits FSR. When render size == network size nothing changes (today's path).

Do not run builds, the game or git commit: the orchestrator compiles (`python -I tools/nr/build_nr_bridge.py --test`)
and tests on the GPU.

## Read first (all under C:\personal\acu-modding)

- `plugins/ACUUpscale/nr_bridge/acu_nr_bridge.h` and `acu_nr_bridge.cpp`: the bridge today. `acu_nr_run` (~line 538)
  records acquire -> `record_engine` on the three imported images -> release; `warm_up` (~252) uses private images;
  `worker_main` (~376) builds the runtime with `config.width/height = nr->width/height`; `release_gpu` (~318).
- `third_party/DLSSNR-RDNA3/linux/src/core/nrvk.hpp`: `Context::image(w, h, format, sampled, settle, storage)`
  (~662, returns `Image{handle, layout, ...}`, settled to GENERAL), `Context::destroy(Image&)`, `one_shot`.
- `tools/nr/build_nr_bridge.py`: the build. glslang is at `<UPSTREAM>/toolchain/glslang/bin/glslang.exe`.

## 1. ABI (acu_nr_bridge.h)

Append to `AcuNrConfig`, after `reuseEvery`:

    uint32_t networkWidth, networkHeight; /* 0, 0: the bridge picks (see pick_network_size) */

FsrBridge already zero-initialises the struct (`AcuNrConfig config{}`), so it needs no change.

## 2. Network size (acu_nr_bridge.cpp)

Pure function `NetSize pick_network_size(uint32_t w, uint32_t h, uint32_t askW, uint32_t askH)`:
- askW and askH both non-zero: (askW, askH), each clamped to at most (w, h).
- w <= 960: (w, h).
- otherwise: (960, h * 960 / w rounded to the nearest even number).
  Examples: 1280x720 -> 960x540; 1760x990 -> 960x540; 2560x1440 -> 960x540; 880x495 -> 880x495; 1920x1200 -> 960x600.
  Add a `// ponytail:` comment: only 960x540 is verified byte-stable; other picks are unverified.

`AcuNr` gets `netW, netH` (set in acu_nr_create) and `bool scaled = netW != width || netH != height`.
The runtime is built with `config.width/height = netW/netH`; `warm_up` uses netW/netH for its private images.

## 3. Scaled path, only when `scaled`

Images made in the worker after the runtime (all `ctx.image(netW, netH, ...)`, GENERAL, kept until `release_gpu`):
- `netColour` RGBA8, sampled + storage (the network rewrites it in place; also a blit destination and copy source).
- `netRef` RGBA8, sampled, no storage (a copy of netColour before the network).
- `netDepth` R32_SFLOAT and `netMotion` R16G16_SFLOAT, sampled + storage (same as warm_up's private ones).
Check with vkGetPhysicalDeviceFormatProperties that RGBA8 and RG16F have SAMPLED_IMAGE_FILTER_LINEAR and all four
formats BLIT_SRC/BLIT_DST (optimal tiling); if not, throw a clear error (state FAILED, message names the format).

The apply pass: `plugins/ACUUpscale/nr_bridge/apply_delta.comp` (GLSL 450, local_size 8x8):
- binding 0: `layout(rgba8) uniform image2D colour` (the imported render-size colour, read and written);
- binding 1: `sampler2D netOut`, binding 2: `sampler2D netIn` (linear filter, clamp to edge, unnormalized off);
- push constants: `uvec2 size; vec2 invSize;`
- per pixel inside `size`: `uv = (vec2(p) + 0.5) * invSize; c = imageLoad(colour, p); c.rgb = clamp(c.rgb +
  texture(netOut, uv).rgb - texture(netIn, uv).rgb, 0.0, 1.0); imageStore(colour, p, c);` (alpha kept).
build_nr_bridge.py compiles it before the DLL: `glslang -V --target-env vulkan1.2 --vn kApplyDeltaSpv -o
<DIR>/apply_delta_spv.h apply_delta.comp`, and adds `-I<DIR>` so the .cpp `#include "apply_delta_spv.h"`.
The bridge creates: one VkSampler, a descriptor set layout (storage image + 2 combined image samplers), a pipeline
layout with the push range, the compute pipeline, a descriptor pool and ONE descriptor set written once (the images
never change for the bridge's life). Image views: one per image used (colour import, netColour, netRef).

Per frame in `acu_nr_run`, between acquire and release, instead of record_engine on the imported images:
1. Barrier: net images, previous frame's compute reads/writes -> transfer write (COMPUTE -> TRANSFER), GENERAL.
2. `vkCmdBlitImage` imported colour -> netColour (LINEAR), depth -> netDepth (NEAREST), motion -> netMotion (LINEAR).
   Motion values stay in render pixels: `motion_scale` from the frame (1/render size) is still right.
3. Barrier TRANSFER -> TRANSFER on netColour; `vkCmdCopyImage` netColour -> netRef.
4. Barrier TRANSFER -> COMPUTE (read/write) on the four net images.
5. `record_engine` with the EngineFrame on netColour / netMotion / netDepth at netW x netH (same controls as today).
6. Barrier COMPUTE -> COMPUTE on netColour (write -> sampled read) and the imported colour (transfer read -> storage
   read/write).
7. Dispatch apply_delta over the render size: ceil(w/8) x ceil(h/8).
8. Barrier COMPUTE -> the existing release (keep `ownership(..., false)` as is).
Not scaled: exactly today's code. Keep each step in its own small function (`record_scaled_frame`,
`record_downscale`, `record_apply_delta`, ...); `acu_nr_run` only chooses the path.

## 4. Status and log

`acu_nr_status` ready text gains the network size: "activa a 960x540, GPU X.X ms (reuso cada N)". The create log line
says `create 1280x720 red 960x540 reuse=N`.

## 5. Harness (tools/nr/nr_bridge_test.cpp)

Optional 9th argument `net=WxH` passed as networkWidth/networkHeight (absent: 0,0). Nothing else changes.

## Report

Files changed; anything you could not satisfy; any Vulkan call whose parameters you guessed (name the line).
