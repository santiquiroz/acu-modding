# Contract: capture training frames in game, unattended

Plan: `docs/nr-distill-plan.md`. The network input in game is the render-resolution scene before FSR, sampled
bilinearly to 960x540 (`plugins/ACUUpscale/nr_bridge/snapshot.comp`: `texture(colourSrc, (p + 0.5) / netSize)`).
ACUUpscale already dumps that scene: creating `ACUUpscale-dumpframe.txt` next to the plugin makes it write
`ACUUpscale-frame-in0.raw` (RGBA8, render width x height, rows packed) plus other files for two frames, and log
`upscale frame dump 0: <w>x<h> jitter ...` in `ACUUpscale.log` (see `Save-FrameDump` in `tools/acu-upscale-test.ps1`).

## 1. `tools/nr/dump_to_frame.py` (new)

`dump_to_frame.py <in0.raw> <width> <height> <out.png>`: reads the RGBA8 raw, drops alpha, resamples to 960 x
round_even(height * 960 / width) (as `net_size` in `acu_nr_bridge.cpp`: 540 for 16:9) with GPU-style bilinear
sampling at pixel centres, no antialiasing: output pixel (i, j) samples source position
`((i + 0.5) * width / 960 - 0.5, (j + 0.5) * height / out_h - 0.5)`, clamped to the edge. Rounds to uint8
(`floor(x + 0.5)`), saves PNG. Pure function `resample_bilinear(rgb: np.ndarray, out_w, out_h) -> np.ndarray` plus a
thin CLI. numpy + PIL only. Test in `tools/nr/test_nr_tools.py`: a 4x2 -> 2x1 case computed by hand, and a constant
image stays constant.

## 2. `tools/nr/capture-frames.ps1` (new, PowerShell 7)

Params: `[int]$Count = 400`, `[int]$MinIdleSeconds = 180`,
`[string]$OutDir = "$env:LOCALAPPDATA\acu-modding\nr\train\frames-game-$(Get-Date -Format yyyyMMdd-HHmmss)"`.

Reuse, by copying the small functions from `tools/acu-upscale-test.ps1` (do not dot-source it; it runs a test):
`Stop-Acu`, `Start-AcuInGame` (with its `acu-run.ps1` call), the `$plugins`, `$tools`, `$py` paths, and its Ollama
handling (`ollama-gpu-toggle.ps1 pause`, resume in `finally` only if it was running).

Flow:
1. Idle gate: `GetLastInputInfo` (user32) idle time >= `$MinIdleSeconds`, and the foreground window is not
   full screen on its monitor (compare `GetWindowRect` of `GetForegroundWindow` with the monitor bounds from
   `MonitorFromWindow` + `GetMonitorInfo`; full screen = covers the monitor and is not ACU). Otherwise print
   `capture: user active` and exit 3 without touching anything.
2. Save the current content of `$plugins\ACUUpscale-fsr.txt` (may not exist), then write `on jitter` to it (FSR on so
   the dump runs; no `nr` so the frame is the network's input, no `framegen`).
3. Pause Ollama; `Start-AcuInGame` (exit 2 `NO_GAMEPLAY` if it fails, after restoring step 2 and Ollama).
4. Loop `$Count` times:
   - One random action through `tools/acu-keys.ps1` (pass keys with `-Keys`): pan `PAN<dx>*<ms>` with dx uniform
     in [-1500, 1500] and ms in [300, 1500]; then 70 %: `W*<ms>` with ms in [500, 3500]; 15 %: `SPACE`; 15 %: nothing.
     Run `acu-keys.ps1` and wait for it. If its output contains `not in the foreground`, stop the loop.
   - Quiet gap: sleep 1500 ms, then read the idle time; if it is below 1200 ms someone used the PC during the gap:
     print `capture: user input, stopping` and stop the loop.
   - Remove old `$plugins\ACUUpscale-frame-*.raw`, create `$plugins\ACUUpscale-dumpframe.txt` (empty), wait up to
     10 s for `ACUUpscale-frame-in0.raw` to reach `w*h*4` bytes (w, h from the last `upscale frame dump 0:` log line;
     read the log after the file appears), then run `& $py -I "$tools\nr\dump_to_frame.py" <raw> w h
     "$OutDir\game_<index:0000>.png"`. Skip the frame (no file) if the mean of the 960x540 PNG is under 25 or its
     standard deviation under 20 (loading screens, menus): let `dump_to_frame.py` take an optional `--min-mean 25
     --min-std 20` and exit 4 when it skips.
   - Remove the raw files.
5. `finally`: `Stop-Acu`, restore `ACUUpscale-fsr.txt` exactly (delete it if it did not exist), resume Ollama if it
   was running, remove `ACUUpscale-dumpframe.txt` if left. Print `capture: <n> frames in <OutDir>`.

Never type when ACU is not the foreground window (acu-keys already checks). Never kill any process other than ACU
(and ACU only after `CloseMainWindow` times out, as `Stop-Acu` does). Exit 0 when at least one frame was saved.

## Not allowed

No edits under `third_party/` or to existing tools other than adding the test to `tools/nr/test_nr_tools.py`.
Do not run git, builds, installs or the scripts.
