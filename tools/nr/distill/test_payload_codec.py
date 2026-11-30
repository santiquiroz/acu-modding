"""Round-trip checks for payload_codec."""
import importlib.util
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "third_party/dlssnr-pytorch"))
sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

import numpy as np

from dlssnr import extract
from tools.nr.distill import payload_codec

_RECORD_RE = re.compile(r"block(\d+)\.layer(\d+)\.(\w+)")


def _rng():
    return np.random.default_rng(0)


def _random_bytes(rng, size):
    return rng.integers(0, 256, size).astype(np.uint8)


def _mask_nan(slice_bytes):
    bad = (slice_bytes & 0x7F) == 0x7F
    slice_bytes[bad] = slice_bytes[bad] ^ 1


def _zero_gaps(payload, layout):
    covered = np.zeros(payload.size, dtype=bool)
    for part in layout.parts:
        covered[part.start:part.stop] = True
    payload[~covered] = 0


def _random_layout_payload(rng, layout, size):
    payload = _random_bytes(rng, size)
    for part in layout.parts:
        if part.kind in ("e4m3", "qkv3"):
            _mask_nan(payload[part.start:part.stop])
    _zero_gaps(payload, layout)
    return payload


def test_layouts():
    rng = _rng()
    for size, (family, layout) in extract.LAYOUTS.items():
        payload = _random_layout_payload(rng, layout, size)
        tensors = extract.unpack_record(0, 0, payload)
        repacked = payload_codec.pack_record(0, 0, tensors, size)
        assert repacked == payload.tobytes(), family


def test_scale():
    rng = _rng()
    payload = _random_bytes(rng, 2)
    tensors = extract.unpack_record(0, 0, payload)
    assert list(tensors) == ["scale"]
    repacked = payload_codec.pack_record(0, 0, tensors, 2)
    assert repacked == payload.tobytes()


def test_swizzle():
    rng = _rng()
    for rows, cols, inner in [(16, 32, 1), (32, 32, 2), (128, 32, 8), (32, 128, 2), (512, 512, 32)]:
        matrix = _random_bytes(rng, rows * cols).reshape(rows, cols)
        packed = payload_codec.swizzle_matrix(matrix, inner)
        back = extract.unswizzle_matrix(packed, 0, rows, cols, inner)
        assert (back == matrix).all()


def test_qkv3():
    rng = _rng()
    q = _random_bytes(rng, 1024 * 1024).reshape(1024, 1024)
    k = _random_bytes(rng, 1024 * 1024).reshape(1024, 1024)
    v = _random_bytes(rng, 1024 * 1024).reshape(1024, 1024)
    packed = payload_codec.pack_qkv3(q, k, v)
    back = extract.unpack_qkv3(packed, 0)
    assert (back[0] == q).all()
    assert (back[1] == k).all()
    assert (back[2] == v).all()


def test_proj16():
    rng = _rng()
    packed_orig = _random_bytes(rng, 1024)
    unpacked = extract.unpack_proj16(packed_orig)
    repacked = payload_codec.pack_proj16(unpacked)
    assert repacked.tobytes() == packed_orig.tobytes()


def _load_record_payloads():
    path = Path(__file__).resolve().parents[1] / "dlssnrw1_to_inventory.py"
    spec = importlib.util.spec_from_file_location("dlssnrw1_to_inventory", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.record_payloads


def _check_real_records(records):
    for name, payload in records:
        match = _RECORD_RE.fullmatch(name)
        assert match is not None
        block, layer, tail = int(match.group(1)), int(match.group(2)), match.group(3)
        raw = bytes(payload)
        if tail == "layer":
            array = np.frombuffer(raw, dtype=np.uint8)
            tensors = extract.unpack_record(block, layer, array)
            repacked = payload_codec.pack_record(block, layer, tensors, len(raw))
            assert repacked == raw, name


def _check_real_weights(records):
    pairs = [(name, bytes(payload)) for name, payload in records]
    weights = payload_codec.unpack_payloads(pairs)
    sizes = [(name, len(payload)) for name, payload in pairs]
    repacked = payload_codec.pack_weights(weights, sizes)
    for (name, data), (orig_name, orig) in zip(repacked, pairs):
        assert name == orig_name
        assert data == orig, name


def test_real_file(path):
    record_payloads = _load_record_payloads()
    data = Path(path).read_bytes()
    records = list(record_payloads(data))
    _check_real_records(records)
    _check_real_weights(records)
    print(f"real-data round trip OK: {len(records)} records")


def main():
    test_swizzle()
    test_qkv3()
    test_proj16()
    test_scale()
    test_layouts()
    print("OK")
    if len(sys.argv) > 1:
        test_real_file(sys.argv[1])


if __name__ == "__main__":
    main()
