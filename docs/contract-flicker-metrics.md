# Contract: temporal flicker metrics from WGC bursts (tools/flicker-metrics.py)

## Why

The user saw textures flickering in-game while automated tests ran two configurations: `on jitter` (frame capture)
and `on jitter framegen hudless nr nr_reuse=3` (the user's own config). Single screenshots 400 ms apart cannot show
frame-to-frame flicker. A game job will record, with a static camera, bursts of consecutive frames for several
`ACUUpscale-fsr.txt` configurations and needs a tool that says which configuration flickers, where, and with what
period (NR reused every 3 frames would show period 3).

## Input

A directory with one `<label>.npz` per configuration, written by the existing burst script:
`numpy.savez(out, frames=<uint8 array T x H x W, green channel of BGRA>, stamps=<float64 array T, seconds>)`.
Label `off` (upscaler disabled, no jitter) is the reference and is required.

## What

New file `tools/flicker-metrics.py`, numpy + PIL only, small pure functions (CRAP < 10), plus
`tools/tests/test_flicker_metrics.py` in the style of `tools/tests/test_fsr_frame_dump.py` (load the tool with
`importlib.util.spec_from_file_location`, plain asserts, `if __name__ == "__main__":` runs every test and prints `OK`).

Functions:

1. `drop_duplicates(frames) -> (frames, dropped)`: removes every frame identical to the previous kept frame
   (`np.array_equal`); returns the kept frames (same dtype) and how many were removed.
2. `static_mask(frames, max_std=2.0) -> bool HxW`: per-pixel temporal std (float32) below `max_std`.
3. `edge_mask(frames, static, min_grad=12.0) -> bool HxW`: `static` AND gradient magnitude (`np.gradient` of the
   temporal mean frame, `hypot`) above `min_grad`.
4. `diff_series(frames, mask) -> (d1, d2)`: float arrays. `d1[t] = mean(|f[t]-f[t-1]|)` over `mask` for t in 1..T-1;
   `d2[t] = mean(|f[t] - (f[t-1]+f[t+1])/2|)` over `mask` for t in 1..T-2 (alternating flicker scores high, smooth
   motion low). Compute in float32.
5. `dominant_period(series, lags=(2, 3, 4, 5, 6)) -> (lag, ac)`: autocorrelation of the mean-removed series at each
   lag, normalised by the lag-0 value; returns the lag with the highest value and that value. When the series has
   zero variance or fewer than `2*max(lags)` samples, return `(0, 0.0)`.
6. `hot_window(std_map, mask, size=(180, 320)) -> (y, x)`: top-left of the `size` window with the largest sum of
   `std_map * mask` (use an integral image; no Python loops over pixels).
7. `analyze(frames, stamps, static, edges) -> dict`: keys `frames, dup, fps, static_d1, static_d2, edge_d1, edge_d2,
   period, period_ac` (fps = (kept-1)/(stamp span of kept frames); means of the d1/d2 series; period from the edge d1
   series).
8. `main(dir)`: loads `off.npz` first to build `static` and `edges` (from `off` frames after `drop_duplicates`), then
   every `*.npz` sorted with `off` first. A file whose frame shape differs from `off` prints
   `<label> skipped: shape <shape> != <off shape>`. Otherwise prints one line:
   `<label> frames=N dup=K fps=F static_d1=x static_d2=x edge_d1=x edge_d2=x period=L(ac=x)` (3 decimals) and writes
   - `<dir>/<label>-std.png`: per-pixel temporal std * 20, clipped to 0..255, uint8 grayscale.
   - `<dir>/<label>-strip.png`: 6 consecutive kept frames (the first 6) cropped at `hot_window(std, static)`, placed
     side by side (180 x 1920).
   Usage `python tools/flicker-metrics.py <dir>`; exit 2 with a message when `off.npz` is missing.

## Tests (synthetic, small frames, e.g. 40 frames of 64 x 96)

- `drop_duplicates`: frames `[a, a, b, b, a]` -> 3 kept, 2 dropped.
- Static noise-free frames with a 16 x 16 patch alternating +40/-40 every frame: `static_mask` from a static
  reference excludes nothing; `diff_series` over a mask covering only the patch gives `d2` mean > 30; over a mask
  outside the patch gives 0.
- A patch toggling with period 3 (on, off, off, on, ...): `dominant_period` of the patch `d1` series returns lag 3.
- Constant series -> `(0, 0.0)`.
- `hot_window` on a std map that is 1 inside a 20 x 30 block at (30, 50) and 0 elsewhere, window (20, 30), mask all
  True -> returns (30, 50).
- `main` on a temp dir with `off.npz` (static) and `flick.npz` (patch flicker) prints a `flick` line whose
  `static_d2` is greater than the `off` line's, and writes both PNGs; without `off.npz` it exits 2.

## Gates

`%LOCALAPPDATA%\acu-modding\venv\Scripts\python.exe tools/tests/test_flicker_metrics.py` prints `OK` (the orchestrator
runs it; your sandbox may not be able to). Only these two files. No git commands.
