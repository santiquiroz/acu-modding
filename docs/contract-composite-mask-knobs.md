# Contract: measurement knobs for the UI composite mask (ACUUpscale)

## Why

With `on jitter` textures flicker in game (static camera: mean frame-to-frame change 4.4 vs 0.7-0.9 for `on`, and
`flipjitter` 6.9, `nomotion` 4.4, `evalcamera` 4.4; no region of the image shifts between frames). In composite mode
(`UpscaleComposite.cpp`) every display pixel is `lerp(Upscaled, post, mask)` with
`mask = saturate(max |post - pre| * 64)`, where `pre` is the scene before FSR and `post` the same target when the game
binds the back buffer. Any pass the game runs between the two (grain, dither, a late effect) turns the mask on and
shows the raw render-resolution frame, which carries the jitter, instead of FSR's output. We need to see the mask and
change its gain without rebuilding.

## What

1. `UpscaleComposite.h/.cpp`:
   - `void SetMaskOptions(float gain, bool showMask);` stores both in `g_composite` (defaults `kMaskGain` and `false`).
   - `CompositeParams`: `float invDisplay[2]; float maskGain; float showMask;` (replaces `pad`); `WriteConstants`
     fills them from the stored values.
   - Shader cbuffer: `float2 invDisplay; float maskGain; float showMask;`. After computing `mask`:
     `Composite[id.xy] = showMask > 0.5 ? float4(mask, mask, mask, 1.0) : float4(lerp(Upscaled[id.xy].rgb, post.rgb, mask), 1.0);`
2. `UpscalePass.cpp`:
   - `Options`: `float uiGain = 64.0f; bool uiMask = false;`
   - `UiGainOption(words)`: prefix `"ui_gain="`, `std::strtof`, clamp `[0, 1024]`, default `64.0f`. `ReadControlFile` sets
     `options.uiGain = UiGainOption(words); options.uiMask = words.count("uimask") > 0;`
   - Right before the existing `UpscaleComposite::Arm(...)` call: `UpscaleComposite::SetMaskOptions(options.uiGain, options.uiMask);`
   - `Describe`: append `" ui-gain " + std::to_string(options.uiGain)` when `uiGain != 64`, and `" ui-mask"` when `uiMask`.
   - `PollControlFile`: add both to `changed`.
3. `README.md`, next to the other control-file tokens: `ui_gain=<x>` (UI mask gain, 64 by default; 0 = FSR everywhere,
   UI included) and `uimask` (shows the mask in grey instead of the image), both diagnostics.

## Tests

No unit test (GPU path). Gates: `tools/build-upscale.ps1` compiles with `/W4 /WX` and its unit tests pass (orchestrator
runs it). The in-game check is the orchestrator's flicker job. Only these files. No git commands.
