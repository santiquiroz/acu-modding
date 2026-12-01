# Contract: jitter the forward-depth camera matrix in the 4912-byte constant buffer (ACUUpscale)

## Why

Under a constant camera offset (`cb 32 0`) the sunlit near roof still renders as a binary black/white cobble pattern
after patching the 496-byte inverse (commit pending, `contract-cb-jitter-inverse-496.md`). The pattern is identical in
consecutive frames, so it is not a temporal feedback loop; a spatial pass (likely screen-space sun shadows marching
in screen space) still projects with an unjittered camera. The only unpatched forward camera matrix the scans found
is in a 4912-byte constant buffer at float 1192, uploaded once per frame (forward depth: row 2 = row 3 except
`w - 0.096`; translation differs from the 272-byte one by a few thousandths, so it may be computed at a different time
in the frame). Sample (row-major, floats 1192..1207):

```
-1.311410  0.352640  0.000516  695.130066
-0.148886 -0.557118  2.344329   40.643311
-0.252253 -0.937739 -0.238869  175.053604
-0.252248 -0.937718 -0.238864  175.149704
```

## What

1. `CameraConstants.h`: add `ViewProjection4912` to `CameraBufferKind`.
2. `CameraConstants.cpp`:
   - `ClassifyCameraBuffer`: when `data.size() == 1228` (4912 bytes): `ViewProjection4912` if
     `IsForwardDepthCameraProjection(data, 1192, p00, p11)`, else `None`.
   - `ApplyClipJitter`: `ViewProjection4912` -> `JitterDirect(data, 1192, offset)` (size guard
     `data.size() >= 1208`).
3. `CameraBufferJitter.cpp`:
   - `kBytes4912 = 4912` accepted by `ConstantBufferBytes` and `HookUnmap`'s patch condition (constant buffers
     only).
   - The `UpdateSubresource` path copies the caller's data into a fixed `std::array<float, kFloatsMax>` with
     `kFloatsMax = 152`, too small for 1228 floats. Add `kCopyFloatsMax = 1228` for that copy buffer only (keep
     `kFloatsMax` for the 608-byte unmatched check, or replace that check with an explicit `kFloats608 = 152`).
   - Stats: `g_vp4912` and `g_unmatched4912`; `TakeStats` becomes
     `"camera608 A vp208 B vp272 C inv496 D vp4912 E via map M update U unmatched 608/208/272/496/4912 v/w/x/y/z"`.

## Tests (`tests/CameraConstantsTests.cpp`)

- 1228-float buffer with `ForwardDepthMatrix()` at float 1192 -> `ViewProjection4912`; at float 1188 -> `None`.
- The reversed-depth VP at float 1192 -> `None`; a NaN in the window -> `None`.
- `ApplyClipJitter(ViewProjection4912, {0.25, -0.5})`: floats 1192..1195 become `row0 + 0.25 * row3`, floats
  1196..1199 become `row1 - 0.5 * row3`; every float outside 1192..1199 unchanged.

## Gates

`tools/build-upscale.ps1` compiles with `/W4 /WX` and all unit tests pass (the orchestrator runs it, then in game:
under `cb 32 0` the sunlit roof keeps its texture and moves 32 px). Keep functions short (CRAP < 10). Only
`CameraConstants.h/.cpp`, `CameraBufferJitter.cpp` and `tests/CameraConstantsTests.cpp`. No git commands.
