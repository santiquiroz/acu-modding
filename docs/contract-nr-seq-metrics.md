# Contract: metrics for NR runs over a dumped gameplay sequence

## Why

The NR filter shows vibration and ghosting in motion. `nr_bridge_test --seq` replays a dumped gameplay sequence
through the bridge and writes the NR output of every frame. This tool says, per run (one per bridge setting), how
much temporal instability the NR adds on top of the input, whether it pulses with the job cadence, and how much edit
lands where the content changed (ghost), plus images to look at.

## File

- `tools/nr/nr_seq_metrics.py` (new) and `tools/tests/test_nr_seq_metrics.py` (new). No git commands.
- Python 3 + numpy + Pillow only (venv `%LOCALAPPDATA%\acu-modding\venv`). Small pure functions, no doc comments.

## Inputs

```
python tools/nr/nr_seq_metrics.py <dump_dir> <W> <H> <out_png_dir> <name>=<run_dir> [<name>=<run_dir> ...]
    [--first N] [--count N] [--jit-sign S] [--reuse name=N ...]
```

- `<dump_dir>`: `ACUUpscale-frame-in<i>.raw` (RGBA8, W*H*4 bytes, rows unpadded), `ACUUpscale-frame-motion<i>.raw`
  (R16G16 float16, W*H*2 values, render pixels), `jitter.txt` (lines `<i> <jx> <jy>`, render pixels).
- `<run_dir>`: `out<i>.raw` (RGBA8 like `in`), the bridge output for frame i.
- Frames `[first, first+count)`; default first 0, count = every frame present in all runs.
- `--reuse name=N`: job cadence of that run, for the period breakdown (default 2 when absent).

Use RGB only, as float32 in 0..255.

## Geometry

Motion `m_t(p)` maps a pixel of frame t to where the same surface was in frame t-1 (unjittered): `x_{t-1} = x_t + m`.
Frame t was rendered jittered by `j_t` (content moved +x right, +y down). So the pixel `p` of frame t shows what frame
t-1 shows at `q = p + m_t(p) + S * (j_{t-1} - j_t)`, with `S = --jit-sign` (default 1).
`warp(X_{t-1})` = bilinear sample of frame t-1 at `q` (pixel centres at integer + 0.5 is NOT needed: use array
indices, `q` in pixel units; outside the image → invalid).

## Metrics per run, per frame t >= first+1

- `r_in(t) = |in_t - warp(in_{t-1})|` mean over RGB per pixel; `r_out(t)` the same with `out`.
- `stable(t)`: valid pixels with `r_in < 6` (surfaces that reproject well: static world, no disocclusion).
- `changed(t)`: valid pixels with `r_in > 24` (moving objects, disocclusions).
- `edit_t = out_t - in_t` (per RGB). `edit_change(t)` = mean over `stable(t)` of `|edit_t - warp(edit_{t-1})|`.
- `added(t)` = mean over `stable(t)` of `r_out - r_in`.
- `ghost(t)` = mean over `changed(t)` of `|edit_t|` (RGB mean) divided by the mean over `stable(t)` of `|edit_t|`
  (how much edit lands on changed content relative to normal; > 1 means edit piles up where content changed).

Report per run: mean and p95 over t of `added`, `edit_change`, `ghost`; and `added` averaged by `t % reuse`
(the cadence breakdown, one number per phase).

Self-check printed first (input only, no run needed): mean over t of the mean `r_in` over valid pixels for
`S = 1`, `S = 0`, `S = -1`. The right sign is the smallest; it validates the geometry.

## Images (in `<out_png_dir>`)

- `strip.png`: one row per run plus a first row `in`; columns = 8 consecutive frames starting at the middle frame;
  each cell a crop of 480x270 pixels centred at (W/2, H*0.6) (where the character usually is). Label each row with
  its name (PIL default font) in the top-left of its first cell.
- `edit-<name>.png` for each run: same 8 frames, crop, showing `128 + 4 * edit` clipped to 0..255.
- `added-<name>.png`: the full frame at the middle frame showing `clip((r_out - r_in) * 8, 0, 255)` as grey.

## Output text

```
self-check r_in: S=+1 x.xx | S=0 x.xx | S=-1 x.xx
<name>: added mean x.xxx p95 x.xxx | edit_change mean x.xxx p95 x.xxx | ghost mean x.xx p95 x.xx | by phase a.aaa b.bbb ...
```

## Tests (`tools/tests/test_nr_seq_metrics.py`, in the style of `tools/tests/test_flicker_metrics.py`: load the tool with importlib, plain asserts, `main` runs every test and prints `OK`; no pytest)

- Warp: an image shifted right by 3 px with motion m = (-3, 0) everywhere (current pixel p was at p-3) and zero
  jitter warps back to the shifted image exactly on the valid interior.
- Jitter sign: frames that differ only by jitter (j_{t-1} = (0.5, 0), j_t = (-0.5, 0), content shifted accordingly)
  give r_in near 0 with S = 1 and clearly larger with S = -1.
- `added` is 0 when out == in; `ghost` > 1 when the edit is only non-zero on the changed pixels.

## Acceptance

`%LOCALAPPDATA%\acu-modding\venv\Scripts\python.exe tools/tests/test_nr_seq_metrics.py` prints `OK`.

## Report

Files changed and anything you could not satisfy.
