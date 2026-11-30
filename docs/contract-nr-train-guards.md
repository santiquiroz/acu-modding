# Contract: NaN guards, honest best checkpoint and resume RNG (tools/nr/distill/train.py)

## Why

Run1 (local mode, lr 3e-4) diverged at about step 225: every student parameter and every Adam state became NaN,
the loss stayed NaN for 170 steps, and the run kept going. The step-400 eval (4.8 dB) then overwrote `best.pt`
(29.96 dB at step 200) because `last.pt` stores the `best` value from *before* the eval that set it: resuming from
that `last.pt` restarts with `best = -inf`. The export of the NaN weights then crashed (`TypeError: must be real
number, not NoneType` inside `unpack_swin_family.py`). Resuming also replays the same frame sequence because the
RNG is reseeded with `--seed` alone.

## What

All changes in `tools/nr/distill/train.py`, tests in `tools/nr/distill/test_train.py`. No other files.

1. Pure helpers (module level, no hidden state):
   - `def all_finite(tensors) -> bool`: True when every element of every tensor is finite. One host sync:
     `torch.stack([torch.isfinite(t).all() for t in tensors]).all().item()`. Empty list -> True.
   - `def next_best(best: float, psnr: float) -> float`: returns `psnr` when `math.isfinite(psnr) and psnr > best`,
     else `best`.
   - `def snapshot(student, opt, scaler) -> dict`: CPU copies (`detach().cpu().clone()`) of `student.params`,
     `copy.deepcopy` of `opt.state_dict()` with its tensors moved to CPU, and `scaler.state_dict()`.
   - `def restore(student, opt, scaler, snap) -> None`: copies the params back in place (`param.copy_`),
     `opt.load_state_dict(snap["opt"])`, `scaler.load_state_dict(snap["scaler"])`.
2. `def train_step(total, opt, scaler, params) -> tuple[str, float]`: one optimizer step for an already computed loss.
   Returns `(status, grad_norm)`:
   - loss not finite -> do not call backward; `return "skip_loss", nan`.
   - otherwise `scaler.scale(total).backward()`, `scaler.unscale_(opt)`,
     `norm = torch.nn.utils.clip_grad_norm_(params, 1.0)`.
   - `norm` not finite -> do not call `scaler.step`; call `scaler.update(scaler.get_scale() / 2)`;
     `return "skip_grad", float(norm)`.
   - otherwise `scaler.step(opt)`, `scaler.update()`.
   - after the step, `not all_finite(params)` -> `return "bad_params", float(norm)`; else `return "ok", float(norm)`.
   `opt.zero_grad()` stays in the caller, before the forward.
3. Training loop in `run`:
   - Keep `good = snapshot(...)` taken right after setup/resume and refreshed every 50 completed steps (only when the
     last step status was `"ok"`).
   - Add `lr_scale` (float, starts 1.0, saved in checkpoints as `"lr_scale"`, loaded with default 1.0 when absent).
     `lr = args.lr * lr_factor(step, args.steps) * lr_scale`.
   - Status `"bad_params"`: `restore(student, opt, scaler, good)`, `lr_scale *= 0.5`, print one line
     `rollback at step {completed}: parameters went non-finite, lr scale now {lr_scale}`. If this happens 3 times
     without a successful snapshot refresh in between, raise `RuntimeError("training diverged 3 times in a row")`.
   - Count `skip_loss`, `skip_grad` and `rollbacks` since the last log row; `train.csv` gains columns
     `grad_norm` (of the step logged), `skipped` (skip_loss + skip_grad since last row) and `rollbacks`, placed right
     after `lr`. When the logged step's loss is not finite, still write the row.
   - `completed` advances on every status (a skipped step consumes its frame).
   - RNG: `rng = np.random.default_rng([args.seed, completed])` after resume, and
     `torch.manual_seed(args.seed + completed)`, so a resumed run does not replay the frames already seen.
4. `eval_and_save`:
   - `new_best = next_best(best, psnr_mean)`; save `last.pt` with `new_best` (not the old value); only when
     `new_best != best` save `best.pt` and export.
   - Never export when `not all_finite(student.params.values())` (print one line and skip).
   - Return `new_best`.
5. `save_checkpoint` / `load_checkpoint`: add `lr_scale` (see 3). `load_checkpoint` returns
   `(step, best, lr_scale)`.

## Tests (test_train.py, plain asserts, CPU only, add to `__main__`)

- `test_next_best`: (-inf, 29.9) -> 29.9; (29.9, 4.8) -> 29.9; (29.9, nan) -> 29.9; (29.9, inf) -> 29.9;
  (29.9, 30.1) -> 30.1.
- `test_train_step_guards` with a toy `torch.nn.Parameter(torch.ones(8))`, `torch.optim.Adam`, and
  `torch.amp.GradScaler("cpu", init_scale=2.0**10, growth_interval=200)`:
  - NaN loss (`(p * float("nan")).sum()`): status `"skip_loss"`, param unchanged, `p.grad` is None.
  - finite loss with infinite gradients (a fresh param with
    `p.register_hook(lambda g: torch.full_like(g, float("inf")))`, loss `(p ** 2).sum()`): status `"skip_grad"`,
    param unchanged, `scaler.get_scale()` lower than before.
  - normal loss `(p ** 2).sum()`: status `"ok"`, param changed, grad norm finite.
- `test_snapshot_restore`: toy param + Adam after one step; snapshot; another step; restore; param and
  `opt.state_dict()["state"][0]["exp_avg"]` equal the snapshot values.
- Existing tests keep passing: `python tools/nr/distill/test_train.py` prints `OK`.

## Gates

- `C:\Users\santi\3d-engines\hunyuan3d-env\Scripts\python.exe tools/nr/distill/test_train.py` prints OK
  (orchestrator runs it if the sandbox cannot).
- Functions short and single-purpose (CRAP < 10); no new dependencies; no git commands.
