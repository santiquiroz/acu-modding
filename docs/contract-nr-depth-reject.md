# Contract: depth test for the async NR edit (ghost trails on silhouettes)

## Why

The NR edit applied to frame t was computed on a snapshot 1-4 frames older and is moved to frame t with camera-only
motion. Where something covers or uncovers the background (a character moving on its own, the edge of a near object
while the camera turns), the reprojected point lands on a different surface in the snapshot, and that surface's edit is
painted on the current pixel: a translucent trail of the wrong surface. Measured on the real sequence
`nr-seq/20261203-152526` (60 frames, camera turning 25-30 px per frame): 2-3 % of the pixels per frame change depth by
more than 25 % after camera reprojection, and they still receive about 40 % of the normal edit.

The colour test in `apply_delta.comp` (`historyWeight`) cannot catch it: it only rejects when the old colour falls
outside the min/max of a 3x3 box of the current frame at network size (about 8x8 render pixels). Next to a silhouette
that box holds both surfaces, so the old colour is always inside and the weight stays 1 whatever the `reject` value
(measured: `reject` 1, 0.5 and 0.25 give the same ghost metric, 0.46-0.47).

Fix: apply the edit only where the snapshot depth at the reprojected point agrees with the current depth, and keep the
temporal history only where the previous frame's depth agrees too. Same idea as the depth clip of TAA/FSR.

Do not run the game or git: the orchestrator builds, runs the harness and tests in game. Small functions with names
that say what they do; no doc comments; one-line comments only for a non-obvious why.

## Files (all under C:\personal\acu-modding)

- `plugins/ACUUpscale/nr_bridge/snapshot.comp`
- `plugins/ACUUpscale/nr_bridge/apply_delta.comp`
- `plugins/ACUUpscale/nr_bridge/acu_nr_bridge.cpp`

Touch nothing else.

## 1. snapshot.comp: keep each slot's depth with its input colour

`inImg` (the per-slot `in[s]`, RGBA32F) is written only here and read only by the apply pass (`netIn`); its alpha is
unused. Store the snapshot depth in it:

```glsl
imageStore(inImg, ivec2(p), vec4(c.rgb, depth));
```

with `depth` the same value already written to `snapDepth` (move the `depth` line above the two `imageStore` calls).
`outImg` and `snapDepth` stay exactly as today (the network input must not change).

## 2. apply_delta.comp

New inputs:

- set 0, binding 5: `uniform sampler2D curDepth;` the current frame's device depth at render size (the bridge's
  `depthView`, the same image `snapshot.comp` reads as `depthSrc`).
- push constant: append `uint depthInverted;` after `hasHistory` (1 = reversed Z, nearest is largest).

New functions:

```glsl
// Proportional to 1/z for reversed-Z (d) and for a standard far >> near projection (1 - d).
float inverseDistance(float d) { return pc.depthInverted != 0u ? d : 1.0 - d; }

float depthAgreement(float a, float b) {
    if (a < 1e-6 && b < 1e-6) return 1.0;
    if (min(a, b) < 1e-6) return 0.0;
    return 1.0 - smoothstep(0.15, 0.35, abs(log(a / b)));
}
```

`a` and `b` are `inverseDistance` values. 0.15-0.35 in log ratio = 16-42 % distance change: camera translation between
two frames stays below it, a silhouette against the background is far above it.

Values used per pixel `p` (render size):

- `now = inverseDistance(texelFetch(curDepth, ivec2(p), 0).r)`
- `then = inverseDistance(texelFetch(netIn, nearest(luv, netIn), 0).a)` where `nearest` is
  `clamp(ivec2(luv * vec2(textureSize(netIn, 0))), ivec2(0), textureSize(netIn, 0) - 1)` (nearest texel: a bilinear
  depth across a silhouette is a depth no surface has).

Fresh edit (both the `keep == 0` branch and the history branch): where today
`float w = pc.reject > 0.0 ? historyWeight(uv, old) : 1.0;`, use

```glsl
float w = pc.reject > 0.0 ? historyWeight(uv, old) * depthAgreement(now, then) : 1.0;
```

History (only in the `keep > 0` path):

- Write the current inverse distance into the history alpha: `imageStore(editNext, ivec2(p), vec4(E, now));`
  (today the alpha is 0.0).
- Inside `if (q inside [0,1])`, after `h` is computed:
  `float hd = pc.reject > 0.0 ? depthAgreement(now, texelFetch(editPrev, nearest(q, editPrev), 0).a) : 1.0;`
  then `h *= hd;` before `E` is computed. `k` and the rest of the formula stay as they are.

`reject = 0` keeps today's behaviour exactly (no colour test, no depth test). A still image must give the same output
as today (equal depths give agreement 1).

## 3. acu_nr_bridge.cpp

- `build_apply_pipeline`: the apply set layout gets 6 bindings (binding 5 = combined image sampler, compute stage).
- `write_apply_set`: write binding 5 with `nr->depthView`, `nr->linearSampler`, `VK_IMAGE_LAYOUT_GENERAL`
  (6 writes).
- `build_desc_sets`: count the combined image samplers all sets now need (the 4 apply sets take one more each) and
  raise `sizes[1].descriptorCount` if 64 is no longer enough.
- `ApplyPush`: append `uint32_t depthInverted;` after `hasHistory`, filled with `frame->depthInverted != 0 ? 1u : 0u`
  where the push is built (`ApplyPush push{...}`). The pipeline layout already uses `sizeof(ApplyPush)`.
- Check that `depthImage` holds the current frame's depth when the apply pass runs (the per-frame copy into
  colour/depth/motion happens before the apply dispatch) and that it is in `VK_IMAGE_LAYOUT_GENERAL` there. Report
  what you found.

## Acceptance (the orchestrator runs these)

- `& "$env:LOCALAPPDATA\acu-modding\venv\Scripts\python.exe" -I tools\nr\build_nr_bridge.py --test` builds and passes.
- Harness on `nr-seq/20261203-152526` (`nr_bridge_test --seq ... reuse=3 reject=1 temporal=0.67`), then
  `tools/nr/nr_seq_metrics.py`: `ghost` mean drops below today's 0.47 and `added` mean does not rise above 0.12.
- Harness on `nr-seq/static-jit`: output equal to today's within noise.
- In game (Gears of War 2 and ACU): no trailing copy of edges behind the character while turning the camera.

## Result (2026-12-08)

Measured on `nr-seq/20261203-152526`, `reuse=3 reject=1 temporal=0.67`. The harness is asynchronous: repeated runs of
the same DLL differ by about ±0.002 on every metric below.

| Run | added mean | ghost mean (p95) | mean edit on depth-mismatch pixels | mean edit elsewhere |
|---|---|---|---|---|
| before (box rejection only) | 0.094 / 0.095 | 0.47 (0.64) | 3.05 | 7.78 |
| depth agreement (shipped) | 0.122 / 0.124 | 0.42 (0.58) | 1.65 | 7.66 |
| plus 3x3 best match in the snapshot | 0.115 | 0.45 (0.63) | 2.64 | 7.77 |
| plus a tolerance widened by surface slope | 0.118 | 0.42 (0.60) | 1.88 | 7.61 |

- The shipped version cuts the edit that lands on disoccluded and moving silhouettes by 46 % and leaves the rest of
  the image alone. `added` goes over the 0.12 target by 0.003. The extra sits in the frame where a new network result
  lands: the snapshot depth is one jittered pixel, so at static edges the test flips between snapshots. That is
  0.1/255 on average, and neither variant fixed it without giving back most of the ghost cut.
- `static-jit`: the old DLL against itself differs by 0.30 mean (0.47 max) per frame. The new DLL against the old one
  differs by 0.31 to 0.35 (0.50 to 0.52 max).
- Pool use after the change: 47 of 64 combined samplers, 29 of 48 storage images, 15 of 24 sets.
- Gears of War 2 already passes `depthInverted = 1` (`gow2_nr_params.h`), the same convention as ACU.
