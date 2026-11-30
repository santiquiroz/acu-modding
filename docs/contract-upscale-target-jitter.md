# Contract: jitter only camera uploads for render-size targets (ACUUpscale)

## Why

After `contract-upscale-ui-jitter.md`, HUD icons drawn after FSR no longer shake, but the minimap still moves
1.8 px per frame with `jitter` (0.1 px without). The minimap is drawn before FSR into its own texture with a
camera-matching constant buffer, so `CameraJitter::OffsetForCameraUpload` jitters it. Jitter only belongs to
passes that render the scene at render size; any other target (minimap, other offscreen textures) must get
the unjittered camera.

## What

`plugins/ACUUpscale/src/CameraJitter.cpp` only.

1. Pure helper in the anonymous namespace:
   `bool IsRenderSizeTarget(ID3D11DeviceContext* context, UINT renderWidth, UINT renderHeight, std::string& label)`
   - `context->OMGetRenderTargets(1, &rtv, nullptr)`; no RTV bound -> `label = "none"`, return true (keep the
     current behavior for uploads made before a target is bound).
   - Otherwise get the `ID3D11Texture2D` desc (release every COM reference: use `ComPtr` as the rest of the file
     does). `label = "<W>x<H>s<SampleCount>"`. Return `desc.Width == renderWidth && desc.Height == renderHeight`.
     A non-texture-2D resource: `label = "other"`, return true.
2. `OffsetForCameraUpload(context)`: after the existing late-upload check (sceneEvaluated), call the helper with
   `g_shared.jitter.renderWidth/renderHeight`. If it returns false: `++g_shared.skippedTargets[label]`, return
   `std::nullopt` (no jitter, no NoteExecuted / RecordScenePass). If true: `++g_shared.jitteredTargets[label]` and
   continue as today.
   - Add to `SharedJitter`: `std::map<std::string, int> skippedTargets, jitteredTargets;` (include `<map>` if
     missing).
3. `LogJitteredPasses()`: append `"; camera uploads by target: jittered {<label> <n>, ...} skipped {<label> <n>,
   ...}"` (labels in map order, comma separated) and clear both maps with the other counters.

The helper is called with `g_shared.mutex` already held (OffsetForCameraUpload holds it); it must not lock.

## Gates

- `tools/build-upscale.ps1` builds clean (`/W4 /WX`), all tests pass (orchestrator runs it).
- Only CameraJitter.cpp changes. No git commands.
