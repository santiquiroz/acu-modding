# Contract: low-frequency loss term (tools/nr/distill/train.py)

## Why

After run8 the student sits at 34.4 dB against the teacher on held-out game frames and adding frames buys only
+0.3 to +0.5 dB per 400. The plan notes that most of the remaining error is low frequency (8x8 blocks), and frame
`172332/game_0047` stays at 23.8 dB because the teacher darkens it and the student does not follow: a regional
brightness error. The e2e loss is a per-pixel L1, which weighs that slow error the same as fine detail. A term on the
block-averaged difference pushes the student to match the teacher's regional brightness and colour.

## What (only train.py and test_train.py)

1. New pure function in train.py, next to `relative_l1`:

   ```python
   def lowpass_l1(student, teacher, block=8):
   ```

   - `student` and `teacher` are tensors shaped `[C, H, W]` (what `_crop` returns).
   - `diff = (student - teacher).unsqueeze(0)`; `pooled = torch.nn.functional.avg_pool2d(diff, block,
     ceil_mode=True)`; return `pooled.abs().mean()`.
   - Import `torch.nn.functional as F` at the top if it is not imported yet.

2. New argument `--low-weight` (float, default 0.0, assert `>= 0` in `run` next to the rel-weight assert, message
   `"--low-weight must be >= 0"`).

3. `e2e_forward` gets a new last parameter `low_weight` and:
   - computes the cropped student and teacher outputs once (the two `_crop(_main(...))` expressions already used for
     `out_term`), then `out_term = (s - t).abs().mean()` as today and `low_term = lowpass_l1(s, t)`;
   - `total = out_term + rel_weight * rel + low_weight * low_term`;
   - `terms = [out_l1, seg_rel, low_l1]` (append `float(low_term.detach())`).
   The low term is always computed and logged, also when the weight is 0, so runs are comparable.

4. In `run`, the e2e `columns` list gets `"low_l1"` right after `"seg_rel"`, and `forward_fn` passes
   `args.low_weight`. Local mode is unchanged.

## Tests (test_train.py, plain asserts, CPU only, add to `__main__` with a print like the others)

- `test_lowpass_l1`:
  - a constant difference of 0.25 over a `[3, 16, 16]` tensor -> `lowpass_l1` is 0.25 (within 1e-6), the same as the
    plain L1;
  - a 1-pixel checkerboard difference of +-1 over `[3, 16, 16]` -> `lowpass_l1` is 0 (within 1e-6) while the plain L1
    is 1;
  - a `[3, 12, 20]` tensor (sizes not multiple of 8) with a constant difference of -0.5 -> 0.5 (ceil_mode keeps the
    border blocks; avg_pool2d with ceil_mode averages only the valid pixels).
- `test_low_weight_arg`: default 0.0; `--low-weight 2` parses to 2.0 (build `base` args the same way
  `test_rel_weight_arg` does).

## Constraints

- No other files. No git commands. Functions short and flat. No documentation comments.
- Existing tests keep passing: `C:\Users\santi\3d-engines\hunyuan3d-env\Scripts\python.exe
  tools/nr/distill/test_train.py` prints `OK` as its last line.
