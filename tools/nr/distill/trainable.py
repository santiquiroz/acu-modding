"""A trainable dlssnr-pytorch network: quantisation-aware, straight-through.

The vendored tree is never edited: training is enabled by subclassing
(:class:`TrainableWeights`) and by rebinding module attributes
(:func:`enable_training`). Reference arithmetic is forced
(``DLSSNR_TRITON=0``, ``DLSSNR_COMPILE=0``).

Typical use::

    enable_training()
    student = TrainableWeights(base, frozen=default_frozen(base))
    net = student.materialize(lambda: build(student, width, height, "small"))
    opt = torch.optim.Adam(student.params.values(), lr=1e-3)
    for ...:
        net = build(student, width, height, "small")  # buffers from current params
        loss = (forward_float(net, image) - target).abs().mean()
        loss.backward()
        opt.step()
    student.export()  # plain Weights

Every patch below keeps the forward value bit-identical and only changes the
gradient. Rounding takes the gradient of the identity; each bit trick takes
the gradient of the plain function it approximates.

Patched by :func:`enable_training`:

Rounding, surrogate ``smooth = x``:

- ``dlssnr.quant.q8`` and its import-time copies ``layers.swin.q8``,
  ``layers.split_swin.q8``, ``layers.vit.q8``, ``layers.decoder.q8``
- ``layers.swin._f16``, ``layers.swin.store``, ``layers.swin.round8``, and
  ``layers.pre_post.round8`` (bound at import to ``swin.round8``)
- ``layers.split_swin._half``, ``layers.split_swin._store``
- ``layers.vit.f16`` and ``layers.decoder.f16`` (bound at import to ``vit.f16``)
- ``layers.pre_post._f16``

Bit tricks, surrogate built from differentiable float32 torch ops:

- ``layers.swin._softmax_numerators`` -> ``2 ** (32 * (r - 1) - 15)`` with
  ``r = (logits * EXP_SLOPE + bias).clamp(EXP_LOW, EXP_HIGH)``, returned f16
- ``layers.swin._norm_scale`` -> ``rsqrt((values ** 2).sum(-1).clamp(min))``
- ``layers.split_swin.SplitQKVAttn.exponential`` -> the same exponential form
  with the class ramp ``(logits * EXP_SLOPE + EXP_OFFSET).clamp(...)``
- ``layers.split_swin.SplitQKVAttn.normalise`` -> ``x / sqrt(sum(x ** 2))``
- ``layers.vit._approximate_exp`` -> ``2 ** ((r - 1) * 16 - 15)`` with
  ``r = (logits * _EXP_SLOPE + _EXP_OFFSET).clamp(_EXP_LOW, _EXP_HIGH)``
- ``layers.vit.VitQKV._inverse_norm`` -> ``rsqrt(sum(x ** 2))``

``@torch.no_grad`` forwards rebound to ``__wrapped__``: ``NRNet``,
``SwinLayer``, ``SplitFfwd``, ``SplitFfwdProj``, ``SplitProj``,
``SplitProjPool``, ``SplitFinalHead``, ``SplitQKVAttn``, ``VitFfnExpand``,
``VitFfnContract`` (covers ``VitProjection`` by inheritance), ``VitQKV``,
``VitAttention``, ``DecInputUpsample``. ``PreBlock``/``PostBlock`` forwards
are undecorated.

Audit for further autograd breaks in ``model.py``/``layers/*.py``: integer
views appear only in the patched exponentials, ``torch.ldexp`` only in
``vit._approximate_exp``, and numpy touches only frozen raw bytes (the
``SplitFfwd`` weight decode), constant index tables, and the pre-block
noise, so no other function needs the treatment.
"""
from __future__ import annotations

import functools
import os
import sys
from pathlib import Path

os.environ["DLSSNR_TRITON"] = "0"
os.environ["DLSSNR_COMPILE"] = "0"
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "third_party/dlssnr-pytorch"))

import torch
from torch import nn
from torch.utils.checkpoint import checkpoint as _checkpoint

from dlssnr import int4, int8, quant, runtime
from dlssnr.layers import decoder, pre_post, split_swin, swin, vit
from dlssnr.layers.split_swin import SplitQKVAttn
from dlssnr.layers.vit import VitQKV
from dlssnr.layers.vit import f16 as _exact_f16
from dlssnr.model import NRNet
from dlssnr.quant import q8 as _exact_q8
from dlssnr.weights import Weights

_STE_MARK = "_dlssnr_ste_surrogate"
# The reference arithmetic keeps float16 tensors in the graph, so backward runs through float16 too:
# per-pixel gradients (~1e-8) underflow to zero there unless the loss is scaled up first.
LOSS_SCALE = 2.0**20


def ste(exact: torch.Tensor, smooth: torch.Tensor) -> torch.Tensor:
    """Forward ``exact``, backward ``smooth``'s gradient."""
    return smooth + (exact - smooth).detach()


def q8_ste(x: torch.Tensor) -> torch.Tensor:
    """e4m3 rounding with a straight-through gradient."""
    with torch.no_grad():
        exact = _exact_q8(x)
    return ste(exact, x)


def f16_ste(x: torch.Tensor) -> torch.Tensor:
    """f16 rounding with a straight-through gradient."""
    with torch.no_grad():
        exact = _exact_f16(x)
    return ste(exact, x)


# ---- smooth surrogates --------------------------------------------------------------------------------------


def _smooth_softmax_numerators(logits: torch.Tensor, bias: torch.Tensor) -> torch.Tensor:
    ramp = (logits.to(torch.float32) * swin.EXP_SLOPE + bias.to(torch.float32)).clamp(swin.EXP_LOW, swin.EXP_HIGH)
    return torch.exp2(32.0 * (ramp - 1.0) - 15.0).to(torch.float16)


def _smooth_norm_scale(values: torch.Tensor) -> torch.Tensor:
    total = (values.to(torch.float32) ** 2).sum(-1).clamp(min=swin.NORM_FLOOR)
    return torch.rsqrt(total)


def _smooth_split_exponential(logits: torch.Tensor) -> torch.Tensor:
    cls = SplitQKVAttn
    ramp = (logits.to(torch.float32) * cls.EXP_SLOPE + cls.EXP_OFFSET).clamp(cls.EXP_LOW, cls.EXP_HIGH)
    return torch.exp2(32.0 * (ramp - 1.0) - 15.0)


def _smooth_split_normalise(values: torch.Tensor) -> torch.Tensor:
    flat = values.to(torch.float32)
    scale = torch.rsqrt((flat**2).sum(-1, keepdim=True).clamp(min=SplitQKVAttn.NORM_FLOOR))
    return (flat * scale).to(values.dtype)


def _smooth_vit_exp(logits: torch.Tensor) -> torch.Tensor:
    ramp = (logits.to(torch.float32) * vit._EXP_SLOPE + vit._EXP_OFFSET).clamp(vit._EXP_LOW, vit._EXP_HIGH)
    return torch.exp2((ramp - 1.0) * 16.0 - 15.0)


def _smooth_inverse_norm(values: torch.Tensor) -> torch.Tensor:
    flat = values.to(torch.float32)
    return torch.rsqrt((flat**2).sum(-1, keepdim=True).clamp(min=vit._NORM_FLOOR)).to(values.dtype)


# ---- enable_training ----------------------------------------------------------------------------------------


def _is_patched(function) -> bool:
    return getattr(function, _STE_MARK, False) is True


def _mark(function):
    setattr(function, _STE_MARK, True)
    return function


def _match_dtype(tensor: torch.Tensor, like: torch.Tensor) -> torch.Tensor:
    if isinstance(tensor, torch.Tensor) and tensor.dtype != like.dtype:
        return tensor.to(like.dtype)
    return tensor


def _patch_rounding(module, name: str) -> None:
    current = getattr(module, name)
    if _is_patched(current):
        return

    @functools.wraps(current)
    def run(x):
        with torch.no_grad():
            exact = current(x)
        return ste(exact, x)

    setattr(module, name, _mark(run))


def _patch_surrogate(module, name: str, smooth) -> None:
    current = getattr(module, name)
    if _is_patched(current):
        return

    @functools.wraps(current)
    def run(*args, **kwargs):
        with torch.no_grad():
            exact = current(*args, **kwargs)
        return ste(exact, _match_dtype(smooth(*args, **kwargs), exact))

    setattr(module, name, _mark(run))


def _patch_classmethod(cls, name: str, smooth) -> None:
    current = cls.__dict__.get(name)
    original = current.__func__ if isinstance(current, classmethod) else None
    if original is None or _is_patched(original):
        return

    @functools.wraps(original)
    def run(cls_, *args, **kwargs):
        with torch.no_grad():
            exact = original(cls_, *args, **kwargs)
        return ste(exact, _match_dtype(smooth(*args, **kwargs), exact))

    setattr(cls, name, classmethod(_mark(run)))


def _patch_staticmethod(cls, name: str, smooth) -> None:
    current = cls.__dict__.get(name)
    original = current.__func__ if isinstance(current, staticmethod) else None
    if original is None or _is_patched(original):
        return

    @functools.wraps(original)
    def run(*args, **kwargs):
        with torch.no_grad():
            exact = original(*args, **kwargs)
        return ste(exact, _match_dtype(smooth(*args, **kwargs), exact))

    setattr(cls, name, staticmethod(_mark(run)))


def _unwrap_nograd_forwards() -> None:
    import dlssnr.model as model_module

    for module in (model_module, swin, split_swin, vit, decoder, pre_post):
        for value in vars(module).values():
            if not isinstance(value, type):
                continue
            original = getattr(value.__dict__.get("forward"), "__wrapped__", None)
            if original is not None:
                value.forward = original


def enable_training() -> None:
    """Rebind rounding, bit tricks and no-grad forwards to trainable forms.

    Idempotent: every target is skipped once patched.
    """
    rounding = [
        (quant, "q8"),
        (swin, "q8"),
        (split_swin, "q8"),
        (vit, "q8"),
        (decoder, "q8"),
        (swin, "_f16"),
        (swin, "store"),
        (swin, "round8"),
        (pre_post, "round8"),
        (split_swin, "_half"),
        (split_swin, "_store"),
        (vit, "f16"),
        (decoder, "f16"),
        (pre_post, "_f16"),
    ]
    for module, name in rounding:
        _patch_rounding(module, name)
    _patch_surrogate(swin, "_softmax_numerators", _smooth_softmax_numerators)
    _patch_surrogate(swin, "_norm_scale", _smooth_norm_scale)
    _patch_surrogate(vit, "_approximate_exp", _smooth_vit_exp)
    _patch_classmethod(SplitQKVAttn, "exponential", _smooth_split_exponential)
    _patch_classmethod(SplitQKVAttn, "normalise", _smooth_split_normalise)
    _patch_staticmethod(VitQKV, "_inverse_norm", _smooth_inverse_norm)
    _unwrap_nograd_forwards()


# ---- trainable weights --------------------------------------------------------------------------------------


def default_frozen(weights: Weights) -> set[str]:
    """Keys a layer passes to numpy, which must stay frozen.

    ``SplitFfwd`` decodes its raw bytes through numpy, so its ``ffwd_a`` and
    ``ffwd_b`` keys can never hold parameters (``raw`` keeps returning the
    original bytes); they are listed here so callers can pass them as frozen.
    No typed accessor result reaches numpy anywhere else in the layer code.
    """
    return {key for key in weights.tensors if key.rsplit(".", 1)[-1] in ("ffwd_a", "ffwd_b")}


class TrainableWeights(Weights):
    """A :class:`Weights` whose typed tensors are float32 parameters.

    The first typed access of a key creates ``params[safe]`` holding the
    decoded values flat; later accesses reuse it. ``raw`` keeps returning the
    original bytes, so numpy-decoded keys stay frozen automatically.
    """

    def __init__(self, base: Weights, frozen: set[str] = frozenset()):
        super().__init__(dict(base.tensors), dict(base.metadata))
        self._base = base
        self.frozen = set(frozen)
        self.params = nn.ParameterDict()
        self._codecs: dict[str, tuple[str, str]] = {}

    def _parameter(self, kind: str, block: int, layer: int, name: str, *shape: int) -> nn.Parameter:
        key = self.key(block, layer, name)
        safe = key.replace(".", "__")
        if safe not in self.params:
            decoded = getattr(self._base, kind)(block, layer, name, *shape)
            self.params[safe] = nn.Parameter(decoded.detach().flatten().to(torch.float32))
            self._codecs[safe] = (key, kind)
        return self.params[safe]

    def e4m3(self, block: int, layer: int, name: str, *shape: int) -> torch.Tensor:
        """The parameter rounded to the e4m3 grid, straight-through."""
        if self.key(block, layer, name) in self.frozen:
            return self._base.e4m3(block, layer, name, *shape)
        return q8_ste(self._parameter("e4m3", block, layer, name, *shape)).reshape(*shape)

    def f16(self, block: int, layer: int, name: str, *shape: int) -> torch.Tensor:
        """The parameter rounded to the f16 grid, straight-through."""
        if self.key(block, layer, name) in self.frozen:
            return self._base.f16(block, layer, name, *shape)
        return f16_ste(self._parameter("f16", block, layer, name, *shape)).reshape(*shape)

    def f32(self, block: int, layer: int, name: str, *shape: int) -> torch.Tensor:
        """The parameter itself."""
        if self.key(block, layer, name) in self.frozen:
            return self._base.f32(block, layer, name, *shape)
        return self._parameter("f32", block, layer, name, *shape).reshape(*shape)

    def materialize(self, net_factory):
        """Build the network once so every accessor runs and all parameters exist."""
        return net_factory()

    def export(self) -> Weights:
        """A plain :class:`Weights`: original bytes except re-encoded parameters."""
        tensors = dict(self.tensors)
        with torch.no_grad():
            for safe, param in self.params.items():
                key, kind = self._codecs[safe]
                flat = param.detach().flatten().contiguous()
                if kind == "e4m3":
                    encoded = _exact_q8(flat).to(torch.float8_e4m3fn).view(torch.uint8)
                elif kind == "f16":
                    encoded = flat.to(torch.float16).view(torch.uint8)
                else:
                    encoded = flat.view(torch.uint8)
                if encoded.numel() != self.tensors[key].numel():
                    raise ValueError(f"{key}: re-encoded {encoded.numel()} bytes, original has {self.tensors[key].numel()}")
                tensors[key] = encoded
        return Weights(tensors, dict(self.metadata))


# ---- build and forward --------------------------------------------------------------------------------------


def build(weights: Weights, width: int, height: int, network: str) -> NRNet:
    """A fresh network; called every step so buffers follow the parameters."""
    runtime.clear_caches()
    return NRNet(weights, width, height, network=network)


def _main(value):
    return value[0] if isinstance(value, tuple) else value


def _layer_call(layer, kind: str, previous, skip, image: torch.Tensor):
    """One layer call as flat tensor args plus a callable, for checkpointing."""
    if kind == "PreBlock":
        return (image,), lambda a: layer(a)
    if kind == "PostBlock":
        return (_main(previous), skip[1], image), lambda a, b, c: layer(a, b, c)
    if kind == "SplitFfwdProj":
        if isinstance(previous, tuple):
            return previous, lambda a, b: layer((a, b))
        return (previous,), lambda a: layer(a)
    if kind == "DecInputUpsample":
        skip = _main(skip)
    main = _main(previous)
    if skip is None:
        return (main,), lambda a: layer(a, None)
    if isinstance(skip, tuple):
        return (main,) + tuple(skip), lambda a, *rest: layer(a, rest)
    return (main, skip), lambda a, b: layer(a, b)


def run_range(net: NRNet, outputs: dict[int, object], start: int, stop: int, image: torch.Tensor,
              controls=None, checkpoint: bool = True) -> dict[int, object]:
    """Run plan layers start..stop-1 as NRNet.run does, adding to outputs."""
    if start == 0:
        int4.reset()
    full = start == 0 and stop >= len(net.plan)
    for spec in net.plan[start:stop]:
        layer = net.layers[spec.index]
        if hasattr(layer, "controls") and controls is not None:
            layer.controls = controls
        index = spec.index
        int8.current = spec.block
        quant.current_block = spec.block
        skip = net.skip_source[index]
        skip_value = None if skip is None else outputs[skip]
        previous = outputs[index - 1] if index else None
        if index in net.skip:
            outputs[index] = previous
        else:
            args, follow = _layer_call(layer, spec.kind, previous, skip_value, image)
            outputs[index] = _checkpoint(follow, *args, use_reentrant=False) if checkpoint else follow(*args)
        if full:
            for kept in [j for j in outputs if net.last_use[j] <= index and j != index]:
                del outputs[kept]
    return outputs


def forward_float(net: NRNet, image: torch.Tensor, controls=None, checkpoint: bool = True) -> torch.Tensor:
    """The float output ``[3, height, width]``: ``NRNet.run`` without clamping or rounding.

    Same skip sources and per-kind argument passing as ``NRNet.run``,
    including freeing tensors no longer needed; each layer call runs under
    ``torch.utils.checkpoint`` unless ``checkpoint`` is off. ``image`` comes
    from ``io.frame_to_tensor``.
    """
    outputs = run_range(net, {}, 0, len(net.plan), image, controls, checkpoint)
    return _main(outputs[len(net.plan) - 1])[0, :, : net.height, : net.width]
