"""Build DLSSNR-RDNA3's rdna3 network for the AMD Windows driver (LLPC), leaving linux/ untouched.

    py tools/nr/build_rdna3_win.py [--out DIR] [--no-unroll] [--only NAME..] [--drop DEF..] [--add DEF..]

Runs linux/build/build_network.py on a patched copy of linux/shaders/rdna3 (build/win-rdna3/src).
LLPC (RX 7800 XT, driver 32.0.32029) crashed on 15 of the 26 pipelines (tools/nr/survey_llpc.py);
these workarounds make all of them build and run:
- the sources windows/build/build_network.py unrolls (fswin_t, ffwd3_t, attn, vit_attn) are
  preprocessed (glslang -E) and fully unrolled by windows/build/unroll_glsl.py. Rolled, LLPC dies on
  loops that index arrays of cooperative matrices with the loop variable.
- NR_HALF_RTE without the RoundingModeRTE execution mode. The f32 sample goes through
  max(x, -FLT_MAX) instead, so the d16 fold cannot see through it (windows/ image_input.glsl).
- NR_EDGE_BODIES off: LLPC dereferences null on the five instantiations of the body (pool down/up,
  C=64..256). Exact without it (out-of-image tiles compute zeros); only the edge windows cost more.
- NR_QPAD=0 (attn.comp), as windows/ rdna4 sets it: with the padded rows LLPC reads coopmat fragments
  from LDS with a truncated address that lands in the previous row's unwritten pad, so two runs differ.
Default output: build/win-rdna3/network.
"""
import argparse
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
UPSTREAM = ROOT / "third_party" / "DLSSNR-RDNA3"
UNROLLED = {"fswin_t.comp", "ffwd3_t.comp", "attn.comp", "vit_attn.comp"}
WINDOWS_DROP = ["NR_EDGE_BODIES", "NR_QPAD"]
WINDOWS_ADD = ["NR_QPAD=0"]

RTE_MODE = 'spirv_execution_mode(extensions = ["SPV_KHR_float_controls"], capabilities = [4467], 4462, 16);'
IMAGE_SAMPLE = "const f16vec3 centered=f16vec3(f16vec3(rgba.rgb)-f16vec3(0.5));"
IMAGE_SAMPLE_RTE = ("#if NR_HALF_RTE\n"
                    "    const f16vec3 centered=f16vec3(f16vec3(max(rgba.rgb,vec3(-3.4028234663852886e38)))-f16vec3(0.5));\n"
                    "#else\n"
                    "    " + IMAGE_SAMPLE + "\n"
                    "#endif")


def replace_once(text, old, new, where):
    if text.count(old) != 1:
        sys.exit(f"{where}: expected exactly one {old[:60]!r}")
    return text.replace(old, new)


def patch_sources(src):
    fswin = src / "fswin_t.comp"
    fswin.write_text(replace_once(fswin.read_text(), RTE_MODE, "", fswin.name))
    image = src / "include" / "image_input.glsl"
    image.write_text(replace_once(image.read_text(), "    " + IMAGE_SAMPLE, IMAGE_SAMPLE_RTE, image.name))


def copy_sources(dest):
    if dest.exists():
        shutil.rmtree(dest)
    shutil.copytree(UPSTREAM / "linux" / "shaders" / "rdna3", dest)
    patch_sources(dest)


# rdna3's sources tag some loops [[dont_unroll]]; unroll_glsl.py (written for windows/ rdna4) unrolls them
# anyway and leaves the attribute in front of a plain block, which GLSL rejects.
def strip_orphan_loop_attributes(text):
    return re.sub(r"\[\[\s*(?:dont_unroll|unroll)\s*\]\]\s*(?=\{)", "", text)


def unrolled_glslang(original, glslang_exe):
    def glslang(arch, src, defines, out):
        if Path(src).name not in UNROLLED:
            return original(arch, src, defines, out)
        pre = Path(out).with_suffix(".pre.comp")
        includes = ["-I" + str(Path(arch) / "include"), "-I" + str(UPSTREAM / "linux/shaders/passes/include")]
        r = subprocess.run([glslang_exe, "-E"] + includes + ["-D" + d for d in defines] + [str(src)],
                           capture_output=True, text=True)
        if r.returncode:
            sys.exit(f"glslang -E failed on {src}:\n{r.stdout}{r.stderr}")
        pre.write_text(r.stdout)
        subprocess.run([sys.executable, str(UPSTREAM / "windows/build/unroll_glsl.py"), str(pre), str(pre)],
                       check=True, stdout=subprocess.DEVNULL)
        pre.write_text(strip_orphan_loop_attributes(pre.read_text()))
        try:
            original(arch, pre, [], out)
        except SystemExit as e:   # keep going: the survey shows the rest; the .pre.comp stays for diagnosis
            print(f"UNROLLED BUILD FAILED {Path(out).name}: {str(e).splitlines()[-3:]}", file=sys.stderr)
            return
        pre.unlink()
    return glslang


def drops(define, prefixes):
    return any(define == p or define.startswith(p + "=") for p in prefixes)


def edited_glslang(inner, only, drop, add):
    def glslang(arch, src, defines, out):
        name = Path(out).stem.removeprefix("g_")
        if only and name not in only:
            return
        if Path(src).name in UNROLLED or Path(src).parent.name == "src":
            defines = [d for d in defines if not drops(d, drop)] + add
        inner(arch, src, defines, out)
    return glslang


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", type=Path, default=UPSTREAM / "build" / "win-rdna3" / "network")
    ap.add_argument("--no-unroll", action="store_true")
    ap.add_argument("--only", nargs="*", default=[], help="pipeline names to build (bisecting)")
    ap.add_argument("--drop", nargs="*", default=[], help="defines to remove (NAME or NAME=VALUE)")
    ap.add_argument("--add", nargs="*", default=[], help="defines to append (NAME=VALUE)")
    a = ap.parse_args()
    src = UPSTREAM / "build" / "win-rdna3" / "src"
    copy_sources(src)
    sys.path.insert(0, str(UPSTREAM / "linux" / "build"))
    import build_network as bn
    if not a.no_unroll:
        bn.glslang = unrolled_glslang(bn.glslang, str(UPSTREAM / "toolchain/glslang/bin/glslang"))
    bn.glslang = edited_glslang(bn.glslang, set(a.only), WINDOWS_DROP + a.drop, WINDOWS_ADD + a.add)
    # an absolute arch makes every `R / 'linux/shaders' / arch` in build_network.py point at the patched copy
    sys.argv = [str(UPSTREAM / "linux/build/build_network.py"), str(src), "--out", str(a.out)]
    bn.main()


if __name__ == "__main__":
    main()
