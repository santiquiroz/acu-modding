"""Run DLSSNR-RDNA3's linux/test/check_rdna3.py on native Windows (AMD driver), unchanged.

    py tools/nr/check_rdna3_win.py --model <dlssnr.bin> [check_rdna3.py options]

Three Windows traps, fixed from outside the upstream script:
- `bash` from Python resolves to System32\\bash.exe (WSL) before PATH, so host_defines() came back
  empty and the host was built without NR_ARCH_RDNA3: parse linux/build/arch/rdna3.sh here instead.
- Git Bash puts its own older libstdc++-6.dll first: the WinLibs GCC that builds the tests must win.
- No system Vulkan headers or libvulkan: third_party/Vulkan-Headers and a MinGW import lib
  (toolchain/mingw-lib/libvulkan.a, made with gendef + dlltool from System32\\vulkan-1.dll).
"""
import os
import re
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
UPSTREAM = ROOT / "third_party" / "DLSSNR-RDNA3"


def rdna3_defines(arch_file):
    text = arch_file.read_text()
    block = re.search(r"NR_PRODUCT_DEFINES=\((.*?)\)", text, re.S).group(1)
    return re.findall(r"-D\S+", block)


def winlibs_bin():
    gxx = shutil.which("g++")
    if not gxx:
        sys.exit("g++ (WinLibs MinGW) not on PATH")
    return str(Path(gxx).parent)


def prepare_env():
    os.environ["PATH"] = winlibs_bin() + os.pathsep + os.environ["PATH"]
    os.environ["CPLUS_INCLUDE_PATH"] = str(ROOT / "third_party" / "Vulkan-Headers" / "include")
    os.environ["LIBRARY_PATH"] = str(UPSTREAM / "toolchain" / "mingw-lib")


def pop_frames(argv):
    if "--frames" not in argv:
        return None
    i = argv.index("--frames")
    names = argv[i + 1].split(",")
    del argv[i:i + 2]
    return names


def main():
    frames = pop_frames(sys.argv)
    prepare_env()
    os.chdir(UPSTREAM)
    sys.path.insert(0, str(UPSTREAM / "linux" / "test"))
    import check_rdna3
    check_rdna3.host_defines = lambda: rdna3_defines(UPSTREAM / "linux" / "build" / "arch" / "rdna3.sh")
    if frames:   # 4K needs ~5.5 GB of arenas; the 16 GB card with the desktop open ran out
        check_rdna3.FRAMES = {k: v for k, v in check_rdna3.FRAMES.items() if k in frames}
    sys.argv[0] = str(UPSTREAM / "linux" / "test" / "check_rdna3.py")
    check_rdna3.main()


if __name__ == "__main__":
    main()
