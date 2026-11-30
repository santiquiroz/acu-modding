"""Rebuild NVIDIA's WEIGHTS_HT resource blob from a DLSSNR-on-AMD weights file (DLSSNRW1).

    py -I tools/nr/dlssnrw1_to_inventory.py <dlssnr_on_amd_weights.bin> <artifacts dir>

Writes <artifacts>/inventory/{weights_ht.bin, manifest.json, weights/*.bin}, the layout that
DLSSNR-RDNA3's linux/package/model-tools/inspect_nr.py --extract produces from the DLL, so the
rest of extract_model.sh (unpackers + pack_model.py --verify) can run on it.
"""
import hashlib
import json
import re
import struct
import sys
from pathlib import Path

MAGIC = b"DLSSNRW1"


def read_index(data):
    if data[:8] != MAGIC:
        raise ValueError("not a DLSSNRW1 file")
    count, data_start = struct.unpack_from("<II", data, 8)
    p, entries = 16, []
    for _ in range(count):
        n = data[p]
        name = data[p + 1:p + 1 + n].decode("ascii")
        off, size = struct.unpack_from("<QQ", data, p + 1 + n)
        entries.append((name, off, size))
        p += 1 + n + 16
    return entries, data_start, p


def record_payloads(data):
    entries, data_start, index_end = read_index(data)
    base = max(data_start, index_end)
    for name, off, size in entries:
        if not re.fullmatch(r"[A-Za-z0-9_.-]+", name):
            raise ValueError(f"unsafe record name {name!r}")
        yield name, data[base + off:base + off + size]


# DLSSNRW1 keeps only the payloads. The unpackers read name + payload; dtype/layout/shape are
# placeholders (type 0, layout 0, shape [size]) that parse_weights accepts and nothing downstream reads.
def resource_body(payload):
    tail = struct.pack("<IIQI", 0, 0, 1, len(payload))
    return struct.pack("<QQI", 20 + len(payload) + len(tail), len(payload), 1) + payload + tail


def build_blob(records):
    parts = []
    for name, body in records:
        enc = name.encode("utf-8")
        parts.append(struct.pack("<Q", len(enc)) + enc + struct.pack("<Q", len(body)) + body)
    payload = b"".join(parts)
    return struct.pack("<Q", 8 + len(payload)) + payload


def main(src, out):
    data = Path(src).read_bytes()
    records = [(name, resource_body(payload)) for name, payload in record_payloads(data)]
    blob = build_blob(records)
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "third_party/DLSSNR-RDNA3/linux/package/model-tools"))
    from inspect_nr import parse_weights
    parsed = parse_weights(blob)
    inv = Path(out) / "inventory"
    (inv / "weights").mkdir(parents=True, exist_ok=True)
    (inv / "weights_ht.bin").write_bytes(blob)
    for r in parsed:
        (inv / "weights" / (r["name"] + ".bin")).write_bytes(blob[r["payload_offset"]:r["payload_offset"] + r["payload_size"]])
    blocks = sorted({int(m.group(1)) for r in parsed if (m := re.match(r"block(\d+)\.", r["name"]))})
    report = dict(dll_sha256=None, source="DLSSNRW1:" + hashlib.sha256(data).hexdigest(), resource="WEIGHTS_HT",
                  weight_record_count=len(parsed), block_ids=blocks,
                  raw_weight_bytes=sum(r["payload_size"] for r in parsed), weights=parsed, cuda_elfs=[])
    (inv / "manifest.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(dict(records=len(parsed), blocks=len(blocks), raw_bytes=report["raw_weight_bytes"])))


if __name__ == "__main__":
    main(*sys.argv[1:3])
