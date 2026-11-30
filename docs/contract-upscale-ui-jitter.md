# Contract: no camera jitter for the UI layer (ACUUpscale)

## Why

Mission icons shake with FSR + `jitter`. FSR runs in `UpscalePass::Evaluate`, triggered when the game clears
the UI layer render target on the immediate context (`HookClearRenderTargetView` -> `IsUiLayerClear`). Everything
drawn after that point is UI composited over FSR's output, so it must not carry the sub-pixel camera jitter.
But `CameraJitter::OffsetForCameraUpload` jitters every camera constant-buffer upload of the frame
(about 260 per frame), including the ones the 3D mission icons make after Evaluate. Nothing compensates that
jitter on the UI, so the icons move by up to half a render pixel every frame.

## What

1. `plugins/ACUUpscale/src/CameraJitter.h` / `.cpp`
   - Add `void NoteSceneEvaluated();` in namespace `CameraJitter`. It sets a per-frame flag
     (`g_shared.sceneEvaluated = true`, under `g_shared.mutex`).
   - `CloseFrame()` resets the flag to false (it already runs once per frame from `Tick`).
   - `OffsetForCameraUpload(context)`: after the existing `!g_active || !UseConstantBuffer()` check, if
     `context == g_immediate && g_shared.sceneEvaluated`, count it (`++g_shared.lateUploads`) and return
     `std::nullopt` (no jitter, no `NoteExecuted`).
   - `HookExecuteCommandList`: if `g_shared.sceneEvaluated` is true when a command list that has a tag in
     `g_shared.lists` (it recorded camera uploads) is executed, `++g_shared.lateLists` (diagnostic only:
     those uploads were jittered at record time and cannot be undone here).
   - `LogJitteredPasses()`: append `"; after the upscale: " + lateUploads + " immediate camera uploads left
     unjittered, " + lateLists + " jittered command lists executed"` and reset both counters with the others.
2. `plugins/ACUUpscale/src/UpscalePass.cpp`: in `Evaluate(ID3D11DeviceContext* context)`, call
   `CameraJitter::NoteSceneEvaluated();` at the point where `g_pass.evaluatedThisFrame` becomes true (or at
   the start of `Evaluate` if that flag is set by the caller). Include `CameraJitter.h` if needed.

No other behavior change. When FSR is off or never evaluates, the flag stays false and every upload is
treated as before.

## Gates

- `tools/build-upscale.ps1` builds clean (`/W4 /WX`) and all test suites pass (the orchestrator runs it).
- No new files, no new dependencies, no git commands.
