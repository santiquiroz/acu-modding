"""Tests for segments.py, run_range and the train/export round trip. Plain asserts, prints OK. Synthetic weights, 320x320 frames, CPU only."""
import math
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

import numpy as np
import torch

from tools.nr.distill import payload_codec, segments, trainable
from tools.nr.distill.train import is_game_frame, load_init_params, lowpass_l1, next_best, parse_args, pick_frame, restore, snapshot, stop_requested, summarize_eval, train_step
from tools.nr.small_from_ht import SMALL_FROM_HT
from dlssnr import extract
from dlssnr import io as dlssnr_io
from dlssnr.model import NRNet
from dlssnr.plan import build_plan

WIDTH = HEIGHT = 320
IDENTICAL = {"pre", "vit", "dec_in", "post"}


def _e4m3_codes(generator, count, std):
    values = torch.randn(count, generator=generator) * std
    return values.to(torch.float8_e4m3fn).view(torch.uint8).numpy().copy()


def _layout_for(spec):
    split = {
        "SplitFfwd": "CCSplitSwin16HFfwd",
        "SplitFfwdProj": "CCSplitSwin16HFfwdProj",
        "SplitProj": "CCSplitSwin16HFfwdProj",
        "SplitProjPool": "CCSplitSwin16HFfwdProj",
        "SplitQKVAttn": "CCSplitSwin16HQKVAttn",
        "SplitFinalHead": "CCSplitSwin16HFinalHead",
        "DecInputUpsample": "CCDecInputUpsample",
    }
    vit_kinds = {
        "VitFfnExpand": "CCVit1DFfnExpand",
        "VitFfnContract": "CCVit1DFfnContract",
        "VitQKV": "CCVit1DQKV",
        "VitProjection": "CCVit1DProjection",
    }
    if spec.kind == "PreBlock":
        return extract._pre_block_layout()
    if spec.kind == "PostBlock":
        return extract._post_block_layout()
    if spec.kind.startswith("Swin"):
        return extract._swin_layout(spec.channels, spec.c_in, spec.c_out)
    if spec.kind in split:
        return extract._split_layouts()[split[spec.kind]]
    if spec.kind in vit_kinds:
        return extract._vit_layouts()[vit_kinds[spec.kind]]
    if spec.kind == "VitAttention":
        return None
    raise AssertionError(f"unknown kind {spec.kind}")


def _part_bytes(rng_np, rng_torch, part, spec_kind):
    size = part.stop - part.start
    if part.kind == "e4m3":
        rows, cols = part.shape
        return _e4m3_codes(rng_torch, rows * cols, (2.0 / (rows + cols)) ** 0.5)
    if part.kind == "qkv3":
        return _e4m3_codes(rng_torch, size, (2.0 / 2048) ** 0.5)
    if part.name in ("scalars_b", "header") or (part.name == "tail" and spec_kind == "SplitQKVAttn"):
        return rng_np.normal(0, 0.5, size // 4).astype(np.float32).view(np.uint8)
    if part.name in ("tail", "scale"):
        return rng_np.integers(0, 256, size).astype(np.uint8)
    if part.name == "out_project":
        std = 0.02
    elif part.name == "attn_pos_bias":
        std = 0.5
    else:
        std = 0.3
    return rng_np.normal(0, std, size // 2).astype(np.float16).view(np.uint8)


def _synthetic_records(network):
    rng_np = np.random.default_rng(0)
    rng_torch = torch.Generator().manual_seed(0)
    records = []
    for spec in build_plan(WIDTH, HEIGHT, network):
        layout = _layout_for(spec)
        if layout is None:
            payload = rng_np.integers(0, 256, 2).astype(np.uint8)
        else:
            assert layout.size in extract.LAYOUTS, (spec.kind, layout.size)
            payload = np.zeros(layout.size, dtype=np.uint8)
            for part in layout.parts:
                payload[part.start : part.stop] = _part_bytes(rng_np, rng_torch, part, spec.kind)
        records.append((f"block{spec.block}.layer{spec.layer}.layer", payload.tobytes()))
    return records


def _synthetic_weights(network):
    return payload_codec.unpack_payloads(_synthetic_records(network))


def _frame():
    return np.random.default_rng(1).integers(0, 256, (HEIGHT, WIDTH, 3)).astype(np.uint8)


def _parts(value):
    return value if isinstance(value, tuple) else (value,)


def _assert_same(got, want, where):
    ours, theirs = _parts(got), _parts(want)
    assert len(ours) == len(theirs), where
    for a, b in zip(ours, theirs):
        assert torch.equal(a, b), where


def _assert_same_shape(got, want, where):
    ours, theirs = _parts(got), _parts(want)
    assert len(ours) == len(theirs), where
    for a, b in zip(ours, theirs):
        assert a.shape == b.shape, (where, a.shape, b.shape)


def test_segments_cover():
    small = [block for seg in segments.SEGMENTS for block in seg.student_blocks]
    assert small == list(range(31))
    ht = [block for seg in segments.SEGMENTS for block in seg.teacher_blocks]
    assert ht == list(range(71))


def test_segments_match():
    student_plan = build_plan(WIDTH, HEIGHT, "small")
    teacher_plan = build_plan(WIDTH, HEIGHT, "ht")
    net = NRNet(_synthetic_weights("small"), WIDTH, HEIGHT, network="small")
    for seg in segments.SEGMENTS:
        start, stop = segments.student_range(student_plan, seg)
        for i in segments.seed_indices(net, start, stop) + [stop - 1]:
            student_spec = student_plan[i]
            teacher_spec = teacher_plan[segments.teacher_index(teacher_plan, student_spec)]
            assert teacher_spec.kind == student_spec.kind, (seg.name, i)
            assert (teacher_spec.channels, teacher_spec.c_in, teacher_spec.c_out) == (
                student_spec.channels,
                student_spec.c_in,
                student_spec.c_out,
            ), (seg.name, i)


def test_run_range_split():
    trainable.enable_training()
    student = trainable.TrainableWeights(_synthetic_weights("small"))
    net = trainable.build(student, WIDTH, HEIGHT, "small")
    image = dlssnr_io.frame_to_tensor(_frame(), "cpu", "small")
    controls = dlssnr_io.Controls()
    with torch.no_grad():
        expected = net.run(image, controls, capture=True)
    carried: dict[int, object] = {}
    count = len(net.plan)
    for start, stop in [(0, count // 3), (count // 3, 2 * count // 3), (2 * count // 3, count)]:
        trainable.run_range(net, carried, start, stop, image, controls, False)
    assert set(carried) == set(expected) == set(range(count))
    for i in range(count):
        _assert_same(carried[i], expected[i], i)
    whole = trainable.run_range(net, {}, 0, count, image, controls, False)
    assert set(whole) == {count - 1}
    _assert_same(whole[count - 1], expected[count - 1], count - 1)


def test_teacher_forcing():
    trainable.enable_training()
    ht = dict(_synthetic_records("ht"))
    teacher = NRNet(payload_codec.unpack_payloads(list(ht.items())), WIDTH, HEIGHT)
    assert teacher.network == "ht"
    student_plan = build_plan(WIDTH, HEIGHT, "small")
    teacher_plan = build_plan(WIDTH, HEIGHT, "ht")
    init = [
        (f"block{spec.block}.layer{spec.layer}.layer",
         ht[f"block{SMALL_FROM_HT[spec.block]}.layer{spec.layer}.layer"])
        for spec in student_plan
    ]
    student = trainable.TrainableWeights(payload_codec.unpack_payloads(init))
    net = trainable.build(student, WIDTH, HEIGHT, "small")
    frame = _frame()
    teacher_image = dlssnr_io.frame_to_tensor(frame, "cpu", "ht")
    student_image = dlssnr_io.frame_to_tensor(frame, "cpu", "small")
    assert torch.equal(teacher_image, student_image)
    controls = dlssnr_io.Controls()
    with torch.no_grad():
        teacher_out = teacher.run(teacher_image, controls, capture=True)
    for seg in segments.SEGMENTS:
        start, stop = segments.student_range(student_plan, seg)
        seeds = segments.seed_indices(net, start, stop)
        seeded = {i: teacher_out[segments.teacher_index(teacher_plan, student_plan[i])] for i in seeds}
        got = trainable.run_range(net, seeded, start, stop, student_image, controls, True)
        want = teacher_out[segments.teacher_index(teacher_plan, student_plan[stop - 1])]
        if seg.name in IDENTICAL:
            _assert_same(got[stop - 1], want, seg.name)
        else:
            _assert_same_shape(got[stop - 1], want, seg.name)


def test_export_roundtrip():
    trainable.enable_training()
    records = [(name, bytes(payload)) for name, payload in _synthetic_records("small")]
    base = payload_codec.unpack_payloads(records)
    student = trainable.TrainableWeights(base)
    trainable.build(student, WIDTH, HEIGHT, "small")
    assert len(student.params) > 0
    repacked = payload_codec.pack_weights(student.export(), [(name, len(payload)) for name, payload in records])
    assert [name for name, _ in repacked] == [name for name, _ in records]
    for (name, data), (_, orig) in zip(repacked, records):
        assert data == orig, name


def test_next_best():
    assert next_best(float("-inf"), 29.9) == 29.9
    assert next_best(29.9, 4.8) == 29.9
    assert next_best(29.9, float("nan")) == 29.9
    assert next_best(29.9, float("inf")) == 29.9
    assert next_best(29.9, 30.1) == 30.1


def test_train_step_guards():
    p = torch.nn.Parameter(torch.ones(8))
    opt = torch.optim.Adam([p])
    scaler = torch.amp.GradScaler("cpu", init_scale=2.0**10, growth_interval=200)
    opt.zero_grad()
    before = p.detach().clone()
    status, norm = train_step((p * float("nan")).sum(), opt, scaler, [p])
    assert status == "skip_loss"
    assert torch.equal(p.detach(), before)
    assert p.grad is None
    p2 = torch.nn.Parameter(torch.ones(8))
    p2.register_hook(lambda g: torch.full_like(g, float("inf")))
    opt2 = torch.optim.Adam([p2])
    scaler2 = torch.amp.GradScaler("cpu", init_scale=2.0**10, growth_interval=200)
    opt2.zero_grad()
    before2 = p2.detach().clone()
    scale_before = scaler2.get_scale()
    status2, _ = train_step((p2**2).sum(), opt2, scaler2, [p2])
    assert status2 == "skip_grad"
    assert torch.equal(p2.detach(), before2)
    assert scaler2.get_scale() < scale_before
    p3 = torch.nn.Parameter(torch.ones(8))
    opt3 = torch.optim.Adam([p3])
    scaler3 = torch.amp.GradScaler("cpu", init_scale=2.0**10, growth_interval=200)
    opt3.zero_grad()
    before3 = p3.detach().clone()
    status3, norm3 = train_step((p3**2).sum(), opt3, scaler3, [p3])
    assert status3 == "ok"
    assert not torch.equal(p3.detach(), before3)
    assert math.isfinite(norm3)


def test_snapshot_restore():
    p = torch.nn.Parameter(torch.ones(8))
    opt = torch.optim.Adam([p])
    scaler = torch.amp.GradScaler("cpu", init_scale=2.0**10, growth_interval=200)
    holder = type("S", (), {})()
    holder.params = {"p": p}
    opt.zero_grad()
    (p**2).sum().backward()
    opt.step()
    snap = snapshot(holder, opt, scaler)
    want_param = snap["params"]["p"].clone()
    want_avg = snap["opt"]["state"][0]["exp_avg"].clone()
    opt.zero_grad()
    (p**2).sum().backward()
    opt.step()
    restore(holder, opt, scaler, snap)
    assert torch.equal(p.detach().cpu(), want_param)
    assert torch.equal(opt.state_dict()["state"][0]["exp_avg"], want_avg)


def _toy_student():
    holder = type("S", (), {})()
    holder.params = {"a": torch.nn.Parameter(torch.zeros(3)),
                     "b": torch.nn.Parameter(torch.zeros(2))}
    return holder


def _check_init_copy():
    student = _toy_student()
    load_init_params(student, {"params": {"a": torch.ones(3)}})
    assert torch.equal(student.params["a"].detach().cpu(), torch.ones(3))
    assert torch.equal(student.params["b"].detach().cpu(), torch.zeros(2))


def _check_init_extra():
    try:
        load_init_params(_toy_student(), {"params": {"a": torch.ones(3), "c": torch.ones(1)}})
    except AssertionError:
        return
    raise AssertionError("extra key did not raise")


def _check_init_empty():
    try:
        load_init_params(_toy_student(), {"params": {}})
    except AssertionError:
        return
    raise AssertionError("empty params did not raise")


def test_init_subset():
    _check_init_copy()
    _check_init_extra()
    _check_init_empty()


def test_rel_weight_arg():
    base = ["--ht", "a", "--init", "b", "--frames", "c", "--out", "d", "--mode", "e2e", "--steps", "1"]
    assert parse_args(base).rel_weight == 0.1
    assert parse_args(base + ["--rel-weight", "0.001"]).rel_weight == 0.001


def test_is_game_frame():
    assert is_game_frame(Path("x/frames-game-20261130-1/game_0001.png"))
    assert not is_game_frame(Path("x/frames-old/old_0.png"))


def _check_pick_all_game():
    rng = np.random.default_rng(0)
    game = ["g0", "g1"]
    other = ["o0", "o1"]
    for _ in range(200):
        assert pick_frame(rng, game, other, 1.0) in game


def _check_pick_fraction():
    rng = np.random.default_rng(0)
    game = ["g0", "g1"]
    other = ["o0", "o1"]
    hits = sum(pick_frame(rng, game, other, 0.75) in game for _ in range(4000))
    assert 0.72 <= hits / 4000 <= 0.78


def _check_pick_empty():
    rng = np.random.default_rng(0)
    for _ in range(200):
        assert pick_frame(rng, ["g0", "g1"], [], 0.75) in ("g0", "g1")
        assert pick_frame(rng, [], ["o0", "o1"], 0.75) in ("o0", "o1")


def _check_pick_zero_seq():
    rng1 = np.random.default_rng(0)
    rng2 = np.random.default_rng(0)
    other = ["a", "b", "c"]
    for _ in range(200):
        assert pick_frame(rng1, [], other, 0) == other[int(rng2.integers(3))]


def test_pick_frame():
    _check_pick_all_game()
    _check_pick_fraction()
    _check_pick_empty()
    _check_pick_zero_seq()


def test_summarize_eval():
    got = summarize_eval([(True, 30, 0.8), (False, 40, 0.9), (True, 32, 0.7)])
    assert got[0] == 34.0
    assert got[1] == 31.0
    assert abs(got[2] - 0.8) < 1e-9
    plain = summarize_eval([(False, 40, 0.9), (False, 30, 0.7)])
    assert plain[1] == plain[0]


def test_stop_requested():
    tmp = Path(tempfile.mkdtemp())
    assert not stop_requested(tmp)
    (tmp / "stop").write_text("")
    assert stop_requested(tmp)


def test_lowpass_l1():
    constant_student = torch.full((3, 16, 16), 0.25)
    constant_teacher = torch.zeros((3, 16, 16))
    got = lowpass_l1(constant_student, constant_teacher)
    plain = (constant_student - constant_teacher).abs().mean()
    assert abs(got.item() - 0.25) < 1e-6
    assert abs(got.item() - plain.item()) < 1e-6

    rows, cols = torch.meshgrid(torch.arange(16), torch.arange(16), indexing="ij")
    checker = torch.where((rows + cols) % 2 == 0, 1.0, -1.0).expand(3, -1, -1)
    plain = checker.abs().mean()
    got = lowpass_l1(checker, torch.zeros((3, 16, 16)))
    assert abs(got.item()) < 1e-6
    assert abs(plain.item() - 1.0) < 1e-6

    student = torch.full((3, 12, 20), -0.5)
    got = lowpass_l1(student, torch.zeros((3, 12, 20)))
    assert abs(got.item() - 0.5) < 1e-6


def test_low_weight_arg():
    base = ["--ht", "a", "--init", "b", "--frames", "c", "--out", "d", "--mode", "e2e", "--steps", "1"]
    assert parse_args(base).low_weight == 0.0
    assert parse_args(base + ["--low-weight", "2"]).low_weight == 2.0


def test_eval_all_arg():
    base = ["--ht", "a", "--init", "b", "--frames", "c", "--out", "d", "--mode", "e2e", "--steps", "0"]
    assert not parse_args(base).eval_all
    assert parse_args(base + ["--eval-all"]).eval_all


if __name__ == "__main__":
    test_segments_cover()
    print("segments_cover OK", flush=True)
    test_segments_match()
    print("segments_match OK", flush=True)
    test_run_range_split()
    print("run_range OK", flush=True)
    test_teacher_forcing()
    print("teacher_forcing OK", flush=True)
    test_export_roundtrip()
    print("export OK", flush=True)
    test_next_best()
    print("next_best OK", flush=True)
    test_train_step_guards()
    print("train_step OK", flush=True)
    test_snapshot_restore()
    print("snapshot OK", flush=True)
    test_init_subset()
    print("init_subset OK", flush=True)
    test_rel_weight_arg()
    print("rel_weight OK", flush=True)
    test_lowpass_l1()
    print("lowpass_l1 OK", flush=True)
    test_low_weight_arg()
    print("low_weight OK", flush=True)
    test_eval_all_arg()
    print("eval_all OK", flush=True)
    test_is_game_frame()
    print("is_game_frame OK", flush=True)
    test_pick_frame()
    print("pick_frame OK", flush=True)
    test_summarize_eval()
    print("summarize_eval OK", flush=True)
    test_stop_requested()
    print("stop_requested OK", flush=True)
    print("OK")
