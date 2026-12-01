# Contract: `fsrdebug` option (FSR parameter checking + debug view, ACUUpscale measurement knob)

## Why

A static camera still flickers about 2x more with jitter than without it, and it does so with both the FSR 4.1 and the
FSR 3.1 provider (static-pixel consecutive-frame diff: 4.1 ~1.97 vs ~0.75, 3.1 1.61 vs 1.02). Every input we checked by
hand looks right (jitter sign, units, phase count, lag, near/far, FOV, motion vectors, reset), so the next step is to ask
FSR itself: the runtime can validate the dispatch values (reporting problems through the message callback the bridge
already logs) and can draw its internal masks (disocclusion, history, depth) into the output.

## What

1. `src/FsrBridge.h`: `Frame` gets `bool debug = false;`.
2. `src/FsrBridge.cpp`:
   - The bridge state gets `bool contextDebug = false;`. `EnsureContext` also recreates the context when
     `g.contextDebug != frame.debug`, and stores `g.contextDebug = frame.debug` next to `g.contextDepthInverted`.
   - Context creation: when `frame.debug`, OR `FFX_UPSCALE_ENABLE_DEBUG_CHECKING | FFX_UPSCALE_ENABLE_DEBUG_VISUALIZATION`
     into `upscale.flags`.
   - Dispatch: when `frame.debug`, OR `FFX_UPSCALE_FLAG_DRAW_DEBUG_VIEW` into `dispatch.flags` (keep the existing sRGB
     flag logic).
3. `src/UpscalePass.cpp`:
   - `Options` gets `bool fsrDebug = false;`; `ReadControlFile` sets it from the word `fsrdebug`.
   - `Describe` appends `" fsr-debug"` when set.
   - `PollControlFile` counts a `fsrDebug` change as a change.
   - `BuildFrame` sets `frame.debug = options.fsrDebug;`.

Without the `fsrdebug` word nothing changes. Keep each function short and flat (extract a tiny helper such as
`uint32_t CreateFlags(const FsrBridge::Frame&)` / `uint32_t DispatchFlags(const FsrBridge::Frame&)` if a line would get
long).

## Gates

`tools/build-upscale.ps1` compiles with `/W4 /WX` and every unit test passes (the orchestrator runs it). Only
`FsrBridge.h/.cpp` and `UpscalePass.cpp`. No git commands, no build commands. (No unit test: the change only forwards
flags to the D3D12 runtime; the orchestrator verifies it in game.)
