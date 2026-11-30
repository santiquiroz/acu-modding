"""Write DLSSNRW1 blobs and pack model files with the upstream unpackers."""
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

import dlssnrw1_to_inventory

MODEL_TOOLS = Path(__file__).resolve().parents[2] / "third_party/DLSSNR-RDNA3/linux/package/model-tools"

NAME_RE = re.compile(r"[A-Za-z0-9_.-]+")


def _check_names(records):
    seen = set()
    for name, _ in records:
        if not NAME_RE.fullmatch(name):
            raise ValueError(f"unsafe record name {name!r}")
        if name in seen:
            raise ValueError(f"duplicate record name {name!r}")
        seen.add(name)


def _encode_dlssnrw1(records):
    index = b""
    off = 0
    for name, payload in records:
        enc = name.encode("ascii")
        index += bytes([len(enc)]) + enc + struct.pack("<QQ", off, len(payload))
        off += len(payload)
    data_start = 16 + len(index)
    header = b"DLSSNRW1" + struct.pack("<II", len(records), data_start)
    return header + index + b"".join(p for _, p in records)


def write_dlssnrw1(records, path):
    records = list(records)
    _check_names(records)
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(_encode_dlssnrw1(records))


def _run_unpacker(python, script, args):
    subprocess.run(
        [str(python), script, *args],
        cwd=MODEL_TOOLS,
        check=True,
        stdout=subprocess.DEVNULL,
    )


def build_model_pack(dlssnrw1, work, descriptor, post_record, file_list, out, verify=None, python=sys.executable):
    work = Path(work)
    dlssnrw1_to_inventory.main(dlssnrw1, work)
    graph = work / "graph"
    graph.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(descriptor, graph / "descriptor.json")
    weights = work / "inventory" / "weights"
    _run_unpacker(python, "unpack_swin_family.py",
                  ["--artifacts", str(work), "--output", str(work / "unpacked"), "--max-c", "256"])
    _run_unpacker(python, "unpack_splitswin.py",
                  ["--artifacts", str(work), "--output", str(work / "unpacked-splitswin")])
    _run_unpacker(python, "unpack_vit.py",
                  ["--artifacts", str(work), "--output", str(work / "unpacked-vit")])
    _run_unpacker(python, "unpack_preblock.py",
                  [str(weights / "block0.layer0.layer.bin"), str(work / "unpacked-preblock")])
    _run_unpacker(python, "unpack_postblock.py",
                  [str(weights / f"{post_record}.bin"), str(work / "unpacked-postblock")])
    cmd = [str(python), "pack_model.py", "--root", str(work),
           "--list", str(file_list), "--out", str(out)]
    if verify is not None:
        cmd += ["--verify", str(verify)]
    subprocess.run(cmd, cwd=MODEL_TOOLS, check=True)
