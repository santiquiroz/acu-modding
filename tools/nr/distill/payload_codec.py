"""Inverse of dlssnr.extract record unpacking."""
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "third_party/dlssnr-pytorch"))

import numpy as np
import torch
from dlssnr import extract
from dlssnr.weights import Weights

_RECORD_RE = re.compile(r"block(\d+)\.layer(\d+)\.(\w+)")


def _to_numpy_uint8(value):
    if isinstance(value, torch.Tensor):
        array = value.detach().cpu().numpy()
    elif isinstance(value, np.ndarray):
        array = value
    elif isinstance(value, (bytes, bytearray, memoryview)):
        array = np.frombuffer(value, dtype=np.uint8).copy()
    else:
        array = np.asarray(value, dtype=np.uint8)
    if array.dtype != np.uint8:
        raise ValueError("tensor must be uint8")
    return np.ascontiguousarray(array)


def _to_flat_uint8(value):
    return _to_numpy_uint8(value).reshape(-1)


def _qkv_maps():
    rows = np.arange(1024)[:, None]
    cols = np.arange(1024)[None, :]
    within = ((cols & 1) | ((cols >> 1 & 1) << 4) | ((cols >> 2 & 1) << 5) | ((cols >> 3 & 1) << 1)
                | ((cols >> 4 & 1) << 2) | ((rows & 1) << 6) | ((rows >> 1 & 1) << 7)
                | ((rows >> 2 & 1) << 8) | ((rows >> 3 & 1) << 3) | ((rows >> 4 & 1) << 9))
    tile = (rows >> 5) | ((cols >> 5) << 5)
    return tile, within


def _proj_index():
    n = np.arange(16)[:, None]
    k = np.arange(32)[None, :]
    return ((k // 16) * 256 + 32 * (n % 8) + 8 * ((k % 8) // 2) + 4 * (n // 8) + k % 2
            + 2 * ((k % 16) // 8))


def _parse_name(name):
    match = _RECORD_RE.fullmatch(name)
    if match is None:
        raise ValueError(f"bad record name {name!r}")
    return int(match.group(1)), int(match.group(2)), match.group(3)


def swizzle_matrix(matrix: np.ndarray, inner: int) -> np.ndarray:
    flat = _to_numpy_uint8(matrix)
    if flat.ndim != 2:
        raise ValueError("matrix must be 2D")
    rows, cols = flat.shape
    if rows % 16 or cols % 32:
        raise ValueError("bad matrix shape")
    tiles, groups = rows // 16, cols // 32
    if inner <= 0 or tiles % inner:
        raise ValueError("bad inner")
    outer = tiles // inner
    reshaped = flat.reshape(outer, inner, 2, 8, groups, 4, 4, 2)
    packed = reshaped.transpose(0, 4, 1, 3, 6, 2, 5, 7)
    return np.ascontiguousarray(packed).reshape(-1)


def pack_qkv3(q, k, v) -> np.ndarray:
    qm = _to_numpy_uint8(q).reshape(1024, 1024)
    km = _to_numpy_uint8(k).reshape(1024, 1024)
    vm = _to_numpy_uint8(v).reshape(1024, 1024)
    tile, within = _qkv_maps()
    base = (3 * tile) * 1024 + within
    out = np.empty(3 * 1024 * 1024, dtype=np.uint8)
    out[base] = qm
    out[base + 1024] = km
    out[base + 2048] = vm
    return out


def pack_proj16(raw: np.ndarray) -> np.ndarray:
    flat = _to_flat_uint8(raw)
    if flat.size != 1024:
        raise ValueError("bad proj16 size")
    unpacked = flat.view(np.uint16).reshape(16, 32)
    packed = np.empty(512, dtype=np.uint16)
    packed[_proj_index()] = unpacked
    return packed.view(np.uint8).reshape(-1).copy()


def _pack_e4m3_part(tensors, part):
    if part.name not in tensors:
        raise ValueError(f"missing {part.name}")
    flat = _to_flat_uint8(tensors[part.name])
    rows, cols = part.shape
    if flat.size != rows * cols or flat.size != part.stop - part.start:
        raise ValueError(f"bad size for {part.name}")
    return swizzle_matrix(flat.reshape(rows, cols), part.inner).tobytes()


def _pack_qkv3_part(tensors):
    for name in ("q", "k", "v"):
        if name not in tensors:
            raise ValueError(f"missing {name}")
    q = _to_flat_uint8(tensors["q"])
    k = _to_flat_uint8(tensors["k"])
    v = _to_flat_uint8(tensors["v"])
    if q.size != 1024 * 1024 or k.size != 1024 * 1024 or v.size != 1024 * 1024:
        raise ValueError("bad size for qkv")
    return pack_qkv3(q.reshape(1024, 1024), k.reshape(1024, 1024), v.reshape(1024, 1024)).tobytes()


def _pack_proj16_part(tensors, part):
    if part.name not in tensors:
        raise ValueError(f"missing {part.name}")
    flat = _to_flat_uint8(tensors[part.name])
    if flat.size != part.stop - part.start:
        raise ValueError(f"bad size for {part.name}")
    return pack_proj16(flat).tobytes()


def _pack_raw_part(tensors, part):
    if part.name not in tensors:
        raise ValueError(f"missing {part.name}")
    flat = _to_flat_uint8(tensors[part.name])
    if flat.size != part.stop - part.start:
        raise ValueError(f"bad size for {part.name}")
    return flat.tobytes()


def _pack_scale(tensors, size):
    if "scale" not in tensors:
        raise ValueError("missing scale")
    flat = _to_flat_uint8(tensors["scale"])
    if flat.size != size:
        raise ValueError("bad size for scale")
    return bytes(flat.tobytes())


def pack_record(block: int, layer: int, tensors: dict[str, np.ndarray], size: int) -> bytes:
    if size == extract.ATTENTION_SCALE_SIZE:
        return _pack_scale(tensors, size)
    if size not in extract.LAYOUTS:
        raise ValueError(f"unknown size {size}")
    _, layout = extract.LAYOUTS[size]
    # Gaps from _Layout.skip have no tensor; extraction drops them so zero them back.
    out = bytearray(size)
    for part in layout.parts:
        if part.kind == "e4m3":
            out[part.start:part.stop] = _pack_e4m3_part(tensors, part)
        elif part.kind == "qkv3":
            chunk = _pack_qkv3_part(tensors)
            if len(chunk) != part.stop - part.start:
                raise ValueError("bad size for qkv")
            out[part.start:part.stop] = chunk
        elif part.kind == "proj16":
            out[part.start:part.stop] = _pack_proj16_part(tensors, part)
        else:
            out[part.start:part.stop] = _pack_raw_part(tensors, part)
    return bytes(out)


def pack_weights(weights, records: list[tuple[str, int]]) -> list[tuple[str, bytes]]:
    out = []
    for name, size in records:
        block, layer, tail = _parse_name(name)
        if tail == "layer":
            prefix = f"block{block}.layer{layer}."
            tensors = {k[len(prefix):]: v for k, v in weights.tensors.items() if k.startswith(prefix)}
            tensors.pop("blend_scale", None)
            out.append((name, pack_record(block, layer, tensors, size)))
        else:
            if name not in weights.tensors:
                raise ValueError(f"missing {name}")
            flat = _to_flat_uint8(weights.tensors[name])
            if flat.size != size:
                raise ValueError(f"bad size for {name}")
            out.append((name, bytes(flat.tobytes())))
    return out


def unpack_payloads(records: list[tuple[str, bytes]]) -> Weights:
    tensors = {}
    for name, payload in records:
        block, layer, tail = _parse_name(name)
        array = np.frombuffer(payload, dtype=np.uint8)
        if tail == "layer":
            parts = extract.unpack_record(block, layer, array)
        else:
            parts = {tail: np.array(array, dtype=np.uint8, copy=True)}
        for part_name, data in parts.items():
            tensors[Weights.key(block, layer, part_name)] = torch.from_numpy(np.ascontiguousarray(data))
    blocks = {int(_parse_name(name)[0]) for name, _ in records}
    if len(blocks) == 71:
        network = "ht"
    elif len(blocks) == 31:
        network = "small"
    else:
        raise ValueError(f"unknown block count {len(blocks)}")
    return Weights(tensors, {"network": network})
