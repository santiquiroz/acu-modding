# Contract: camera-cut reset for FSR, NR and frame generation (ACUUpscale)

## Why

`UpscalePass` sets `g_pass.reset` only when the render size or the options change. Cinematics cut the camera
several times per minute, and teleports, fast travel and respawns are cuts too. With no reset, FSR keeps
history from the old shot (ghosting for a few frames), the NR filter reuses its old frame, and frame
generation interpolates one frame that blends the two shots. `FsrBridge::Frame::reset` already feeds the
FSR dispatch, the NR job and the frame-generation prepare (`FrameGeneration.cpp`, `prepare.reset`), so a
single flag fixes all three.

## Data

`ReadCameraTransform()` (`PluginRuntime.h`) returns the camera-to-world matrix as `Matrix16` in vmath
column-major storage: element (row, column) is `m[column * 4 + row]`. The rotation is the upper 3x3
(orthonormal columns), the position in metres is `m[12], m[13], m[14]`. Two real consecutive-ish logged
cameras (600 frames apart, player standing still) for tests:

```
A: -0.9659019 0.2589083 -0.000256693 0 -0.2519517 -0.9401765 -0.2293216 0 -0.05961461 -0.2214375 0.9733506 0 539.483 35.00886 25.21739 1
B: -0.9659746 0.2586379 -0.0003984384 0 -0.2511378 -0.9383286 -0.2376342 0 -0.06183507 -0.2294484 0.9713547 0 539.5355 35.20509 25.29353 1
```

## 1. Pure functions (in `UpscaleMath.h/.cpp`, tests in `tests/UpscaleMathTests.cpp`; write the tests first)

```cpp
// Camera-to-world transforms: rotation in the upper 3x3, position in m[12..14].
float CameraTravelMeters(const Matrix16& previousCamera, const Matrix16& currentCamera);
float CameraTurnRadians(const Matrix16& previousCamera, const Matrix16& currentCamera);
bool IsCameraCut(const Matrix16& previousCamera, const Matrix16& currentCamera);
```

- `CameraTravelMeters`: Euclidean distance between the two positions.
- `CameraTurnRadians`: angle of the relative rotation. `cos = (sum over r,c < 3 of prev(r,c) * cur(r,c) - 1) / 2`
  (that sum is the trace of prevᵀ·cur), clamped to [-1, 1], then `acos`.
- `IsCameraCut`: true when travel > `kCameraCutMeters` (1.5f) or turn > `kCameraCutRadians` (0.44f, about 25°).
  Both constants named in `UpscaleMath.cpp` with a one-line comment: gameplay never moves the camera that
  much in one frame (sprint ~0.15 m, leap of faith under 1 m at 30 fps, a fast mouse turn well under 25°).

Tests (one `TestCameraCut()` function, added to the `main` chain):
- A vs A → travel 0, turn 0, not a cut.
- A vs B (real cameras) → not a cut; travel about 0.21 m (±0.02).
- A vs A translated by +60 m in x (teleport) → cut.
- A vs A translated 1.4 m → not a cut; 1.6 m → cut.
- A vs A rotated about world z by 20° → not a cut, turn ≈ 0.349 (±0.001); by 30° → cut.
- A vs A rotated 180° about world z and moved 2 m (shot/reverse shot) → cut, turn ≈ π (±0.001).
- Rotating means multiplying the 3x3 by a z-rotation on the left (world axis); build it in the test with a
  small helper, keep the position unchanged unless the case says otherwise.

## 2. Wire-up in `UpscalePass.cpp`

- `Pass` gets `std::optional<Matrix16> previousCamera;`.
- New function `void NoteCameraCut(const std::optional<Matrix16>& camera)`: when both `camera` and
  `g_pass.previousCamera` exist and `IsCameraCut` is true, set `g_pass.reset = true` and log
  `upscale: camera cut <travel> m, <turn> deg -> FSR/NR/frame generation history reset` (one decimal each).
  Always store `camera` into `g_pass.previousCamera` afterwards.
- Call it in `Evaluate` right after the `if (!g_pass.sceneColor || ...)` early return, with
  `ReadCameraTransform()`, before `BuildFrame` runs (so the same frame carries the reset).
- Nothing else changes: no new options, no menu entries.

## Verification

- `tools/build-upscale.ps1` (no `-Deploy`: the game may be running) builds with `/W4 /WX` and every suite
  passes, including the new tests.
- Do not run git add/commit/checkout; leave the changes in the working tree. Do not touch other files.

## In-game check (orchestrator, not the delegate)

Deploy with ACU closed; in an idle-gated job: stand still 20 s (expect 0 cut lines), teleport to the Bastille
and back (expect one cut line per teleport), then a real cinematic when one can be triggered.
