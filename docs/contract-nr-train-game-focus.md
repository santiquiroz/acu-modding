# Contract: train and select on game frames (tools/nr/distill/train.py)

## Why

Per-folder held-out PSNR of the best run3 student against ht: `frames-old` (old deduplicated screenshots, smoother:
mean horizontal gradient 6.9 vs 9.4-10.5 on captured game frames) scores 40.2 dB on 43 frames, while the captured game
frames (`frames-game-*`, the distribution the deploy gate is about) score 30.9-33.3 dB on 22 frames. The reported mean
(38 dB) is dominated by the easy folder, training samples it 2:1, and `best.pt` is chosen on that mean.

## What

All in `tools/nr/distill/train.py`; tests in `test_train.py`.

1. Pure helpers:
   - `is_game_frame(path) -> bool`: `Path(path).parent.name.startswith("frames-game-")`.
   - `pick_frame(rng, game, other, share)`: returns one path.
     - `share <= 0` or `not game` or `not other`: uniform over `game + other` with exactly
       `pool[int(rng.integers(len(pool)))]` where `pool = game + other` (keeps today's sampling when share is 0
       and the caller passes the paths in their original order; see 2).
     - otherwise: `rng.random() < share` picks `game[int(rng.integers(len(game)))]`, else
       `other[int(rng.integers(len(other)))]`.
   - `summarize_eval(rows) -> tuple[float, float, float]`: `rows` is a list of `(is_game, psnr, corr)`; returns
     `(psnr_all, psnr_game, corr_all)` as plain means; when no row is a game frame, `psnr_game = psnr_all`.
2. `run`: split `train_paths` into `game_train = [p for p in train_paths if is_game_frame(p)]` and
   `other_train` (the rest), each keeping the original order. When `args.game_share <= 0` pass `game=[]` and
   `other=train_paths` so the draw is identical to today. The training loop uses
   `pick_frame(rng, game_train, other_train, args.game_share)` instead of indexing `train_paths`.
   New argument `--game-share` (float, default 0.0, assert `0 <= x <= 1`).
3. Evaluation:
   - `evaluate_rows(student, teacher, holdout, device, controls) -> tuple[list, float]`: the loop that
     `evaluate` has today, returning `[(is_game_frame(path), psnr, corr), ...]` and the elapsed seconds.
   - `evaluate` becomes: `rows, secs = evaluate_rows(...)`; return `(psnr_all, corr_all, secs)` from
     `summarize_eval(rows)` (same return shape as today, so external callers keep working).
   - `eval_and_save` uses `evaluate_rows` + `summarize_eval`; `eval.csv` columns become
     `step,psnr,psnr_game,edit_corr,secs` (header in `start_csv` too); the printed line adds `psnr_game=...`.
   - Best selection: `next_best(best, psnr_game)` (game PSNR, which equals the overall mean when the holdout has no
     game frames).

## Tests (CPU, add to `__main__`)

- `test_is_game_frame`: `Path("x/frames-game-20261130-1/game_0001.png")` -> True; `Path("x/frames-old/old_0.png")`
  -> False.
- `test_pick_frame`: with `np.random.default_rng(0)`: share 1.0 always returns a game path (200 draws); share 0.75
  over 4000 draws gives a game fraction in [0.72, 0.78]; `other=[]` always game; `game=[]` always other; share 0
  with `game=[]`, `other=["a","b","c"]` returns the same sequence as `["a","b","c"][int(rng.integers(3))]` from an
  identically seeded generator.
- `test_summarize_eval`: rows `[(True, 30, .8), (False, 40, .9), (True, 32, .7)]` -> `(34.0, 31.0, 0.8)`;
  rows without game -> `psnr_game == psnr_all`.

Existing tests keep passing.

## Gates

`C:\Users\santi\3d-engines\hunyuan3d-env\Scripts\python.exe tools/nr/distill/test_train.py` prints OK (orchestrator
runs it). Only train.py and test_train.py. No git commands. Functions short (CRAP < 10).
