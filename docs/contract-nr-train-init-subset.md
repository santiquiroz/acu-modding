# Contract: e2e can start from a local-mode checkpoint (tools/nr/distill/train.py)

## Why

`run-train` chains local mode then e2e with `--init local/best.pt --base small.dlssnrw1`. Local mode freezes the
blocks of the non-trainable segments, so its checkpoint holds only a subset of the parameters e2e trains. The
`.pt` init path calls `load_params`, which asserts the key sets are equal, and e2e dies at start with
`AssertionError: checkpoint parameters do not match this network` (run2, 2026-11-30).

## What

1. `train.py`: add `def load_init_params(student, ckpt)`:
   - `saved = ckpt["params"]`; assert `saved` is non-empty and `set(saved) <= set(student.params)`
     (message: `"checkpoint has parameters this network does not have"`).
   - copy each saved tensor into `student.params[key]` under `torch.no_grad()`; parameters absent from the
     checkpoint keep the values decoded from `--base`.
2. In `run`, the `.pt` init branch (`args.resume is None and Path(args.init).suffix == ".pt"`) calls
   `load_init_params` instead of `load_params`. Resume keeps the strict `load_params`.
3. `test_train.py`, `test_init_subset` (CPU, toy object with `params = {"a": Parameter(zeros(3)),
   "b": Parameter(zeros(2))}`), added to `__main__`:
   - ckpt `{"params": {"a": ones(3)}}` -> `a` becomes ones, `b` stays zeros.
   - ckpt with an extra key `"c"` -> AssertionError.
   - ckpt `{"params": {}}` -> AssertionError.

## Gates

`C:\Users\santi\3d-engines\hunyuan3d-env\Scripts\python.exe tools/nr/distill/test_train.py` prints OK
(orchestrator runs it). Only train.py and test_train.py change. No git commands.
