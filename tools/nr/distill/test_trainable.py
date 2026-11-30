"""Tests for trainable.py: exactness, gradients, surrogates, export, toy fit.

Plain asserts, runnable as a script, prints OK. Weights are synthetic: small
Xavier-style e4m3 values and small f16/f32 values, so activations stay in a
regime where gradients flow (a saturated output clamp would zero them all).
"""
import os

os.environ["DLSSNR_TRITON"] = "0"
os.environ["DLSSNR_COMPILE"] = "0"

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

import numpy as np
import torch

from tools.nr.distill import trainable
from dlssnr import extract, quant
from dlssnr import io as dlssnr_io
from dlssnr.layers import decoder, pre_post, split_swin, swin, vit
from dlssnr.layers.decoder import DecInputUpsample
from dlssnr.layers.pre_post import PostBlock, PreBlock
from dlssnr.layers.split_swin import (
    SplitFfwd,
    SplitFfwdProj,
    SplitFinalHead,
    SplitProj,
    SplitProjPool,
    SplitQKVAttn,
)
from dlssnr.layers.swin import SwinLayer
from dlssnr.layers.vit import VitAttention, VitFfnContract, VitFfnExpand, VitProjection, VitQKV
from dlssnr.model import NRNet
from dlssnr.plan import build_plan
from dlssnr.weights import Weights

WIDTH = HEIGHT = 320
NETWORK = "small"

# Originals, captured before enable_training() runs (tests call it freely).
_ORIG_ROUNDING = [
    (quant, "q8", quant.q8),
    (swin, "q8", swin.q8),
    (swin, "_f16", swin._f16),
    (swin, "store", swin.store),
    (swin, "round8", swin.round8),
    (split_swin, "q8", split_swin.q8),
    (split_swin, "_half", split_swin._half),
    (split_swin, "_store", split_swin._store),
    (vit, "q8", vit.q8),
    (vit, "f16", vit.f16),
    (decoder, "q8", decoder.q8),
    (decoder, "f16", decoder.f16),
    (pre_post, "_f16", pre_post._f16),
    (pre_post, "round8", pre_post.round8),
]
_ORIG_SOFTMAX_NUMERATORS = swin._softmax_numerators
_ORIG_NORM_SCALE = swin._norm_scale
_ORIG_SPLIT_EXP = SplitQKVAttn.__dict__["exponential"].__func__
_ORIG_SPLIT_NORMALISE = SplitQKVAttn.__dict__["normalise"].__func__
_ORIG_VIT_EXP = vit._approximate_exp
_ORIG_INVERSE_NORM = VitQKV.__dict__["_inverse_norm"].__func__
_FORWARD_CLASSES = [
    NRNet,
    SwinLayer,
    SplitFfwd,
    SplitFfwdProj,
    SplitProj,
    SplitProjPool,
    SplitFinalHead,
    SplitQKVAttn,
    VitFfnExpand,
    VitFfnContract,
    VitProjection,
    VitQKV,
    VitAttention,
    DecInputUpsample,
    PreBlock,
    PostBlock,
]
_ORIG_FORWARDS = {cls: cls.__dict__.get("forward") for cls in _FORWARD_CLASSES}


# ---- synthetic weights ----------------------------------------------------------------------------------------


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
        std = 0.02  # tiny so the output clamp does not saturate and kill every gradient
    elif part.name == "attn_pos_bias":
        std = 0.5
    else:
        std = 0.3
    return rng_np.normal(0, std, size // 2).astype(np.float16).view(np.uint8)


def _synthetic_weights():
    rng_np = np.random.default_rng(0)
    rng_torch = torch.Generator().manual_seed(0)
    tensors = {}
    for spec in build_plan(WIDTH, HEIGHT, NETWORK):
        layout = _layout_for(spec)
        if layout is None:
            payload = rng_np.integers(0, 256, 2).astype(np.uint8)
        else:
            assert layout.size in extract.LAYOUTS, (spec.kind, layout.size)
            payload = np.zeros(layout.size, dtype=np.uint8)
            for part in layout.parts:
                payload[part.start : part.stop] = _part_bytes(rng_np, rng_torch, part, spec.kind)
        for name, data in extract.unpack_record(spec.block, spec.layer, payload).items():
            tensors[Weights.key(spec.block, spec.layer, name)] = torch.from_numpy(data.copy())
    return Weights(tensors, {"network": NETWORK})


def _frame():
    return np.random.default_rng(1).integers(0, 256, (HEIGHT, WIDTH, 3)).astype(np.uint8)


def _trained_net(student):
    return student.materialize(lambda: trainable.build(student, WIDTH, HEIGHT, NETWORK))


# ---- tests ----------------------------------------------------------------------------------------------------


def test_forward_exactness():
    base = _synthetic_weights()
    frame = _frame()
    expected = NRNet(base, WIDTH, HEIGHT, network=NETWORK).forward(frame)
    trainable.enable_training()
    trainable.enable_training()
    student = trainable.TrainableWeights(base)
    net = _trained_net(student)
    image = dlssnr_io.frame_to_tensor(frame, "cpu", NETWORK)
    got = dlssnr_io.tensor_to_frame(trainable.forward_float(net, image)[None], WIDTH, HEIGHT)
    assert got.shape == expected.shape == (HEIGHT, WIDTH, 3)
    assert (got == expected).all()
    assert torch.equal(
        trainable.forward_float(net, image, checkpoint=False),
        trainable.forward_float(net, image, checkpoint=True),
    )


def _real_small_weights():
    # Random synthetic weights saturate the clamps and kill half the gradients; only real weights tell.
    # They cannot be committed: point NR_SMALL_W1 at a small.dlssnrw1 (tools/nr/small_from_ht.py output).
    path = os.environ.get("NR_SMALL_W1")
    if not path:
        return None
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    import dlssnrw1_to_inventory
    from tools.nr.distill import payload_codec
    return payload_codec.unpack_payloads(list(dlssnrw1_to_inventory.record_payloads(Path(path).read_bytes())))


def test_gradients():
    base = _real_small_weights()
    if base is None:
        print("gradients SKIPPED: set NR_SMALL_W1 to a small.dlssnrw1", flush=True)
        return
    device = "cuda" if torch.cuda.is_available() else "cpu"
    trainable.enable_training()
    student = trainable.TrainableWeights(base, trainable.default_frozen(base))
    net = trainable.build(student, 960, 540, NETWORK).to(device)
    image = dlssnr_io.frame_to_tensor(np.random.default_rng(1).integers(0, 256, (540, 960, 3)).astype(np.uint8), device, NETWORK)
    (trainable.forward_float(net, image).abs().mean() * trainable.LOSS_SCALE).backward()
    assert len(student.params) > 0
    zero = []
    for name, param in student.params.items():
        assert param.grad is not None and bool(torch.isfinite(param.grad).all()), name
        if not bool((param.grad != 0).any()):
            zero.append(name)
    print(f"parameters: {len(student.params)}, zero-gradient: {len(zero)}", flush=True)
    for name in zero:
        print(f"  zero grad: {name}", flush=True)
    assert len(zero) <= 0.1 * len(student.params)


def _peak_relative_error(smooth, exact):
    return (smooth.to(torch.float32) - exact.to(torch.float32)).abs().max() / exact.to(torch.float32).abs().max()


def _check_ste_forward(patched, original, args):
    forward = patched(*args)
    exact = original(*args)
    assert forward.dtype == exact.dtype
    assert torch.equal(forward, exact)
    return exact


def _check_ste_grad(patched, args):
    inputs = [a.detach().clone().requires_grad_(True) if isinstance(a, torch.Tensor) else a for a in args]
    patched(*inputs).to(torch.float32).sum().backward()
    grads = [a.grad for a in inputs if isinstance(a, torch.Tensor)]
    assert grads and all(g is not None and bool(torch.isfinite(g).all()) for g in grads)
    assert any(bool((g != 0).any()) for g in grads)


def test_surrogates():
    trainable.enable_training()
    rounding_before = [(module, name, getattr(module, name)) for module, name, _ in _ORIG_ROUNDING]
    exp_before = SplitQKVAttn.__dict__["exponential"].__func__
    norm_before = SplitQKVAttn.__dict__["normalise"].__func__
    inv_before = VitQKV.__dict__["_inverse_norm"].__func__
    forwards_before = [(cls, cls.forward) for cls in _FORWARD_CLASSES]
    trainable.enable_training()
    for module, name, function in rounding_before:
        assert getattr(module, name) is function
    assert SplitQKVAttn.__dict__["exponential"].__func__ is exp_before
    assert SplitQKVAttn.__dict__["normalise"].__func__ is norm_before
    assert VitQKV.__dict__["_inverse_norm"].__func__ is inv_before
    for cls, forward in forwards_before:
        assert cls.forward is forward
    gen = torch.Generator().manual_seed(2)

    def uniform(lo, hi, *shape):
        return torch.rand(shape, generator=gen) * (hi - lo) + lo

    signs = torch.randint(0, 2, (64, 32), generator=gen).float().mul_(2).sub_(1)
    grid = uniform(0.5, 2.0, 64, 32) * signs
    for module, name, original in _ORIG_ROUNDING:
        patched = getattr(module, name)
        assert patched is not original
        _check_ste_forward(patched, original, (grid,))
        assert _peak_relative_error(grid, original(grid)) < 0.15
        _check_ste_grad(patched, (grid,))

    logits = uniform(-2.0, 2.0, 1, 2, 8, 8)
    bias = uniform(1.2, 1.4, 1, 2, 8, 8)
    exact = _check_ste_forward(swin._softmax_numerators, _ORIG_SOFTMAX_NUMERATORS, (logits, bias))
    assert _peak_relative_error(trainable._smooth_softmax_numerators(logits, bias), exact) < 0.15
    _check_ste_grad(swin._softmax_numerators, (logits, bias))

    values = uniform(-2.0, 2.0, 4, 8, 32)
    exact = _check_ste_forward(swin._norm_scale, _ORIG_NORM_SCALE, (values,))
    assert _peak_relative_error(trainable._smooth_norm_scale(values), exact) < 0.15
    _check_ste_grad(swin._norm_scale, (values,))

    logits = uniform(-3.0, 3.0, 2, 2, 8, 8)
    exact = _check_ste_forward(SplitQKVAttn.exponential, lambda x: _ORIG_SPLIT_EXP(SplitQKVAttn, x), (logits,))
    assert _peak_relative_error(trainable._smooth_split_exponential(logits), exact) < 0.15
    _check_ste_grad(SplitQKVAttn.exponential, (logits,))

    values = uniform(-2.0, 2.0, 4, 8, 32).to(torch.float16)
    exact = _check_ste_forward(SplitQKVAttn.normalise, lambda x: _ORIG_SPLIT_NORMALISE(SplitQKVAttn, x), (values,))
    assert _peak_relative_error(trainable._smooth_split_normalise(values), exact) < 0.15
    _check_ste_grad(SplitQKVAttn.normalise, (values,))

    logits = uniform(-3.0, 3.0, 2, 4, 8, 16)
    exact = _check_ste_forward(vit._approximate_exp, _ORIG_VIT_EXP, (logits,))
    assert _peak_relative_error(trainable._smooth_vit_exp(logits), exact) < 0.15
    _check_ste_grad(vit._approximate_exp, (logits,))

    values = uniform(-2.0, 2.0, 8, 4, 32).to(torch.float16)
    exact = _check_ste_forward(VitQKV._inverse_norm, _ORIG_INVERSE_NORM, (values,))
    assert _peak_relative_error(trainable._smooth_inverse_norm(values), exact) < 0.15
    _check_ste_grad(VitQKV._inverse_norm, (values,))

    for cls in _FORWARD_CLASSES:
        original = _ORIG_FORWARDS[cls]
        if original is None:
            assert "forward" not in cls.__dict__  # VitProjection: inherits the patched base
        elif hasattr(original, "__wrapped__"):
            assert cls.forward is original.__wrapped__
        else:
            assert cls.forward is original  # PreBlock/PostBlock: undecorated


def test_export():
    base = _synthetic_weights()
    trainable.enable_training()
    trivial = trainable.TrainableWeights(base).export()
    assert set(trivial.tensors) == set(base.tensors)
    assert all(torch.equal(trivial.tensors[k], base.tensors[k]) for k in base.tensors)
    student = trainable.TrainableWeights(base)
    _trained_net(student)
    assert len(student.params) > 0
    exported = student.export()
    assert exported.metadata == base.metadata
    for key in base.tensors:
        assert exported.tensors[key].dtype == torch.uint8, key
        assert torch.equal(exported.tensors[key], base.tensors[key]), key
    safe = next(iter(student.params))
    student.params[safe].data.add_(5.0)
    changed = student.export()
    key, _ = student._codecs[safe]
    diffs = [k for k in base.tensors if not torch.equal(changed.tensors[k], base.tensors[k])]
    assert diffs == [key], diffs

    frozen = trainable.default_frozen(base)
    assert frozen and all(k.rsplit(".", 1)[-1] in ("ffwd_a", "ffwd_b") for k in frozen)
    some_e4m3 = next(k for k in base.tensors if k.endswith(".mlp_expand"))
    frozen = frozen | {some_e4m3}
    held = trainable.TrainableWeights(base, frozen=frozen)
    _trained_net(held)
    assert all(meta[0] not in frozen for meta in held._codecs.values())
    assert some_e4m3.replace(".", "__") not in held.params
    assert torch.equal(held.export().tensors[some_e4m3], base.tensors[some_e4m3])


def test_toy_fit():
    base = _synthetic_weights()
    trainable.enable_training()
    student = trainable.TrainableWeights(base)
    image = dlssnr_io.frame_to_tensor(_frame(), "cpu", NETWORK)
    target = torch.rand(3, HEIGHT, WIDTH, generator=torch.Generator().manual_seed(3))
    _trained_net(student)
    opt = torch.optim.Adam(list(student.params.values()), lr=1e-3)
    losses = []
    for step in range(20):
        opt.zero_grad()
        net = trainable.build(student, WIDTH, HEIGHT, NETWORK)
        loss = (trainable.forward_float(net, image, checkpoint=False) - target).abs().mean()
        losses.append(loss.item())
        (loss * trainable.LOSS_SCALE).backward()
        opt.step()
        print(f"fit step {step}: {loss.item():.6f}", flush=True)
    assert losses[-1] < losses[0], losses


if __name__ == "__main__":
    test_forward_exactness()
    print("forward_exactness OK", flush=True)
    test_gradients()
    print("gradients OK", flush=True)
    test_surrogates()
    print("surrogates OK", flush=True)
    test_export()
    print("export OK", flush=True)
    test_toy_fit()
    print("toy_fit OK", flush=True)
    print("OK")
