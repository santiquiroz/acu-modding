# Contract: choose the small DLSS-NR network from the menu without changing the default (ACUUpscale + acu_nr_bridge)

## Why

We distilled our own weights for NVIDIA's small network shape (31 blocks; `dlssnr-small.bin`). They run cheaper than
the ht network (about +3 fps in game) and show no artifacts, but the effect is milder: about 32 dB against ht on game
frames, so it should be a choice, not the new default. The runtime picks the network as: the caller's
`RuntimeConfig::network` over `DLSSNR_MODEL` over `dlssnr-amd.ini`, and with none of them it picks small as soon as
`dlssnr-amd/dlssnr-small.bin` exists (`third_party/DLSSNR-RDNA3/linux/src/core/nr_runtime.cpp` around line 1076). The
bridge never sets `RuntimeConfig::network` today, so installing the file would silently switch everyone to small.
The plugin must always say which network it wants.

## What

1. `plugins/ACUUpscale/nr_bridge/acu_nr_bridge.h`, `AcuNrConfig`: append after `networkWidth, networkHeight`
   `int32_t network; /* 0 the original (ht) network, 1 the small one (dlssnr-amd/dlssnr-small.bin; missing: original) */`.
2. `plugins/ACUUpscale/nr_bridge/acu_nr_bridge.cpp`:
   - `struct AcuNr`: `int network = 0;`, set in `acu_nr_create` from `config->network` when
     `config->size >= offsetof(AcuNrConfig, network) + sizeof(int32_t)`, else 0.
   - Where the bridge fills `nr::RuntimeConfig config` (the block with `config.reuse = false;`):
     `config.network = nr->network;`.
   - The existing "lista (warm-up ...)" log line gains `", red " + std::string(nr->network == 1 ? "small" : "original")`.
3. `plugins/ACUUpscale/src/FsrBridge.h`, `Frame`: `bool neuralSmall = false;`. `FsrBridge.cpp`, `EnsureNeural`: keep
   `g.nrSmall` next to `g.nrReuse`, add `&& g.nrSmall == frame.neuralSmall` to the reuse check, set
   `config.network = frame.neuralSmall ? 1 : 0;` and `g.nrSmall = frame.neuralSmall;` next to the reuse lines.
4. `plugins/ACUUpscale/src/UpscalePass.cpp`:
   - `Options`: `bool neuralSmall = false;`, read as `words.count("nr_small") > 0`; `BuildFrame` sets
     `frame.neuralSmall = options.neuralSmall;`; `Describe` appends `" nr-small"` when `options.neural && options.neuralSmall`;
     `PollControlFile` adds it to `changed`.
   - `IsMenuWord`: also `word == "nr_small"`.
   - `WriteControlFile`: replace its five scalar parameters with one `const MenuChoice&` (a struct in the anonymous
     namespace: `bool enabled; float sharpness; bool neural; int neuralReuse; float neuralIntensity; bool neuralSmall;`)
     and write `" nr_small"` after `" nr"` when `neural && neuralSmall`.
   - Menu: right after the "Neural Rendering" checkbox, inside the same `BeginDisabled(!enabled)` block,
     `ImGui::Checkbox("Red pequeña (más fps, efecto más suave)", &small)` with `bool small = options.neuralSmall;`;
     a change writes the control file like the other controls.
5. `README.md`, next to the other NR tokens: `nr_small` (the small network with our distilled weights in
   `%LOCALAPPDATA%\acu-modding\nr\inst\dlssnr-amd\dlssnr-small.bin`; without the file the runtime falls back to the
   original network and logs why).

## Tests

No unit test (GPU path and ImGui). Gates: `tools/build-upscale.ps1` (plugin with `/W4 /WX` and its unit tests, plus
the NR bridge) compiles clean; the orchestrator runs it and the in-game check. Keep functions short (CRAP < 10). Only
the files listed. No git commands.
