"""Install DLSS-NR network data for ACUUpscale.

    py tools/nr/install_nr.py [--dest DIR] [--weights FILE] [--network DIR]

Mirrors the win-rdna3 network tree into DEST/dlssnr-amd/shaders and links (or
copies) the weights to DEST/dlssnr-amd/dlssnr.bin. Idempotent: a second run
changes nothing. Never touches DEST/dlssnr-amd/pipeline.cache.
"""
import argparse
import os
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def nr_data_root() -> Path:
    base = os.environ.get("LOCALAPPDATA") or str(Path.home() / "AppData" / "Local")
    return Path(base) / "acu-modding" / "nr"


def default_dest() -> Path:
    return nr_data_root() / "inst"


def default_weights() -> Path:
    return nr_data_root() / "ht" / "dlssnr.bin"


def default_network() -> Path:
    return ROOT / "third_party" / "DLSSNR-RDNA3" / "build" / "win-rdna3" / "network"


def check_sources(weights: Path, network: Path):
    if not weights.is_file():
        print(f"NR data: missing weights file: {weights}")
        sys.exit(1)
    if not network.is_dir():
        print(f"NR data: missing network dir: {network}")
        sys.exit(1)


def files_identical(src: Path, dst: Path) -> bool:
    try:
        ss = src.stat()
        ds = dst.stat()
    except OSError:
        return False
    return ss.st_size == ds.st_size and ss.st_mtime == ds.st_mtime


def mirror_network_tree(network: Path, shaders_dir: Path):
    copied = 0
    unchanged = 0
    for src in sorted(network.rglob("*")):
        if src.is_dir():
            continue
        dst = shaders_dir / src.relative_to(network)
        if dst.exists() and files_identical(src, dst):
            unchanged += 1
        else:
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, dst)
            copied += 1
    return copied, unchanged


def weights_unchanged(weights: Path, dest_file: Path) -> bool:
    try:
        if not dest_file.exists():
            return False
        if dest_file.stat().st_size != weights.stat().st_size:
            return False
        try:
            if os.path.samefile(weights, dest_file):
                return True
        except OSError:
            pass
        return dest_file.stat().st_mtime == weights.stat().st_mtime
    except OSError:
        return False


def install_weights_file(weights: Path, dest_file: Path) -> str:
    if weights_unchanged(weights, dest_file):
        return "unchanged"
    dest_file.parent.mkdir(parents=True, exist_ok=True)
    try:
        if dest_file.exists() or dest_file.is_symlink():
            dest_file.unlink()
    except OSError:
        pass
    try:
        os.link(weights, dest_file)
        return "linked"
    except OSError:
        shutil.copy2(weights, dest_file)
        return "copied"


def format_summary(dest: Path, copied: int, unchanged: int, weights_status: str) -> str:
    return f"NR data: {dest} ({copied} copied, {unchanged} unchanged, weights {weights_status})"


def install_nr_data(dest: Path, weights: Path, network: Path) -> str:
    check_sources(weights, network)
    target = dest / "dlssnr-amd"
    copied, unchanged = mirror_network_tree(network, target / "shaders")
    weights_status = install_weights_file(weights, target / "dlssnr.bin")
    summary = format_summary(dest, copied, unchanged, weights_status)
    print(summary)
    return summary


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dest", type=Path, default=default_dest())
    ap.add_argument("--weights", type=Path, default=default_weights())
    ap.add_argument("--network", type=Path, default=default_network())
    a = ap.parse_args()
    install_nr_data(a.dest, a.weights, a.network)


if __name__ == "__main__":
    main()
