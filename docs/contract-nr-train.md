# Contract: train the small network by segment-wise distillation, then end to end

Plan: `docs/nr-distill-plan.md`. Builds on `tools/nr/distill/trainable.py` (contract `docs/contract-nr-trainable.md`:
`enable_training`, `TrainableWeights`, `build`, `forward_float`), `tools/nr/distill/payload_codec.py`
(`unpack_payloads`, `pack_weights`), `tools/nr/nr_pack.py` (`write_dlssnrw1`, `build_model_pack`, `MODEL_TOOLS`),
`tools/nr/small_from_ht.py` (`SMALL_FROM_HT`), `tools/nr/dlssnrw1_to_inventory.py` (`record_payloads`), and the
vendored `dlssnr` (`plan.build_plan`, `model.NRNet` with `skip_source`, `io.frame_to_tensor`, `io.Controls`).

Why segments: removing the middle encoder layers of the big network collapses its output (measured), so the small
network cannot be fixed by output loss alone. Each group of small layers instead learns to reproduce the big
network's activation at the same boundary, given the big network's activations as inputs (teacher forcing). The
teacher runs online, so any augmentation of the input frame is valid.

## 1. `trainable.py`: `run_range`

Refactor `forward_float` onto `run_range(net, outputs: dict[int, object], start: int, stop: int, image, controls,
checkpoint: bool) -> dict[int, object]`: runs plan layers `start..stop-1` exactly as `NRNet.run` does (same skip
sources and argument passing per kind), reading earlier results from `outputs` (which the caller may seed) and adding
its own; frees nothing a later caller might need when `stop < len(plan)` (free only inside `forward_float`'s full
run). `forward_float` = `run_range(net, {}, 0, len(plan), ...)` + the crop. Keep the existing tests passing.

## 2. `tools/nr/distill/segments.py` (pure)

- `SEGMENTS`: ordered list of `Segment(name, student_blocks: tuple[int, ...], teacher_blocks: tuple[int, ...],
  trainable: bool)`:
  `pre (0,)/(0,) False; enc1 (1,2)/(1..4) True; enc2 (3,4)/(5..8) True; enc3 (5,6)/(9..14) True;
  enc4 (7,8)/(15..22) True; split_enc (9,10)/(23..30) True; vit (11..18)/(31..38) False; dec_in (19,)/(39,) False;
  split_dec (20,21)/(40..47) True; dec4 (22,23)/(48..55) True; dec3 (24,25)/(56..61) True; dec2 (26,27)/(62..65) True;
  dec1 (28,29)/(66..69) True; post (30,)/(70,) False`.
- `teacher_index(teacher_plan, student_spec) -> int`: the teacher plan index of layer
  `(SMALL_FROM_HT[student_spec.block], student_spec.layer)`.
- `student_range(student_plan, segment) -> (start, stop)`: plan indices covering the segment's blocks.
- `seed_indices(net, start, stop) -> list[int]`: student indices outside `[start, stop)` read by layers inside it
  (the previous layer of `start` and every `skip_source` outside the range).
- Tests: the segments cover every small block exactly once and every ht block exactly once; for every seed index and
  every segment's last index, `student_plan[i].kind == teacher_plan[teacher_index(...)].kind` and the channel counts
  match.

## 3. `tools/nr/distill/train.py`

CLI: `train.py --ht <ht DLSSNRW1> --init <small DLSSNRW1 or best.pt> --frames DIR [DIR ...] --out DIR
--mode local|e2e --steps N [--lr 3e-4] [--eval-every 200] [--resume last.pt] [--seed 0]`.

- Device: `cuda` (ROCm); `enable_training()` first. Keep every `Weights`/`TrainableWeights` tensor and parameter on
  the CPU (`SplitFfwd` decodes raw bytes through numpy): build each network on the CPU, then `.to(device)`; the
  gradient flows back through `.to()` to the CPU parameters (measured: 275/275 parameters get a gradient).
- Loss scaling is mandatory: the reference arithmetic keeps float16 tensors in the graph and unscaled gradients
  underflow to zero. Use `torch.amp.GradScaler("cpu", init_scale=trainable.LOSS_SCALE, growth_interval=200)`
  (the parameters live on the CPU): `scaler.scale(loss).backward()`, `scaler.unscale_(opt)`, clip, `scaler.step`,
  `scaler.update()`. Log the scale in `train.csv`; save and restore the scaler state in `last.pt`. Teacher: plain `NRNet(unpack_payloads(ht records), 960, 540)`
  built once, `.eval()`, all runs under `torch.no_grad()`.
- Student: `TrainableWeights(unpack_payloads(init records))` (or from `best.pt`: base from `--init`'s companion
  `small.dlssnrw1` given by `--base`, then load the saved parameters). In `local` mode only parameters of layers in
  trainable segments get gradients (freeze the rest by passing their keys in `frozen`); in `e2e` mode everything
  that is not frozen by `default_frozen` trains.
- Frames: every `*.png` of the `--frames` dirs (960x540 RGB; today `frames-old` with 432 dev frames and
  `frames-game-*` captured in game). Holdout = files whose index in the sorted list is a
  multiple of 10. Augmentation per step on the uint8 frame: horizontal flip (p 0.5), exposure as an sRGB gamma in
  [0.8, 1.25], saturation scale in [0.8, 1.2] (blend with the luma); clip and round to uint8.
- `local` step: teacher `outputs = NRNet.run(image, controls, capture=True)` (keep only the indices needed);
  rebuild the student with `build`; for every trainable segment: seed student outputs from the teacher
  (`seed_indices` -> `teacher_index`), `run_range` over the segment with checkpointing, loss = relative L1 between the
  segment's last student output and the teacher output at `teacher_index` (for tuple outputs, every element:
  `mean|s - t| / (mean|t| + 1e-6)`); total = sum. Adam (betas 0.9, 0.99), cosine decay to 10 % of `--lr`, gradient
  norm clip 1.0.
- `e2e` step: student `forward_float` on the full plan; loss = L1 to the teacher's float output (same crop) plus
  0.1 x the relative L1 of the student's own outputs at the trainable segments' last indices against the teacher's.
- Eval every `--eval-every` steps and at the end, on the holdout frames (no augmentation): student output rounded as
  `io.tensor_to_frame` vs teacher output (uint8): mean PSNR and mean correlation of the edits (output - input).
  Append to `<out>/eval.csv` (`step,psnr,edit_corr,secs`). Save `<out>/last.pt` (parameters, optimizer, step) every
  eval; when PSNR improves save `<out>/best.pt` and export it: `TrainableWeights.export()` ->
  `pack_weights(weights, [(name, len(payload)) for the init records])` -> `write_dlssnrw1(<out>/small.dlssnrw1)` ->
  `build_model_pack(..., MODEL_TOOLS/"descriptor-small.json", "block30.layer0.layer",
  MODEL_TOOLS/"model-files-small.txt", <out>/dlssnr-small.bin)`.
- Log `<out>/train.csv` every 10 steps: `step,loss,<one column per segment or e2e terms>,lr,scale,build_s,
  teacher_s,student_s`, and print the same line. Measured costs at 960x540: teacher forward 0.72 s; student build
  0.4 s, forward 0.6 s, backward 1.3 s with checkpointing (5 GiB).
- Ctrl+C or an exception: save `last.pt` before exiting.

## 4. Tests: `tools/nr/distill/test_train.py` (plain asserts, prints OK; no real weights, small synthetic frames)

- `segments.py` tests above.
- `run_range` over consecutive ranges with outputs carried over equals one `run_range` over the whole plan.
- Teacher forcing check with identical weights: when the student's segment weights are copied from the teacher's
  layers 1:1 (use a synthetic ht-shaped `Weights` and build the "small" student from the same layer records via
  `SMALL_FROM_HT`), each segment whose student and teacher blocks are the same (`pre`, `vit`, `dec_in`, `post`)
  reproduces the teacher's output exactly.
- Export: `pack_weights(TrainableWeights(base).export(), sizes)` equals the init records byte for byte.

## Not allowed

No edits under `third_party/`. Do not run git, builds, installs or the training. Only the files named above.
