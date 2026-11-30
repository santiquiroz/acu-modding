# Contract: motion matrix in double precision (ACUUpscale)

## Why

FSR output shakes 1-2 px per frame even with the camera still. Measured cause: `CurrentToPrevious` in
`plugins/ACUUpscale/src/UpscalePass.cpp` inverts the camera view-projection with the float32 cofactor
`Invert` (`UpscaleMath.cpp`). The camera sits ~540 m from the world origin and the projection has
rows z and w almost equal (near 0.1, far ~4500), so the matrix is ill-conditioned: with the real logged
matrix below, `Multiply(vp, Invert(vp))` moves pixels up to 0.74 px for a perfectly static camera
(float64 inverse: 0.0000 px). The error changes with every tiny camera sway, so FSR reprojects its
history with noise and the image vibrates.

## What

1. `plugins/ACUUpscale/src/UpscaleMath.h` / `.cpp`: add

   ```cpp
   // Previous-frame clip position of a current-frame clip position: previous * inverse(current).
   Matrix16 CurrentToPrevious(const Matrix16& previous, const Matrix16& current);
   ```

   - Compute everything in `double`: convert both inputs to double, invert `current` in double (same
     cofactor expansion as `Invert`, but on doubles; a private helper in the .cpp anonymous namespace),
     multiply `previous * inverse` in double, round each element to float only at the end.
   - Same storage convention as `Multiply` (column-major, element (row, col) = `m[col * 4 + row]`).
   - Singular `current` (|det| < 1e-300 or not finite) returns the identity matrix.
   - Keep the existing float `Invert` and `Multiply` unchanged (other files use them).

2. `plugins/ACUUpscale/src/UpscalePass.cpp`: the existing `CurrentToPrevious(const Matrix16& current)`
   keeps its name and signature but becomes:

   ```cpp
   Matrix16 CurrentToPrevious(const Matrix16& current)
   {
       return ::CurrentToPrevious(g_pass.previousViewProjection.value_or(current), current);
   }
   ```

   (or rename the local one if the overload is ambiguous inside its namespace; the behavior is what
   matters). No other change in UpscalePass.cpp.

3. `plugins/ACUUpscale/tests/UpscaleMathTests.cpp`: add `TestCurrentToPreviousStatic()` and
   `TestCurrentToPreviousMove()`, call both from `main` like the other tests.

   Real logged matrix (column-major order as stored, 16 floats):

   ```
   0.4967732f, 0.4784184f, 0.9093661f, 0.9093459f, -1.26387f, 0.1879343f, 0.3574431f, 0.3574351f,
   -5.97965e-05f, 2.358861f, -0.2129135f, -0.2129088f, -226.9844f, -320.1223f, -497.5636f, -497.4525f
   ```

   Pixel mapping used by both tests (mirrors the motion shader, render size 1760x990, reversed depth):
   `ndc = (px / 1760 * 2 - 1, 1 - py / 990 * 2, 1 - depth, 1)`; `p = TransformPoint`-style multiply of
   the result matrix by `ndc` (write a small helper that multiplies a Matrix16 by a 4-vector, since
   `TransformPoint` takes w = 1, which is fine here); previous pixel = `((p.x / p.w + 1) / 2 * 1760,
   (1 - p.y / p.w) / 2 * 990)`.

   - Static: `CurrentToPrevious(vp, vp)`; for px in {0, 440, 880, 1320, 1759}, py in {0, 495, 989},
     depth in {0.002, 0.005, 0.02, 0.05, 0.3}: |previous pixel - pixel| <= 0.01 px. This MUST fail
     if `CurrentToPrevious` is implemented as `Multiply(previous, *Invert(current))` in float (it
     gives ~0.74 px). Verify that by writing the test first against a float version, then switching
     to double.
   - Move: build `current = P * V(eye)` and `previous = P * V(eye + (0.05, 0, 0.02))` in double from
     the holder projection (row-major P: row0 (1.357995, 0, 0, 0), row1 (0, 2.414214, 0, 0), row2
     (0, 0, -1.000022, -0.1000022), row3 (0, 0, -1, 0)), a view V = rotation about Y by 0.4 rad then
     translation -R*eye with eye = (539.7778, 32.56768, 23.63939); store both as float Matrix16
     (column-major). Take world points w = eye + R^T * (dx, dy, -dist) for dist in {1, 10, 100},
     dx, dy in {-0.3*dist, 0, 0.3*dist}. Project w with `current` (double math on the float matrix) to
     get the current pixel and device depth (`depth = 1 - z/w`), then map that pixel with
     `CurrentToPrevious(previous, current)`; it must match the pixel of w projected with `previous`
     within 0.02 px.

## Gates

- Build and tests: `tools/build-upscale.ps1` (the orchestrator runs it; it compiles every test with
  `/W4 /WX`, so no warnings: use `static_cast` for double/float conversions).
- No other files change. No new dependencies.

## Not in scope

- Reading the view-projection from the camera constant buffer.
- Changing the motion shader or `WriteParams`.
