"""Plain-assert self-check for pure functions in tools/nr/ (no pytest, no frameworks)."""
import contextlib
import io
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import build_nr_bridge
import build_rdna3_win
import check_rdna3_win
import dlssnrw1_to_inventory
import install_nr
import survey_llpc


def test_strip_orphan_loop_attributes():
    assert build_rdna3_win.strip_orphan_loop_attributes("[[dont_unroll]] { x; }") == "{ x; }"
    assert build_rdna3_win.strip_orphan_loop_attributes("a [[unroll]]\n   { b; }") == "a { b; }"
    loop = "[[dont_unroll]] for (int i = 0; i < 4; i++) { c; }"
    assert build_rdna3_win.strip_orphan_loop_attributes(loop) == loop


def test_drops():
    assert build_rdna3_win.drops("NR_QPAD=4", ["NR_QPAD"]) is True
    assert build_rdna3_win.drops("NR_QPAD", ["NR_QPAD"]) is True
    assert build_rdna3_win.drops("NR_QPADX=1", ["NR_QPAD"]) is False
    assert build_rdna3_win.drops("NR_C=32", ["NR_C=32"]) is True
    assert build_rdna3_win.drops("NR_C=64", ["NR_C=32"]) is False


def test_replace_once():
    assert build_rdna3_win.replace_once("aXb", "X", "Y", "w") == "aYb"
    try:
        build_rdna3_win.replace_once("aaa", "b", "c", "w")
    except SystemExit:
        pass
    else:
        assert False, "expected SystemExit for 0 occurrences"
    try:
        build_rdna3_win.replace_once("x b y b z", "b", "c", "w")
    except SystemExit:
        pass
    else:
        assert False, "expected SystemExit for 2 occurrences"


def test_patch_sources():
    with tempfile.TemporaryDirectory() as td:
        src = Path(td)
        (src / "fswin_t.comp").write_text("line1\n" + build_rdna3_win.RTE_MODE + "\nline3\n")
        (src / "include").mkdir()
        (src / "include" / "image_input.glsl").write_text(
            "header\n" + "    " + build_rdna3_win.IMAGE_SAMPLE + "\nfooter\n"
        )
        build_rdna3_win.patch_sources(src)
        fswin = (src / "fswin_t.comp").read_text()
        assert build_rdna3_win.RTE_MODE not in fswin
        assert "line1\n" in fswin and "line3\n" in fswin
        image = (src / "include" / "image_input.glsl").read_text()
        assert "#if NR_HALF_RTE" in image
        assert "max(rgba.rgb" in image
        assert build_rdna3_win.IMAGE_SAMPLE in image


def test_edited_glslang():
    calls = []

    def inner(arch, src, defines, out):
        calls.append((arch, src, defines, out))

    wrapper = build_rdna3_win.edited_glslang(inner, {"fswin32"}, [], [])
    wrapper("arch", Path("arch/src/fswin_t.comp"), ["NR_C=32"], Path("x/g_attn.spv"))
    assert calls == []
    wrapper("arch", Path("arch/src/fswin_t.comp"), ["NR_C=32"], Path("x/g_fswin32.spv"))
    assert len(calls) == 1

    calls.clear()
    wrapper2 = build_rdna3_win.edited_glslang(
        inner, set(), ["NR_QPAD", "NR_EDGE_BODIES"], ["NR_QPAD=0"]
    )
    wrapper2(
        "w",
        Path("w/src/fswin_t.comp"),
        ["NR_C=32", "NR_QPAD=4", "NR_EDGE_BODIES=1"],
        Path("out/g_fswin32.spv"),
    )
    assert len(calls) == 1
    assert calls[0][2] == ["NR_C=32", "NR_QPAD=0"]

    calls.clear()
    wrapper2(
        "w",
        Path("linux/shaders/passes/runtime_alpha.comp"),
        ["NR_QPAD=4"],
        Path("out/g_runtime_alpha.spv"),
    )
    assert len(calls) == 1
    assert calls[0][2] == ["NR_QPAD=4"]


def test_retarget():
    path, line = survey_llpc.retarget("C:/a/shaders/g_attn.spv|64|1|0:7:1", "D:/new")
    assert Path(path) == Path("D:/new/g_attn.spv")
    assert line.endswith("|64|1|0:7:1")
    assert line.startswith(str(Path("D:/new/g_attn.spv")))
    path2, _line2 = survey_llpc.retarget(
        "C:/a/shaders/runtime/runtime_alpha.spv|0|1", "D:/new"
    )
    assert Path(path2) == Path("C:/a/shaders/runtime/runtime_alpha.spv")
    path3, _line3 = survey_llpc.retarget("C:/a/shaders/g_attn.spv|64|1|0:7:1", None)
    assert Path(path3) == Path("C:/a/shaders/g_attn.spv")


def test_pop_frames():
    argv = ["x", "--frames", "1080p,1440p", "--model", "m"]
    assert check_rdna3_win.pop_frames(argv) == ["1080p", "1440p"]
    assert argv == ["x", "--model", "m"]
    argv2 = ["x", "--model", "m"]
    before = list(argv2)
    assert check_rdna3_win.pop_frames(argv2) is None
    assert argv2 == before


def test_rdna3_defines():
    with tempfile.TemporaryDirectory() as td:
        p = Path(td) / "rdna3.sh"
        p.write_text(
            "X=1\nNR_PRODUCT_DEFINES=(\n  -DNR_ARCH_RDNA3=1 -DNR_C=32\n  -DNR_FOO\n)\nY=2\n"
        )
        assert check_rdna3_win.rdna3_defines(p) == [
            "-DNR_ARCH_RDNA3=1",
            "-DNR_C=32",
            "-DNR_FOO",
        ]


def _build_dlssnrw1(records):
    index = b""
    off = 0
    for name, payload in records:
        enc = name.encode("ascii")
        index += bytes([len(enc)]) + enc + struct.pack("<QQ", off, len(payload))
        off += len(payload)
    data_start = 16 + len(index)
    header = b"DLSSNRW1" + struct.pack("<II", len(records), data_start)
    return header + index + b"".join(p for _, p in records), data_start


def test_dlssnrw1():
    data, data_start = _build_dlssnrw1(
        [("block0.a", b"\x01\x02\x03"), ("block1.b", b"\x04\x05")]
    )
    entries, ds, index_end = dlssnrw1_to_inventory.read_index(data)
    assert entries == [("block0.a", 0, 3), ("block1.b", 3, 2)]
    assert ds == data_start
    assert index_end == data_start
    assert list(dlssnrw1_to_inventory.record_payloads(data)) == [
        ("block0.a", b"\x01\x02\x03"),
        ("block1.b", b"\x04\x05"),
    ]
    bad, _ = _build_dlssnrw1([("../x", b"\x00")])
    try:
        list(dlssnrw1_to_inventory.record_payloads(bad))
    except ValueError:
        pass
    else:
        assert False, "expected ValueError for unsafe record name"
    try:
        dlssnrw1_to_inventory.read_index(b"NOTMAGIC" + b"\x00" * 16)
    except ValueError:
        pass
    else:
        assert False, "expected ValueError for bad magic"
    body = dlssnrw1_to_inventory.resource_body(b"\x01\x02\x03")
    assert len(body) == 20 + 3 + 20
    assert struct.unpack_from("<QQI", body, 0)[1] == 3
    assert body[20:23] == b"\x01\x02\x03"


def test_needs_host_patch():
    assert build_nr_bridge.needs_host_patch(
        "struct Context {\n    bool device_local_host_visible = false;\n};"
    ) is True
    assert build_nr_bridge.needs_host_patch(
        "struct Context {\n    bool want_luid = false;\n};"
    ) is True
    assert build_nr_bridge.needs_host_patch(
        "struct Context {\n    bool want_luid = false;\n    bool async_compute = false;\n};"
    ) is False


def test_install_nr():
    with tempfile.TemporaryDirectory() as td:
        td = Path(td)
        network = td / "network"
        (network / "temporal").mkdir(parents=True)
        (network / "a.spv").write_bytes(b"\x00\x01\x02")
        (network / "temporal" / "b.spv").write_bytes(b"\x03\x04")
        weights = td / "dlssnr.bin"
        weights.write_bytes(b"W" * 64)
        dest = td / "inst"
        cache = dest / "dlssnr-amd" / "pipeline.cache"
        cache.parent.mkdir(parents=True)
        cache.write_bytes(b"CACHE1234")
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            install_nr.install_nr_data(dest, weights, network)
        out = buf.getvalue()
        assert (dest / "dlssnr-amd" / "shaders" / "a.spv").read_bytes() == b"\x00\x01\x02"
        assert (dest / "dlssnr-amd" / "shaders" / "temporal" / "b.spv").read_bytes() == b"\x03\x04"
        assert (dest / "dlssnr-amd" / "dlssnr.bin").read_bytes() == b"W" * 64
        assert "weights linked" in out or "weights copied" in out
        assert "2 copied" in out
        assert cache.read_bytes() == b"CACHE1234"
        buf2 = io.StringIO()
        with contextlib.redirect_stdout(buf2):
            install_nr.install_nr_data(dest, weights, network)
        out2 = buf2.getvalue()
        assert "0 copied" in out2
        assert "weights unchanged" in out2
        assert cache.read_bytes() == b"CACHE1234"
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                install_nr.install_nr_data(td / "inst2", td / "nope.bin", network)
        except SystemExit as e:
            assert e.code == 1
        else:
            assert False, "expected SystemExit(1) for missing weights"


if __name__ == "__main__":
    test_strip_orphan_loop_attributes()
    test_drops()
    test_replace_once()
    test_patch_sources()
    test_edited_glslang()
    test_retarget()
    test_pop_frames()
    test_rdna3_defines()
    test_dlssnrw1()
    test_needs_host_patch()
    test_install_nr()
    print("OK")
