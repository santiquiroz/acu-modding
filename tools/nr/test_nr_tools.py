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
import nr_pack
import small_from_ht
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
    with tempfile.TemporaryDirectory() as td:
        p = Path(td) / "t.dlssnrw1"
        nr_pack.write_dlssnrw1(records, p)
        data = p.read_bytes()
    _, data_start, _ = dlssnrw1_to_inventory.read_index(data)
    return data, data_start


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
    try:
        _build_dlssnrw1([("../x", b"\x00")])
    except ValueError:
        pass
    else:
        assert False, "expected ValueError for unsafe record name"
    # The writer refuses unsafe names, so build the bad blob by hand.
    bad_index = bytes([4]) + b"../x" + struct.pack("<QQ", 0, 1)
    bad = b"DLSSNRW1" + struct.pack("<II", 1, 16 + len(bad_index)) + bad_index + b"\x00"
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
    older = "struct Context {\n    bool want_luid = false;\n    bool async_compute = false;\n};"
    assert build_nr_bridge.needs_host_patch(older) is True
    assert build_nr_bridge.has_older_host_patch(older) is True
    previous = older + '\nconst char* gprio_env = std::getenv("NRVK_QUEUE_PRIORITY");'
    assert build_nr_bridge.needs_host_patch(previous) is True
    assert build_nr_bridge.has_older_host_patch(previous) is True
    priority = previous + "\n    std::string queue_priority_request; // empty: high"
    assert build_nr_bridge.needs_host_patch(priority) is True
    assert build_nr_bridge.has_older_host_patch(priority) is True
    assert build_nr_bridge.has_older_host_patch(
        "struct Context {\n    std::string queue_priority_request; // empty: high\n};"
    ) is True
    current = priority + "\n    bool plain = false;"
    assert build_nr_bridge.needs_host_patch(current) is False
    assert build_nr_bridge.has_older_host_patch(current) is False
    assert build_nr_bridge.has_older_host_patch("struct Context {\n};") is False


def test_bridge_dll_name():
    assert build_nr_bridge.bridge_dll_name("rdna3") == "acu_nr_bridge.dll"
    assert build_nr_bridge.bridge_dll_name("rdna4") == "acu_nr_bridge-rdna4.dll"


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


def test_write_dlssnrw1():
    records = [("block0.a", b"\x01\x02\x03"), ("block1.b", b"\x04\x05")]
    with tempfile.TemporaryDirectory() as td:
        p = Path(td) / "t.dlssnrw1"
        nr_pack.write_dlssnrw1(records, p)
        data = p.read_bytes()
    entries, data_start, index_end = dlssnrw1_to_inventory.read_index(data)
    assert entries == [("block0.a", 0, 3), ("block1.b", 3, 2)]
    assert data_start == index_end
    assert list(dlssnrw1_to_inventory.record_payloads(data)) == records
    with tempfile.TemporaryDirectory() as td:
        p = Path(td) / "t.dlssnrw1"
        try:
            nr_pack.write_dlssnrw1([("a", b"\x00"), ("a", b"\x01")], p)
        except ValueError:
            pass
        else:
            assert False, "expected ValueError for duplicate names"
        try:
            nr_pack.write_dlssnrw1([("../x", b"\x00")], p)
        except ValueError:
            pass
        else:
            assert False, "expected ValueError for unsafe names"


def _ht_small_descriptors(small_name="layer", ht_name="layer"):
    ht = {"blocks": [{"index": i, "layers": [{"name": ht_name}]} for i in range(71)]}
    small = {
        "blocks": [
            {"index": s, "layers": [{"name": small_name}]}
            for s in sorted(small_from_ht.SMALL_FROM_HT)
        ]
    }
    return ht, small


def test_small_records():
    ht_desc, small_desc = _ht_small_descriptors()
    ht = {f"block{i}.layer0.layer": b"ht%d" % i for i in range(71)}
    ht["block70.layer0.blend_scale"] = b"blend"
    records = small_from_ht.small_records(ht, ht_desc, small_desc)
    assert [n for n, _ in records[:-1]] == [
        f"block{s}.layer0.layer" for s in sorted(small_from_ht.SMALL_FROM_HT)
    ]
    for name, payload in records[:-1]:
        s = int(name.split(".")[0][len("block"):])
        assert payload == b"ht%d" % small_from_ht.SMALL_FROM_HT[s]
    assert records[-1] == ("block30.layer0.blend_scale", b"blend")
    ht_shifted, small_shifted = _ht_small_descriptors("upsample_shifted", "upsample")
    assert small_from_ht.small_records(ht, ht_shifted, small_shifted) == records
    ht_shifted2, small_plain = _ht_small_descriptors("upsample", "upsample_shifted")
    assert small_from_ht.small_records(ht, ht_shifted2, small_plain) == records
    _, small_other = _ht_small_descriptors("other", "layer")
    try:
        small_from_ht.small_records(ht, ht_desc, small_other)
    except ValueError:
        pass
    else:
        assert False, "expected ValueError for layer name mismatch"
    _, small_two = _ht_small_descriptors()
    small_two["blocks"][0]["layers"].append({"name": "layer"})
    try:
        small_from_ht.small_records(ht, ht_desc, small_two)
    except ValueError:
        pass
    else:
        assert False, "expected ValueError for layer count mismatch"


def test_png_to_frame():
    import numpy as np
    from PIL import Image

    import png_to_frame

    with tempfile.TemporaryDirectory() as td:
        src = Path(td) / "shot.png"
        Image.new("RGBA", (1920, 1080), (100, 150, 200, 255)).save(src)
        dst = Path(td) / "sub" / "frame.png"
        assert png_to_frame.png_to_frame(str(src), str(dst)) == 0
        got = Image.open(dst)
        assert got.size == (960, 540)
        assert got.mode == "RGB"
        assert (np.asarray(got) == (100, 150, 200)).all()
        black = Path(td) / "black.png"
        Image.new("RGB", (1920, 1080), (0, 0, 0)).save(black)
        dst2 = Path(td) / "frame2.png"
        assert png_to_frame.png_to_frame(str(black), str(dst2), min_mean=25) == 4
        assert not dst2.exists()


def test_dump_to_frame():
    import numpy as np

    import dump_to_frame

    rgb = np.array(
        [
            [[0, 0, 0], [100, 0, 0], [200, 0, 0], [255, 0, 0]],
            [[0, 100, 0], [100, 100, 0], [200, 100, 0], [255, 100, 0]],
        ],
        dtype=np.uint8,
    )
    out = dump_to_frame.resample_bilinear(rgb, 2, 1)
    assert out.shape == (1, 2, 3)
    assert out[0, 0].tolist() == [50, 50, 0]
    assert out[0, 1].tolist() == [228, 50, 0]
    const = np.full((3, 5, 3), 200, dtype=np.uint8)
    assert (dump_to_frame.resample_bilinear(const, 4, 2) == 200).all()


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
    test_bridge_dll_name()
    test_install_nr()
    test_write_dlssnrw1()
    test_small_records()
    test_dump_to_frame()
    test_png_to_frame()
    print("OK")
