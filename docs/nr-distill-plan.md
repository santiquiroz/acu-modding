# Plan: a distilled NR network for ACUUpscale

## Why

The NR filter costs about 1.4 ms fixed per frame plus about 4.8 ms of GPU per network job (the 310.8 "ht" network,
71 blocks / 152 layers, at 960x540). NVIDIA ships a lighter network in 310.9.16 ("small": 31 blocks, 76 layers, same
layer families and widths), about 40 % faster in DLSSNR-RDNA3's own measurements, and the runtime already runs it
(`RuntimeConfig::network`, default = small when `dlssnr-amd/dlssnr-small.bin` exists). Its weights are not available
here: the only source is an unofficial redistribution of NVIDIA's DLL, which this project does not download.

So we train our own weights for the small shape, distilled from the ht network we already run.

## What

- Student: the small plan (`dlssnr-pytorch` `network="small"`, runtime `descriptor-small.json`), every layer
  initialised from the ht layer of the same kind and width (`SMALL_FROM_HT` below).
- Teacher: the ht network in `dlssnr-pytorch` with the reference arithmetic (`DLSSNR_TRITON=0`, `DLSSNR_COMPILE=0`).
- Training: quantisation-aware. Master weights are float32 parameters per weight region; the forward reads them
  rounded to their stored type (e4m3 / f16 / f32) with a straight-through gradient. Every non-differentiable exact
  step of the reference arithmetic (e4m3 / f16 rounding, the exponent-field exp, the f16 norm sums) keeps its exact
  forward value and takes the gradient of a smooth surrogate: `smooth + (exact - smooth).detach()`.
- Loss: L1 between student and teacher output (float, before the 8-bit rounding), at 960x540, the size the game runs.
- Export: parameters -> region bytes -> NVIDIA record payloads -> DLSSNRW1 -> the upstream unpackers with
  `descriptor-small.json` -> `pack_model.py` with `model-files-small.txt` -> `dlssnr-small.bin` (NRMODEL1).
- Data: 960x540 ACU frames. Dev set: the deduplicated old screenshots (`%LOCALAPPDATA%\acu-modding\nr\train\frames-old`,
  432 frames, mostly one spot). Real set: frames captured in game with the existing frame dump
  (`ACUUpscale-dumpframe.txt`) while the camera pans and the character moves, only when the PC is idle.
- Weights and data stay under `%LOCALAPPDATA%\acu-modding\nr\` and are never committed.

## Mapping (small block <- ht block), checked by layer names against both descriptors

| small | ht | | small | ht |
|---|---|---|---|---|
| 0 pre | 0 | | 19 dec input | 39 |
| 1-2 C32 inpview, ds | 1, 4 | | 20 split dec | 41 (same names; 40 is unshifted) |
| 3-4 C64 | 5, 8 | | 21 split dec outview | 47 |
| 5-6 C128 | 9, 14 | | 22-23 C256 upsample, outview | 48, 55 |
| 7-8 C256 | 15, 22 | | 24-25 C128 | 56, 61 |
| 9 split enc | 23 | | 26-27 C64 | 62, 65 |
| 10 split pool | 30 | | 28-29 C32 | 66, 69 |
| 11-18 ViT | 31-38 | | 30 post (+ blend_scale) | 70 |

Small 22, 26 and 28 are `upsample_shifted` while ht 48, 62 and 66 are unshifted upsample: same weight layout, the
window grid differs; training absorbs it.

## Phases and gates

0. Spike: the small network initialised from ht, packed and run by the bridge harness at 960x540.
   Gate: network GPU time at least 30 % below ht, and byte-identical output across runs. Otherwise stop.
1. Tooling: payload codec (round trip byte-exact on every ht record), trainable network (forward bit-exact with
   the reference, finite non-zero gradients), export (`dlssnr-small.bin` from parameters).
2. Train on the dev set; held-out PSNR of student vs teacher.
3. Capture real frames in game; retrain.
4. Deploy when the student is close enough to the teacher (target: 40 dB or more against the teacher on held-out
   game frames, no visible artefacts) and measure in game.

## Results (2026-11-30)

- run3 (local + e2e on the dev set): 31.40 dB against the teacher on the 40 held-out game frames (step 400 holdout).
- run6 (init run3, lr 5e-5, rel weight 0.1, 80 % game frames, 400 captured game frames): 3000 steps, 36.95 dB on
  the dev holdout and 33.47 dB on held-out game frames (edit correlation 0.915). Most of the remaining error is low
  frequency (8x8 blocks); a global affine correction only buys 0.2 dB, so 40 dB looks out of reach for this shape.
- run7 (init run6, same recipe, 4000 steps; captures grew the game frames to 800 mid-run): 33.86 dB on the same 40
  held-out game frames (run6 33.47) and 33.90 dB on the new 80-frame game holdout (run6 33.22); train game frames
  36.07 dB. Runs 4 and 5 (rel weight 0.001 and 0.002) were worse than 0.1, so the segment term stays. Frame
  `172332/game_0047` stays at 23.8 dB: the teacher darkens it far more than its neighbours and the student does not
  follow. The gain tracks the new frames more than the extra steps, so run8 grows the game set to 1200.
- run8 (init run7, same recipe, 4000 steps, 1200 game frames): on the same splits as run7, 34.43 dB on the 120-frame
  game holdout (run7 33.92) and 34.17 dB on the old 40 (run7 33.86); train game frames 36.36 dB (run7 35.53), so the
  train/holdout gap stays near 2 dB. Frame `172332/game_0047` still sits at 23.8 dB. Returns are diminishing (+0.3 to
  +0.5 dB for 400 more frames), so training stops here; run8 replaces run7 as `nr_small`.
- run9 and run10 (init run8, run8 recipe plus a low-frequency term `--low-weight`: L1 of the 8x8 block-averaged
  difference, weights 2.0 and 0.5, 4000 steps, same 1200 frames and splits): 34.59 / 34.60 dB on the 120-frame game
  holdout (run8 34.43), 34.34 / 34.33 dB on the old 40 (run8 34.17) and frame `172332/game_0047` at 24.37 / 24.26 dB
  (run8 23.76). At the start the low-frequency L1 was about as large as the per-pixel L1, so most of the error is
  regional brightness and colour. Train game frames rose to 36.98 / 37.00 dB (run8 36.36): the train/holdout gap
  widens to about 2.4 dB, so the term helps fitting more than generalisation. The two weights tie; run9 wins the worst
  frame and the old 40 by a hair and replaces run8 as `nr_small` (run8 kept as `dlssnr-small.run8.bin`). 40 dB stays
  out of reach for this shape.
- In game (RX 7800 XT, 1760x990 -> 2560x1440, `on jitter framegen hudless nr nr_reuse=3`): network GPU time per
  job 18.6 ms (ht) vs 12.4 ms (small, -33 %). Side by side screenshots at 2x zoom are almost identical; the fine grid
  visible on dark walls shows with both networks.
- run9 in game (2026-12-03, same settings, standing still, four alternating rounds): 13.0 ms per job (small) vs about
  21 ms (ht); median 44.6 fps vs 42.1 fps over the ht rounds where the network was already running. Right after a
  switch back to ht the first ~30 s run a handful of jobs at 400 to 1000 ms each (the network is still building), so
  those rounds read high fps and are left out. Screenshots side by side show no artefacts.
- Deployed below the 40 dB gate as the opt-in `nr_small` (file installed in
  `%LOCALAPPDATA%\acu-modding\nr\inst\dlssnr-amd\dlssnr-small.bin`); plain `nr` keeps the original network.
- gears1 (2026-12-07, init run9, run9 recipe, 3000 steps at lr 5e-5, `--game-share 0.8`, 636 Gears of War 2 frames
  from `tools/nr/capture-gears-frames.ps1` plus the 432 old frames): on the 1-in-10 Gears holdout, 36.73 dB vs
  32.28 dB for run9. That holdout sits seconds away from training frames of the same capture, so a fresh capture
  (chapters 3, 7, ..., 27, another seed, 63 frames, scored with `--eval-all --steps 0`) is the real check: 36.38 dB
  vs 33.60 dB, edit correlation 0.82 vs 0.64. The holdout was still rising at step 3000. Installed only for the
  Gears port (`%LOCALAPPDATA%\GearsOfWar2PC\nr\dlssnr-amd\dlssnr-small.bin`, run9 kept as `dlssnr-small.run9.bin`);
  ACU keeps run9. Same-moment screenshots (A/B/A, network swapped by relinking a scratch copy of the NR folder and
  toggling `gow2_nr_small`, which is in the bridge's recreate key while `gow2_nr_dir` is not) show no new artefacts;
  the difference is small at this zoom. Network GPU time in that run was about 11 ms with Ollama busy on the same
  GPU (6.6 ms in the paced measurement without it).
