"""Build plugins/ACUUpscale/nr_bridge/acu_nr_bridge.dll with MinGW g++ (UCRT).

    py tools/nr/build_nr_bridge.py [--out DIR] [--test]

DIR defaults to build/x64/Release. With --test also builds tools/nr/nr_bridge_test.cpp
(written separately) into DIR/nr_bridge_test.exe. Checks the five acu_nr_* exports exist.
"""
import argparse
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
UPSTREAM = ROOT / "third_party" / "DLSSNR-RDNA3"

sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_rdna3_win

EXPORTS = ["acu_nr_create", "acu_nr_state", "acu_nr_status", "acu_nr_run", "acu_nr_destroy"]


def needs_host_patch(nrvk_text: str) -> bool:
    return "bool async_compute" not in nrvk_text


def ensure_host_patch():
    nrvk_hpp = UPSTREAM / "linux" / "src" / "core" / "nrvk.hpp"
    patch = ROOT / "tools" / "nr" / "nrvk-host.patch"
    try:
        text = nrvk_hpp.read_text()
    except OSError as e:
        print(f"nrvk host patch: cannot read {nrvk_hpp}: {e}", file=sys.stderr)
        sys.exit(1)
    if not needs_host_patch(text):
        print("nrvk host patch: already applied")
        return
    env = os.environ.copy()
    env["GIT_CEILING_DIRECTORIES"] = str(UPSTREAM.parent)
    print(f"+ git -C {UPSTREAM} apply {patch}", flush=True)
    r = subprocess.run(
        ["git", "-C", str(UPSTREAM), "apply", str(patch)],
        capture_output=True, text=True, env=env,
    )
    try:
        text = nrvk_hpp.read_text()
    except OSError as e:
        print(f"nrvk host patch: cannot re-read {nrvk_hpp}: {e}", file=sys.stderr)
        sys.exit(1)
    if needs_host_patch(text):
        print(f"nrvk host patch: FAILED to apply {patch} to {nrvk_hpp}", file=sys.stderr)
        if r.stdout:
            print(r.stdout, file=sys.stderr)
        if r.stderr:
            print(r.stderr, file=sys.stderr)
        if r.returncode:
            print(f"git apply exited {r.returncode}", file=sys.stderr)
        else:
            print("git apply ran but nrvk.hpp still lacks 'bool async_compute'", file=sys.stderr)
        sys.exit(1)
    print("nrvk host patch: applied")


def run(cmd):
    print("+ " + " ".join(str(c) for c in cmd), flush=True)
    r = subprocess.run([str(c) for c in cmd])
    if r.returncode:
        sys.exit(r.returncode)
    return r


def check_exports(dll):
    objdump = str(Path(check_rdna3_win.winlibs_bin()) / "objdump.exe")
    print("+ " + objdump + " -p " + str(dll), flush=True)
    r = subprocess.run([objdump, "-p", str(dll)], capture_output=True, text=True)
    if r.returncode:
        print(r.stdout + r.stderr, file=sys.stderr)
        sys.exit(r.returncode or 1)
    missing = [e for e in EXPORTS if e not in r.stdout]
    if missing:
        print("missing exports: " + ", ".join(missing), file=sys.stderr)
        sys.exit(1)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", type=Path, default=ROOT / "build" / "x64" / "Release")
    ap.add_argument("--test", action="store_true")
    a = ap.parse_args()
    a.out.mkdir(parents=True, exist_ok=True)
    ensure_host_patch()
    check_rdna3_win.prepare_env()
    defines = check_rdna3_win.rdna3_defines(UPSTREAM / "linux" / "build" / "arch" / "rdna3.sh")
    bridge = ROOT / "plugins" / "ACUUpscale" / "nr_bridge"
    core = UPSTREAM / "linux" / "src" / "core"
    dll = a.out / "acu_nr_bridge.dll"
    glslang = UPSTREAM / "toolchain" / "glslang" / "bin" / "glslang.exe"
    run(
        [glslang, "-V", "--target-env", "vulkan1.2", "--vn", "kApplyDeltaSpv", "-o",
         a.out / "apply_delta_spv.h", bridge / "apply_delta.comp"]
    )
    run(
        [glslang, "-V", "--target-env", "vulkan1.2", "--vn", "kSnapshotSpv", "-o",
         a.out / "snapshot_spv.h", bridge / "snapshot.comp"]
    )
    run(
        [glslang, "-V", "--target-env", "vulkan1.2", "--vn", "kAccumulateSpv", "-o",
         a.out / "accumulate_spv.h", bridge / "accumulate.comp"]
    )
    run(
        [glslang, "-V", "--target-env", "vulkan1.2", "--vn", "kCurrentSpv", "-o",
         a.out / "current_spv.h", bridge / "current.comp"]
    )
    run(
        ["g++", "-std=c++20", "-O2", "-w", "-shared", "-DVK_USE_PLATFORM_WIN32_KHR"]
        + defines
        + ["-I" + str(core), "-I" + str(bridge), "-I" + str(a.out)]
        + [str(bridge / "acu_nr_bridge.cpp"), str(core / "nr_runtime.cpp"), str(core / "nr_native_plan.cpp")]
        + ["-o", str(dll), "-static", "-static-libgcc", "-static-libstdc++", "-lvulkan", "-ld3d12", "-ldxgi"]
    )
    check_exports(dll)
    if a.test:
        run(
            ["g++", "-std=c++20", "-O2", "-w", "-I" + str(bridge)]
            + [str(ROOT / "tools" / "nr" / "nr_bridge_test.cpp")]
            + ["-o", str(a.out / "nr_bridge_test.exe"), "-static", "-static-libgcc", "-static-libstdc++",
               "-ld3d12", "-ldxgi", "-ldxguid"]
        )


if __name__ == "__main__":
    main()
