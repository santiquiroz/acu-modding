# Contract: jitter the second 608-byte camera layout (ACUUpscale)

## Why

Under a constant camera offset (`cb 32 0`) the sunlit near roof still breaks into a stable black/white pattern
(shadow acne), and with Halton jitter the same surfaces flicker. The affine scan (commit 5573628) found the cause
candidate: a SECOND 608-byte constant-buffer layout, uploaded once per frame, never patched. Its float 108 holds the
inverse of the real reversed-Z camera view-projection (the matrix a full-screen lighting pass uses to rebuild world
positions from the jittered depth buffer). It is rejected today because `ClassifyCameraBuffer` requires a camera VP
at float 56, and in this layout floats 56 and 72 hold an identity-view, axis-swapped forward-depth matrix instead:

```
P@40   (real camera, strict)       VP@56 = VP@72 (identity view, NOT the camera)
1.357995 0        0        0        1.357995 0        0        0
0        2.414214 0        0        0        0        2.414214 0
0        0        0.000083 0.100008 0        1.000083 0       -0.100008
0        0       -1        0        0        1        0        0

invP@92 row 3 = (0, 0, 9.999166, 0.000833)   (exact inverse of P@40)

invVP@108 (real camera inverse VP)
-0.711459 -0.025590 5394.940918  0.199103
 0.189950 -0.095603  351.998260 -0.908853
-0.000116  0.402216  252.949188 -0.217854
 0         0           9.999165  0.000833
```

Inverting invVP@108 in double gives a matrix that passes `IsCameraProjection` with the camera's p00/p11
(row 3 norm 1.00004, row 2 xyz norm 8.3e-5, row 2 w 0.0855, p00 1.35795, p11 2.41413), the same VP the first layout
holds at 56 (checked offline).

## What

1. `CameraConstants.h`: add `Camera608Alt` to `CameraBufferKind`.
2. `CameraConstants.cpp`:
   - `bool IsInverseCameraProjection(std::span<const float> data, size_t offset, float p00, float p11)` (anonymous
     namespace): false when the window does not fit or is not finite; `InvertWindow`; true when
     `IsCameraProjection(inverse, 0, p00, p11)`. Mirror of `IsInverseForwardDepthCameraProjection`.
   - `ClassifyCameraBuffer`, 608-float branch: keep the existing `Camera608` test first. Otherwise return
     `Camera608Alt` when all of: `IsCameraProjection(data, 40, p00, p11)`, `IsNegativeUnitZRow(data + 40 + 12)`,
     `IsInverseCameraProjection(data, 108, p00, p11)`. Else `None`. Extract the two tests into small named helpers so
     the branch stays flat (CRAP < 10).
   - `ApplyClipJitter`: `Camera608Alt` -> `JitterDirect(data, 40, offset)`, `JitterInverse(data, 92, offset)`,
     `JitterInverse(data, 108, offset)`. Do NOT touch floats 56..87 (the identity-view matrices are not the camera).
     Size guard `data.size() >= 124`.
3. `CameraBufferJitter.cpp`:
   - Stats: `g_camera608alt` counter for patched uploads. `TakeStats` becomes
     `"camera608 A alt608 F vp208 B vp272 C inv496 D vp4912 E via map M update U unmatched 608/208/272/496/4912 v/w/x/y/z"`.
   - Wherever patched-kind counting switches on the kind (e.g. `PatchData` or the tally that currently treats any
     non-272 kind as one bucket), count `Camera608Alt` in its own counter; check every switch/if over
     `CameraBufferKind` in that file handles the new value.
   - No other change: 608 is already an accepted constant-buffer size.

## Tests (`tests/CameraConstantsTests.cpp`)

Build a 152-float buffer from the file's `TestProjection()` (reversed-Z P with row 3 `(0,0,-1,0)`) and the reversed-Z
VP used by the existing 608 tests (`TestProjection() * TestView()`):

- floats 40..55 = P; floats 56..71 and 72..87 = the identity-view axis-swapped matrix above built with the test
  p00/p11 (`[p00 0 0 0; 0 0 p11 0; 0 1.000083 0 -0.100008; 0 1 0 0]`); floats 92..107 = inverse(P); floats
  108..123 = inverse(VP) -> `Camera608Alt`.
- Same buffer with a valid camera VP at 56 (the existing `Camera608` fixture) -> still `Camera608` (precedence).
- Same alt buffer with floats 108..123 = inverse of the identity-view matrix -> `None`; with a NaN at float 110 ->
  `None`; with P row 3 changed to `(0,0,1,0)` -> `None`.
- `ApplyClipJitter(Camera608Alt, {0.25, -0.5})`: floats 40..43 become `P row0 + 0.25 * P row3`, floats 44..47
  become `P row1 - 0.5 * P row3`; inverting floats 108..123 afterwards gives `VP` with `row0 += 0.25 * row3` and
  `row1 -= 0.5 * row3` (tolerance 1e-3 relative or 1e-4 absolute); inverting floats 92..107 gives the jittered P the
  same way; floats 56..87 and every float outside 40..123 unchanged.

## Gates

`tools/build-upscale.ps1` compiles with `/W4 /WX` and all unit tests pass (the orchestrator runs it, then in game:
under `cb 32 0` the sunlit roof keeps its texture and moves 32 px, and the `on jitter` flicker metric falls). Keep
functions short (CRAP < 10). Only `CameraConstants.h/.cpp`, `CameraBufferJitter.cpp` and
`tests/CameraConstantsTests.cpp`. No git commands.
