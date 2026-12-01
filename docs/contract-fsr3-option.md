# Contract: `fsr3` option to pick the FSR 3.x upscaler provider (ACUUpscale measurement knob)

## Why

With the constant-buffer jitter fixed (commit 9737f0a), a static camera still flickers about 3x more with jitter than
without it (center-crop consecutive-frame diff on static pixels 1.86 vs 0.63), spread over every geometry edge. The
jitter that FSR receives matches the drawn one (lag 0, no mixed frames) and no camera-buffer kind or matrix explains it.
The loader exposes three upscaler providers (4.1.1, 3.1.5, 2.3.4) and the bridge always picks 4.x. Comparing against the
analytic FSR 3.1 on the same frames tells whether the residual shimmer belongs to the FSR 4.1 model or to our inputs.

## What

1. `src/UpscaleMath.h/.cpp` (pure helpers, testable):
   - `int ProviderMajorVersion(const std::string& name)`: same behavior as the existing `MajorVersion` in
     `FsrBridge.cpp` (integer value of the first run of digits, `-1` when the name has no digit). Move the logic here and
     make `FsrBridge.cpp` call it (delete the local `MajorVersion`).
   - `std::optional<size_t> FindProviderIndex(const std::vector<std::string>& names, int major)`: index of the first
     name whose `ProviderMajorVersion` equals `major`, `std::nullopt` when none does.
2. `src/FsrBridge.h`: `Frame` gets `int providerMajor = 4;`.
3. `src/FsrBridge.cpp`:
   - `ChooseProvider(int major)`: build the name list from `g.providers`; pick `FindProviderIndex(names, major)`, else
     `FindProviderIndex(names, 4)`; when found set `g.provider` to that name and return its id; otherwise keep today's
     fallback (`g.provider = g.providers.front().name; return 0;`).
   - The bridge state gets `int contextProviderMajor = 0;`. `EnsureContext` also recreates the context when
     `g.contextProviderMajor != frame.providerMajor`, calls `ChooseProvider(frame.providerMajor)`, and stores
     `g.contextProviderMajor = frame.providerMajor` next to `g.contextDepthInverted`.
4. `src/UpscalePass.cpp`:
   - `Options` gets `int providerMajor = 4;`; `ReadControlFile` sets `options.providerMajor = words.count("fsr3") ? 3 : 4;`.
   - `Describe` appends `" fsr3"` when `providerMajor == 3`.
   - `PollControlFile` counts a `providerMajor` change as a change (so the history resets).
   - `BuildFrame` sets `frame.providerMajor = options.providerMajor;`.

Everything else unchanged. Without the `fsr3` word the bridge behaves exactly as today (4.x provider).

## Tests (`tests/UpscaleMathTests.cpp`, same style as the existing tests)

- `ProviderMajorVersion("4.1.1") == 4`, `("3.1.5") == 3`, `("FSR 2.3.4") == 2`, `("none") == -1`.
- `FindProviderIndex({"4.1.1", "3.1.5", "2.3.4"}, 3) == 1`, `(..., 4) == 0`, `(..., 1)` is `std::nullopt`,
  `({}, 4)` is `std::nullopt`.

## Gates

`tools/build-upscale.ps1` compiles with `/W4 /WX` and every unit test passes (the orchestrator runs it). Short flat
functions (CRAP < 10). Only `UpscaleMath.h/.cpp`, `FsrBridge.h/.cpp`, `UpscalePass.cpp` and `tests/UpscaleMathTests.cpp`.
No git commands, no build commands.
