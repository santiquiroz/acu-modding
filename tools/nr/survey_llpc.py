"""Which DLSSNR-RDNA3 pipelines the AMD Windows driver's compiler (LLPC) builds: one pipe_probe process each.

    py tools/nr/survey_llpc.py <pipes.txt> [--spv-dir DIR] [--only NAME ...]

<pipes.txt> comes from run_frame with NRVK_PIPE_DUMP=<file> NRVK_PIPE_SKIP=1 NRVK_PIPE_KEEP=noisefield.
--spv-dir swaps the directory of every network SPV (not runtime/ or temporal/) for a candidate build.
NRVK_EXEC_STATS=1 adds the driver's statistics (VGPRs, SGPRs, LDS, scratch) to each OK line.
run_frame and pipe_probe need tools/nr/nrvk-pipe-dump.patch applied to third_party/DLSSNR-RDNA3
(git apply), then rebuilt: it adds the NRVK_PIPE_DUMP/SKIP/KEEP and NRVK_EXEC_STATS hooks.
"""
import argparse
import os
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROBE = ROOT / "third_party" / "DLSSNR-RDNA3" / "build" / "test" / "pipe_probe.exe"


def retarget(line, spv_dir):
    path, rest = line.split("|", 1)
    p = Path(path)
    if spv_dir and p.parent.name not in ("runtime", "temporal"):
        p = Path(spv_dir) / p.name
    return str(p), f"{p}|{rest}"


def probe(line, timeout):
    t = time.time()
    try:
        r = subprocess.run([str(PROBE), line], capture_output=True, text=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        return "TIMEOUT", time.time() - t
    out = (r.stdout + r.stderr).strip().splitlines()
    if r.returncode == 0:
        return (out[-1] if out else "OK"), time.time() - t   # "OK 0 [statistics with NRVK_EXEC_STATS=1]"
    verdict = f"exit {r.returncode & 0xFFFFFFFF:#x}"
    if out:
        verdict += f" ({out[-1][:80]})"
    return verdict, time.time() - t


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("pipes", type=Path)
    ap.add_argument("--spv-dir")
    ap.add_argument("--only", nargs="*", default=[])
    ap.add_argument("--timeout", type=int, default=300)
    a = ap.parse_args()
    os.environ["PATH"] = str(Path(__import__("shutil").which("g++")).parent) + os.pathsep + os.environ["PATH"]
    bad = 0
    for raw in a.pipes.read_text().splitlines():
        path, line = retarget(raw, a.spv_dir)
        name = Path(path).name
        if a.only and Path(path).stem not in a.only and name not in a.only:
            continue
        verdict, secs = probe(line, a.timeout)
        bad += not verdict.startswith("OK")
        print(f"{name:32s} {verdict}  {secs:.1f}s", flush=True)
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
