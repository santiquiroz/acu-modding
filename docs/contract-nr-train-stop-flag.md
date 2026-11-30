# Contract: stop training on request without losing steps (tools/nr/distill/train.py)

## Why

The orchestrator pauses training for in-game jobs by killing the Python process (`Stop-Process -Force`, which is
`TerminateProcess` on Windows: no exception, no checkpoint). `last.pt` is only written at each eval (every 200 steps,
about 15 minutes), so every pause loses up to 200 steps; today run6 restarted from scratch three times.

## What

In `tools/nr/distill/train.py`:

1. Pure helper `stop_requested(out) -> bool`: `(Path(out) / "stop").exists()`.
2. In the training loop, at the end of each iteration (after the eval block), when `stop_requested(out)`:
   `save_checkpoint(out / "last.pt", student, opt, scaler, completed, best, lr_scale)`, delete the `stop` file
   (`missing_ok=True`), print `stopped on request at step {completed}` (flush), and return from the training function
   without the final evaluation.
3. At start of `run` (before the loop), delete a stale `out / "stop"` (`missing_ok=True`) so an old request cannot end
   a fresh run.

## Tests (test_train.py, CPU, add to `__main__`)

- `test_stop_requested`: a temp dir without `stop` -> False; after creating `stop` -> True.

Existing tests keep passing.

## Gates

`C:\Users\santi\3d-engines\hunyuan3d-env\Scripts\python.exe tools/nr/distill/test_train.py` prints OK (orchestrator
runs it). Only train.py and test_train.py. No git commands.
