# Contract: a trainable dlssnr-pytorch network (quantisation-aware, straight-through)

Plan: `docs/nr-distill-plan.md`. Vendored reference: `third_party/dlssnr-pytorch/dlssnr/` (`model.py` `NRNet`,
`weights.py` `Weights`, `quant.py` `q8`, `runtime.py`, `io.py`, `layers/{swin,split_swin,vit,decoder,pre_post}.py`).
Never edit the vendored tree: everything is done from our module by subclassing and by rebinding module attributes.

## `tools/nr/distill/trainable.py` (new; `tools/nr/distill/__init__.py` may already exist)

Import dlssnr via `sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "third_party/dlssnr-pytorch"))`.
The module sets `os.environ["DLSSNR_TRITON"] = "0"` and `os.environ["DLSSNR_COMPILE"] = "0"` before importing dlssnr
(the reference arithmetic; `fuse` is then the identity).

### Straight-through helper

`ste(exact, smooth)` returns `smooth + (exact - smooth).detach()`: the forward value is `exact`, the gradient is
`smooth`'s. `exact` is computed with the original function (under `torch.no_grad()` where it uses integer or numpy
operations).

### `enable_training()` (idempotent; returns nothing)

Rebinds, in every dlssnr module that holds them (`quant`, `layers.swin`, `layers.split_swin`, `layers.vit`,
`layers.decoder`, `layers.pre_post`, and any other module that imported the name with `from ..quant import q8`):

1. Rounding: `q8` -> `ste(q8(x), x)`; every f16 rounding helper (`swin._f16`, `split_swin._half`, `split_swin._store`,
   `vit.f16`, `pre_post._f16`, and `swin.store` / `swin.round8`, which are bound at import time to the original
   functions) -> the same straight-through form (`exact = original(x)`, `smooth = x`, or for `store` `smooth = x`).
2. Bit-trick functions -> `ste(original(...), smooth(...))` where `smooth` is the plain mathematical function the trick
   approximates, built from differentiable torch ops in float32:
   - `swin._softmax_numerators(logits, bias)`: the exact path shifts the mantissa of `ramp = f16(fma(logits,
     EXP_SLOPE, bias)).clamp(EXP_LOW, EXP_HIGH)` into the exponent field, so its value is about
     `2 ** (32 * (ramp - 1) - 15)`. Smooth: `2 ** (32 * (r - 1) - 15)` with
     `r = (logits * EXP_SLOPE + bias).clamp(EXP_LOW, EXP_HIGH)` in float32. Return dtype as the original (f16).
   - `swin._norm_scale(values)`: smooth `rsqrt((values ** 2).sum(-1).clamp(min=NORM_FLOOR))`.
   - `split_swin.SplitQKVAttn.exponential` / `.normalise` (classmethods), `vit._approximate_exp`, and the ViT
     `_inverse_norm` staticmethod: read each, derive the function it approximates (an exponential, a reciprocal norm),
     and use that as `smooth`. If any other function in these files breaks autograd (integer views, `frexp`/`ldexp`
     on the value path, numpy), give it the same treatment and list it in the module docstring.
3. `@torch.no_grad()` forwards: rebind every decorated method or function in `model.py` and `layers/*.py` to its
   `__wrapped__` (the decorator uses functools.wraps).

A self-check in the tests (below) proves for each patched function that the forward value is unchanged and that the
smooth surrogate is the right function (relative error of `smooth` vs `exact` under 15 % on typical inputs).

### `TrainableWeights(Weights)`

- `__init__(self, base: Weights, frozen: set[str] = frozenset())`: copies `base.tensors` and `metadata`.
  `self.params: nn.ParameterDict` is filled lazily: the first time a typed accessor (`e4m3`, `f16`, `f32`) is called
  for a key not in `frozen`, it creates a float32 parameter holding the decoded values (flat, as decoded by the base
  accessor) under a ParameterDict-safe key (replace `.` with `__`).
- `e4m3(...)` returns `q8_ste(param).reshape(*shape)`; `f16(...)` returns `f16_ste(param)`; `f32(...)` returns the
  parameter. `raw(...)` keeps returning the original bytes (layers that read raw bytes or go through numpy stay
  frozen automatically).
- A key whose accessor result is later passed to numpy by a layer must be frozen: find those in the layer code
  (e.g. `split_swin.SplitFfwd`) and list them in `DEFAULT_FROZEN` (a function `default_frozen(weights)` returning the
  keys is fine).
- `materialize(net_factory)`: helper that builds the network once so every accessor runs and all parameters exist.
- `export(self) -> Weights`: a plain `Weights` whose tensors are the original bytes, except every parameter, re-encoded
  to its storage type (e4m3 via `q8` then `.to(torch.float8_e4m3fn).view(torch.uint8)`, f16 via
  `.to(torch.float16).view(torch.uint8)`, f32 via `.view(torch.uint8)`), flat, same byte count as the original.

### `build(weights, width, height, network) -> NRNet`

`clear` caches, then `NRNet(weights, width, height, network=network)`. Called every training step so the layer
buffers are recomputed from the current parameters (the graph from parameters to buffers is rebuilt each step).

### `forward_float(net, image, controls=None, checkpoint=True) -> torch.Tensor`

Same as `NRNet.run` followed by the crop of `io.tensor_to_frame` but without clamping or rounding: returns the float
output `[3, height, width]` (or whatever `tensor_to_frame` crops before rounding — mirror it exactly). Reimplement the
`run` loop here (same skip sources, same argument passing per kind) so that each layer call can be wrapped in
`torch.utils.checkpoint.checkpoint(..., use_reentrant=False)` when `checkpoint=True`. Keep `NRNet.run`'s freeing of
tensors no longer needed. `image` comes from `io.frame_to_tensor(frame, device, network)`.

## Tests: `tools/nr/distill/test_trainable.py` (plain asserts, runnable as a script, prints OK)

Weights for tests: synthetic. Build a `Weights` for the small network from random but valid bytes: for every layer of
`plan.build_plan(w, h, "small")`, generate the tensors `extract.unpack_record` would produce for a payload of that
layer's layout (simplest: random payload of the right size per layout, no e4m3 NaN codes, f16 parts drawn from small
finite values, then `extract.unpack_record`). Read `extract.py` to find each small layer's payload size. Use a small
frame (the smallest size `padding`/`build_plan` accept, e.g. 320x320 or whatever works), CPU or GPU.

1. Forward exactness: with `enable_training()` and `TrainableWeights`, `forward_float` output, rounded the way
   `tensor_to_frame` rounds, equals `NRNet.forward(frame)` of the untouched reference with the same bytes, exactly.
2. Gradients: `loss = forward_float(...).abs().mean(); loss.backward()`: every parameter has a finite gradient, and
   at least 90 % of parameters have a non-zero gradient. Print the names of parameters with zero gradient.
3. Surrogates: for each patched function, on random inputs of the shapes it sees, the forward value equals the
   original's exactly and `smooth` is within 15 % relative of `exact`.
4. Export: `TrainableWeights(base).export()` without training equals `base` byte for byte; after changing one
   parameter by a large amount, only that key's bytes change.
5. A toy fit: 20 Adam steps (lr 1e-3) pulling the student output toward a fixed random target lower the loss.

## Not allowed

No edits under `third_party/`. Do not run git, builds or installs. Only the files named above.
