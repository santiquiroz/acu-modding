"""Distil the small NR network from the ht teacher: per segment (local) or end to end (e2e)."""
from __future__ import annotations

import argparse
import copy
import math
import sys
import time
from pathlib import Path
from typing import NamedTuple

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import numpy as np
import torch
import torch.nn.functional as F

from tools.nr.distill import payload_codec, segments, trainable
from dlssnr import io as dlssnr_io
from dlssnr.model import NRNet
from dlssnr.plan import build_plan

import dlssnrw1_to_inventory
from nr_pack import MODEL_TOOLS, build_model_pack, write_dlssnrw1

WIDTH = 960
HEIGHT = 540


class Seg(NamedTuple):
    name: str
    trainable: bool
    start: int
    stop: int
    seeds: list[int]
    seed_teacher: dict[int, int]
    last_teacher: int


def parse_args(argv=None):
    parser = argparse.ArgumentParser(description="Distil the small NR network from the ht teacher.")
    parser.add_argument("--ht", required=True)
    parser.add_argument("--init", required=True)
    parser.add_argument("--base", default=None)
    parser.add_argument("--frames", nargs="+", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--mode", choices=("local", "e2e"), required=True)
    parser.add_argument("--steps", type=int, required=True)
    parser.add_argument("--lr", type=float, default=3e-4)
    parser.add_argument("--eval-every", type=int, default=200)
    parser.add_argument("--resume", default=None)
    parser.add_argument("--seed", type=int, default=0)
    parser.add_argument("--rel-weight", type=float, default=0.1)
    parser.add_argument("--low-weight", type=float, default=0.0)
    parser.add_argument("--game-share", type=float, default=0.0)
    # Scores every frame instead of the 1-in-10 holdout: for a fresh test capture with --steps 0.
    parser.add_argument("--eval-all", action="store_true")
    return parser.parse_args(argv)


def list_frames(dirs):
    paths = []
    for directory in dirs:
        paths.extend(sorted(Path(directory).glob("*.png")))
    return sorted(paths)


def split_holdout(paths):
    holdout = [path for index, path in enumerate(paths) if index % 10 == 0]
    return [path for index, path in enumerate(paths) if index % 10 != 0], holdout


def load_frame(path):
    frame = dlssnr_io.load_image(str(path))
    if frame.shape != (HEIGHT, WIDTH, 3):
        raise ValueError(f"{path}: need {WIDTH}x{HEIGHT}, got {frame.shape[1]}x{frame.shape[0]}")
    return frame


def augment(frame, rng):
    if rng.random() < 0.5:
        frame = frame[:, ::-1]
    image = frame.astype(np.float32) / 255.0
    image = image ** rng.uniform(0.8, 1.25)
    luma = image @ np.array([0.2126, 0.7152, 0.0722], dtype=np.float32)
    image = luma[..., None] + rng.uniform(0.8, 1.2) * (image - luma[..., None])
    return np.floor(np.clip(image, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8)


def read_records(path):
    data = Path(path).read_bytes()
    return [(name, bytes(payload)) for name, payload in dlssnrw1_to_inventory.record_payloads(data)]


def init_records(init, base):
    if Path(init).suffix == ".pt":
        if base is None:
            raise ValueError("--base <small.dlssnrw1> is required when --init is a .pt file")
        return read_records(base)
    return read_records(init)


def frozen_keys(base, student_plan, mode):
    frozen = set(trainable.default_frozen(base))
    if mode == "e2e":
        return frozen
    cool = {block for seg in segments.SEGMENTS if not seg.trainable for block in seg.student_blocks}
    layers = {(spec.block, spec.layer) for spec in student_plan if spec.block in cool}
    for block, layer in layers:
        prefix = f"block{block}.layer{layer}."
        frozen.update(key for key in base.tensors if key.startswith(prefix))
    return frozen


def plan_segments(student_net, student_plan, teacher_plan):
    segs = []
    for seg in segments.SEGMENTS:
        start, stop = segments.student_range(student_plan, seg)
        seeds = segments.seed_indices(student_net, start, stop)
        segs.append(Seg(seg.name, seg.trainable, start, stop, seeds,
                        {i: segments.teacher_index(teacher_plan, student_plan[i]) for i in seeds},
                        segments.teacher_index(teacher_plan, student_plan[stop - 1])))
    return segs


def keep_local(segs):
    keep = set()
    for seg in segs:
        if seg.trainable:
            keep.add(seg.last_teacher)
            keep.update(seg.seed_teacher.values())
    return keep


def keep_e2e(segs):
    keep = {segs[-1].stop - 1}
    for seg in segs:
        keep.update(seg.seeds)
        if seg.trainable:
            keep.add(seg.stop - 1)
    return keep


def prune(outputs, keep):
    for index in [index for index in outputs if index not in keep]:
        del outputs[index]


def _elements(value):
    return value if isinstance(value, tuple) else (value,)


def _main(value):
    return value[0] if isinstance(value, tuple) else value


def _crop(tensor):
    return tensor[0, :, :HEIGHT, :WIDTH]


def relative_l1(a, b):
    return (a - b).abs().mean() / (b.abs().mean() + 1e-6)


def lowpass_l1(student, teacher, block=8):
    diff = (student - teacher).unsqueeze(0)
    pooled = F.avg_pool2d(diff, block, ceil_mode=True)
    return pooled.abs().mean()


def paired_loss(student_value, teacher_value):
    student_parts, teacher_parts = _elements(student_value), _elements(teacher_value)
    assert len(student_parts) == len(teacher_parts)
    return sum(relative_l1(s, t) for s, t in zip(student_parts, teacher_parts))


def teacher_outputs(teacher, frame, device, controls, keep):
    image = dlssnr_io.frame_to_tensor(frame, device, "ht")
    mark = time.perf_counter()
    with torch.no_grad():
        outputs = teacher.run(image, controls, capture=True)
    prune(outputs, keep)
    return outputs, time.perf_counter() - mark


def rebuild_student(student, device):
    mark = time.perf_counter()
    net = trainable.build(student, WIDTH, HEIGHT, "small").to(device)
    return net, time.perf_counter() - mark


def local_forward(teacher, student, segs, keep, frame, device, controls):
    teacher_out, teacher_s = teacher_outputs(teacher, frame, device, controls, keep)
    net, build_s = rebuild_student(student, device)
    image = dlssnr_io.frame_to_tensor(frame, device, "small")
    mark = time.perf_counter()
    terms = []
    for seg in [seg for seg in segs if seg.trainable]:
        seeded = {i: teacher_out[seg.seed_teacher[i]] for i in seg.seeds}
        got = trainable.run_range(net, seeded, seg.start, seg.stop, image, controls, True)
        terms.append(paired_loss(got[seg.stop - 1], teacher_out[seg.last_teacher]))
    total = sum(terms)
    return total, [float(term.detach()) for term in terms], build_s, teacher_s, time.perf_counter() - mark


def e2e_forward(teacher, student, segs, keep, teacher_keep, teacher_last, frame, device, controls,
                rel_weight, low_weight):
    teacher_out, teacher_s = teacher_outputs(teacher, frame, device, controls, teacher_keep)
    net, build_s = rebuild_student(student, device)
    image = dlssnr_io.frame_to_tensor(frame, device, "small")
    mark = time.perf_counter()
    outputs: dict[int, object] = {}
    for seg in segs:
        trainable.run_range(net, outputs, seg.start, seg.stop, image, controls, True)
        prune(outputs, keep)
    s = _crop(_main(outputs[segs[-1].stop - 1]))
    t = _crop(_main(teacher_out[teacher_last]))
    out_term = (s - t).abs().mean()
    rel = sum(paired_loss(outputs[seg.stop - 1], teacher_out[seg.last_teacher])
              for seg in segs if seg.trainable)
    low_term = lowpass_l1(s, t)
    total = out_term + rel_weight * rel + low_weight * low_term
    terms = [float(out_term.detach()), float(rel.detach()), float(low_term.detach())]
    return total, terms, build_s, teacher_s, time.perf_counter() - mark


def lr_factor(step, steps):
    return 0.1 + 0.9 * 0.5 * (1.0 + math.cos(math.pi * step / steps))


def all_finite(tensors):
    items = list(tensors)
    if not items:
        return True
    return torch.stack([torch.isfinite(t).all() for t in items]).all().item()


def next_best(best: float, psnr: float) -> float:
    return psnr if math.isfinite(psnr) and psnr > best else best


def snapshot(student, opt, scaler):
    params = {key: value.detach().cpu().clone() for key, value in student.params.items()}
    state = copy.deepcopy(opt.state_dict())
    for entry in state["state"].values():
        for key, value in entry.items():
            if torch.is_tensor(value):
                entry[key] = value.cpu()
    return {"params": params, "opt": state, "scaler": copy.deepcopy(scaler.state_dict())}


def restore(student, opt, scaler, snap):
    with torch.no_grad():
        for key, value in snap["params"].items():
            student.params[key].copy_(value)
    opt.load_state_dict(snap["opt"])
    scaler.load_state_dict(snap["scaler"])


def train_step(total, opt, scaler, params):
    if not math.isfinite(float(total.detach())):
        return "skip_loss", float("nan")
    scaler.scale(total).backward()
    scaler.unscale_(opt)
    norm = torch.nn.utils.clip_grad_norm_(params, 1.0)
    if not math.isfinite(float(norm)):
        scaler.update(scaler.get_scale() / 2)
        return "skip_grad", float(norm)
    scaler.step(opt)
    scaler.update()
    if not all_finite(params):
        return "bad_params", float(norm)
    return "ok", float(norm)


def psnr(a, b):
    mse = ((a.astype(np.float64) - b.astype(np.float64)) ** 2).mean()
    return float("inf") if mse == 0 else 10.0 * math.log10(65025.0 / mse)


def edit_corr(student, teacher, frame):
    a = (student.astype(np.float64) - frame).ravel()
    b = (teacher.astype(np.float64) - frame).ravel()
    if a.std() == 0 or b.std() == 0:
        return 1.0 if (a == b).all() else 0.0
    return float(((a - a.mean()) * (b - b.mean())).mean() / (a.std() * b.std()))


def is_game_frame(path):
    return Path(path).parent.name.startswith("frames-game-")


def pick_frame(rng, game, other, share):
    if share <= 0 or not game or not other:
        pool = game + other
        return pool[int(rng.integers(len(pool)))]
    if rng.random() < share:
        return game[int(rng.integers(len(game)))]
    return other[int(rng.integers(len(other)))]


def summarize_eval(rows):
    psnr_all = sum(row[1] for row in rows) / len(rows)
    corr_all = sum(row[2] for row in rows) / len(rows)
    game = [row[1] for row in rows if row[0]]
    psnr_game = sum(game) / len(game) if game else psnr_all
    return (psnr_all, psnr_game, corr_all)


def evaluate_rows(student, teacher, holdout, device, controls):
    net, _ = rebuild_student(student, device)
    rows = []
    mark = time.perf_counter()
    for path in holdout:
        frame = load_frame(path)
        with torch.no_grad():
            want = teacher.run(dlssnr_io.frame_to_tensor(frame, device, "ht"), controls)
        want_frame = dlssnr_io.tensor_to_frame(_main(want[len(teacher.plan) - 1]), WIDTH, HEIGHT)
        with torch.no_grad():
            out = trainable.forward_float(net, dlssnr_io.frame_to_tensor(frame, device, "small"),
                                          controls, checkpoint=False)
        got_frame = dlssnr_io.tensor_to_frame(out[None], WIDTH, HEIGHT)
        rows.append((is_game_frame(path), psnr(got_frame, want_frame),
                     edit_corr(got_frame, want_frame, frame)))
    return rows, time.perf_counter() - mark


def evaluate(student, teacher, holdout, device, controls):
    rows, secs = evaluate_rows(student, teacher, holdout, device, controls)
    psnr_all, _, corr_all = summarize_eval(rows)
    return psnr_all, corr_all, secs


def export_student(out, student, sizes):
    records = payload_codec.pack_weights(student.export(), sizes)
    small_w1 = out / "small.dlssnrw1"
    write_dlssnrw1(records, small_w1)
    build_model_pack(small_w1, out / "work", MODEL_TOOLS / "descriptor-small.json",
                     "block30.layer0.layer", MODEL_TOOLS / "model-files-small.txt",
                     out / "dlssnr-small.bin")


def save_checkpoint(path, student, opt, scaler, step, best, lr_scale=1.0):
    torch.save({"params": {key: value.detach().cpu() for key, value in student.params.items()},
                "opt": opt.state_dict(), "scaler": scaler.state_dict(),
                "step": step, "best": best, "lr_scale": lr_scale}, path)


def load_params(student, ckpt):
    saved = ckpt["params"]
    assert set(saved) == set(student.params), "checkpoint parameters do not match this network"
    with torch.no_grad():
        for safe, value in saved.items():
            student.params[safe].copy_(value)


def load_init_params(student, ckpt):
    saved = ckpt["params"]
    assert saved and set(saved) <= set(student.params), "checkpoint has parameters this network does not have"
    with torch.no_grad():
        for key, value in saved.items():
            student.params[key].copy_(value)


def load_checkpoint(student, opt, scaler, path):
    ckpt = torch.load(path, map_location="cpu")
    load_params(student, ckpt)
    opt.load_state_dict(ckpt["opt"])
    scaler.load_state_dict(ckpt["scaler"])
    return int(ckpt["step"]), float(ckpt["best"]), float(ckpt.get("lr_scale", 1.0))


def start_csv(path, columns, appending):
    if appending and path.exists():
        return
    path.write_text(",".join(columns) + "\n")


def log_row(path, done, loss_value, terms, lr, grad_norm, skipped, rollbacks, scale,
            build_s, teacher_s, student_s):
    line = ",".join([str(done), f"{loss_value:.6f}", *(f"{term:.6f}" for term in terms), f"{lr:.3e}",
                     f"{grad_norm:.6f}", str(skipped), str(rollbacks), f"{scale:.0f}", f"{build_s:.3f}",
                     f"{teacher_s:.3f}", f"{student_s:.3f}"])
    with path.open("a") as handle:
        handle.write(line + "\n")
    print(line, flush=True)


def eval_and_save(out, student, teacher, holdout, device, controls, opt, scaler, done, best,
                  sizes, lr_scale=1.0):
    rows, secs = evaluate_rows(student, teacher, holdout, device, controls)
    psnr_mean, psnr_game, corr_mean = summarize_eval(rows)
    with (out / "eval.csv").open("a") as handle:
        handle.write(f"{done},{psnr_mean:.3f},{psnr_game:.3f},{corr_mean:.6f},{secs:.1f}\n")
    print(f"eval {done}: psnr={psnr_mean:.3f} psnr_game={psnr_game:.3f} "
          f"edit_corr={corr_mean:.6f} secs={secs:.1f}", flush=True)
    finite = all_finite(student.params.values())
    new_best = next_best(best, psnr_game) if finite else best
    save_checkpoint(out / "last.pt", student, opt, scaler, done, new_best, lr_scale)
    if new_best != best:
        save_checkpoint(out / "best.pt", student, opt, scaler, done, new_best, lr_scale)
        export_student(out, student, sizes)
    if not finite:
        print(f"step {done}: non-finite parameters, best.pt and export left untouched", flush=True)
    return new_best


def stop_requested(out) -> bool:
    return (Path(out) / "stop").exists()


def run(args):
    trainable.enable_training()
    device = torch.device("cuda")
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    (out / "stop").unlink(missing_ok=True)
    train_paths, holdout_paths = split_holdout(list_frames(args.frames))
    if args.eval_all:
        holdout_paths = list_frames(args.frames)
    assert train_paths, "no training frames"
    assert args.eval_every >= 1, "--eval-every must be at least 1"
    assert args.rel_weight >= 0, "--rel-weight must be >= 0"
    assert args.low_weight >= 0, "--low-weight must be >= 0"
    assert 0 <= args.game_share <= 1, "--game-share must be in [0, 1]"
    game_train = [p for p in train_paths if is_game_frame(p)]
    other_train = [p for p in train_paths if not is_game_frame(p)]
    if args.game_share <= 0:
        game_train = []
        other_train = train_paths
    base_records = init_records(args.init, args.base)
    sizes = [(name, len(payload)) for name, payload in base_records]
    base = payload_codec.unpack_payloads(base_records)
    teacher = NRNet(payload_codec.unpack_payloads(read_records(args.ht)), WIDTH, HEIGHT).to(device)
    teacher.eval()
    student_plan = build_plan(WIDTH, HEIGHT, "small")
    teacher_plan = build_plan(WIDTH, HEIGHT, "ht")
    student = trainable.TrainableWeights(base, frozen_keys(base, student_plan, args.mode))
    probe = trainable.build(student, WIDTH, HEIGHT, "small")
    segs = plan_segments(probe, student_plan, teacher_plan)
    params = list(student.params.values())
    assert params, "no trainable parameters"
    opt = torch.optim.Adam(params, lr=args.lr, betas=(0.9, 0.99))
    scaler = torch.amp.GradScaler("cpu", init_scale=trainable.LOSS_SCALE, growth_interval=200)
    completed, best, lr_scale = 0, float("-inf"), 1.0
    if args.resume is None and Path(args.init).suffix == ".pt":
        load_init_params(student, torch.load(args.init, map_location="cpu"))
    if args.resume is not None:
        completed, best, lr_scale = load_checkpoint(student, opt, scaler, args.resume)
    good = snapshot(student, opt, scaler)
    if args.mode == "local":
        keep = keep_local(segs)
        columns = ["step", "loss", *(seg.name for seg in segs if seg.trainable),
                   "lr", "grad_norm", "skipped", "rollbacks", "scale", "build_s", "teacher_s",
                   "student_s"]

        def forward_fn(frame):
            return local_forward(teacher, student, segs, keep, frame, device, controls)
    else:
        teacher_last = len(teacher_plan) - 1
        keep = keep_e2e(segs)
        teacher_keep = {teacher_last} | {seg.last_teacher for seg in segs if seg.trainable}
        columns = ["step", "loss", "out_l1", "seg_rel", "low_l1", "lr", "grad_norm", "skipped",
                   "rollbacks", "scale", "build_s", "teacher_s", "student_s"]

        def forward_fn(frame):
            return e2e_forward(teacher, student, segs, keep, teacher_keep, teacher_last,
                               frame, device, controls, args.rel_weight, args.low_weight)
    start_csv(out / "train.csv", columns, args.resume is not None)
    start_csv(out / "eval.csv", ["step", "psnr", "psnr_game", "edit_corr", "secs"],
              args.resume is not None)
    print(",".join(columns), flush=True)
    rng = np.random.default_rng([args.seed, completed])
    torch.manual_seed(args.seed + completed)
    controls = dlssnr_io.Controls()
    last_eval = -1
    skipped, rollbacks, bad_streak = 0, 0, 0
    try:
        for step in range(completed, args.steps):
            lr = args.lr * lr_factor(step, args.steps) * lr_scale
            opt.param_groups[0]["lr"] = lr
            frame = augment(load_frame(pick_frame(rng, game_train, other_train,
                                                         args.game_share)), rng)
            opt.zero_grad()
            total, terms, build_s, teacher_s, forward_s = forward_fn(frame)
            loss_value = float(total.detach())
            mark = time.perf_counter()
            status, grad_norm = train_step(total, opt, scaler, params)
            backward_s = time.perf_counter() - mark
            completed = step + 1
            if status == "bad_params":
                restore(student, opt, scaler, good)
                lr_scale *= 0.5
                rollbacks += 1
                bad_streak += 1
                print(f"rollback at step {completed}: parameters went non-finite, lr scale now {lr_scale}",
                      flush=True)
                if bad_streak >= 3:
                    raise RuntimeError("training diverged 3 times in a row")
            elif status != "ok":
                skipped += 1
            if completed % 50 == 0 and status == "ok":
                good = snapshot(student, opt, scaler)
                bad_streak = 0
            if completed % 10 == 0:
                log_row(out / "train.csv", completed, loss_value, terms, lr, grad_norm, skipped,
                        rollbacks, scaler.get_scale(), build_s, teacher_s, forward_s + backward_s)
                skipped, rollbacks = 0, 0
            if completed % args.eval_every == 0:
                best = eval_and_save(out, student, teacher, holdout_paths, device, controls, opt,
                                     scaler, completed, best, sizes, lr_scale)
                last_eval = completed
            if stop_requested(out):
                save_checkpoint(out / "last.pt", student, opt, scaler, completed, best, lr_scale)
                (out / "stop").unlink(missing_ok=True)
                print(f"stopped on request at step {completed}", flush=True)
                return
    except (KeyboardInterrupt, Exception):
        save_checkpoint(out / "last.pt", student, opt, scaler, completed, best, lr_scale)
        raise
    if last_eval != args.steps:
        eval_and_save(out, student, teacher, holdout_paths, device, controls, opt, scaler,
                      args.steps, best, sizes, lr_scale)


def main(argv=None):
    run(parse_args(argv))


if __name__ == "__main__":
    main()
