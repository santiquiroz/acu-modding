# Contract: configurable weight of the intermediate-feature term in e2e (tools/nr/distill/train.py)

## Why

`e2e_forward` returns `total = out_term + 0.1 * rel`. In run2/run3 `out_term` (L1 of the final output against the
teacher) is about 0.008 while `0.1 * rel` (relative L1 of every trainable segment's output against the matching ht
activation) is about 0.40, so 98 % of the loss is intermediate-feature matching. The small network cannot reproduce
ht's internal activations exactly, and held-out PSNR (measured on the final output only) has plateaued near 38 dB.
The weight must be an argument so a run can make the output term dominate.

## What

1. `parse_args`: `parser.add_argument("--rel-weight", type=float, default=0.1)`. Assert `>= 0` in `run`
   (message `"--rel-weight must be >= 0"`).
2. `e2e_forward(..., rel_weight)`: new trailing parameter; `total = out_term + rel_weight * rel`. Nothing else in
   the function changes (the logged terms stay `[out_term, rel]`).
3. `run`: pass `args.rel_weight` through the e2e `forward_fn` closure. Local mode is unchanged.

## Tests (test_train.py, CPU, add to `__main__`)

- `test_rel_weight_arg`: `parse_args([...minimal required args...])` gives `rel_weight == 0.1`; with
  `--rel-weight 0.001` gives `0.001`.

Existing tests keep passing.

## Gates

`C:\Users\santi\3d-engines\hunyuan3d-env\Scripts\python.exe tools/nr/distill/test_train.py` prints OK (orchestrator
runs it). Only train.py and test_train.py change. No git commands.
