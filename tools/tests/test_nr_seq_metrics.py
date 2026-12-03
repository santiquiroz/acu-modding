import contextlib
import importlib.util
import io
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image

TOOL = Path(__file__).resolve().parents[1] / "nr" / "nr_seq_metrics.py"


def load_tool():
    spec = importlib.util.spec_from_file_location("nr_seq_metrics", TOOL)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def test_warp_shift_right():
    tool = load_tool()
    height = width = 20
    previous = np.zeros((height, width, 3), np.float32)
    previous[:, :17] = 100
    shifted = np.zeros((height, width, 3), np.float32)
    shifted[:, 3:] = previous[:, :-3]
    motion = np.zeros((height, width, 2), np.float32)
    motion[..., 0] = -3
    warped, valid = tool.warp(previous, motion)
    assert np.mean(np.abs(warped[valid] - shifted[valid])) < 1e-5


def test_jitter_sign():
    tool = load_tool()
    height = width = 20
    previous = np.zeros((height, width, 3), np.float32)
    previous[:, 5:] = 100
    current = np.zeros((height, width, 3), np.float32)
    current[:, 4:] = 100
    motion = np.zeros((height, width, 2), np.float32)
    warped_plus, plus_valid = tool.warp(previous, motion, (0.5, 0.0), (-0.5, 0.0), 1.0)
    warped_minus, minus_valid = tool.warp(previous, motion, (0.5, 0.0), (-0.5, 0.0), -1.0)
    plus_r = np.abs(current - warped_plus).mean(axis=2)
    minus_r = np.abs(current - warped_minus).mean(axis=2)
    assert float(plus_r[plus_valid].mean()) < 1.0
    assert float(minus_r[minus_valid].mean()) > float(plus_r[plus_valid].mean()) * 10


def test_added_and_ghost():
    tool = load_tool()
    height = width = 20
    empty_motion = np.zeros((height, width, 2), np.float32)
    base = np.full((height, width, 3), 100.0, np.float32)
    result = tool.frame_metrics(base, base, base, base, empty_motion, (0, 0), (0, 0), 1.0)
    assert result["added"] == 0.0

    previous = base.copy()
    current = base.copy()
    current[5:15, 5:15] = 130
    out_previous = previous.copy()
    out_current = current.copy()
    out_current[5:15, 5:15] = 150
    out_previous += 1
    out_current += 1
    result = tool.frame_metrics(previous, current, out_previous, out_current,
                                empty_motion, (0, 0), (0, 0), 1.0)
    assert result["ghost"] >= 1.0


def test_ghost_edit_only_on_changed():
    tool = load_tool()
    height = width = 20
    empty_motion = np.zeros((height, width, 2), np.float32)
    base = np.full((height, width, 3), 100.0, np.float32)
    current = base.copy()
    current[5:15, 5:15] = 130
    out_current = current.copy()
    out_current[5:15, 5:15] += 20
    result = tool.frame_metrics(base, current, base, out_current,
                                empty_motion, (0, 0), (0, 0), 1.0)
    assert result["ghost"] > 1.0


def test_main_gaps_and_count():
    tool = load_tool()
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        dump = root / "dump"
        run = root / "run"
        dump.mkdir()
        run.mkdir()
        width, height = 96, 64
        for index in (0, 1, 3, 4, 5, 9):
            frame = np.full((height, width, 4), 100, np.uint8)
            (dump / ("ACUUpscale-frame-in%d.raw" % index)).write_bytes(frame.tobytes())
            np.zeros((height, width, 2), np.float16).tofile(dump / ("ACUUpscale-frame-motion%d.raw" % index))
            (run / ("out%d.raw" % index)).write_bytes(frame.tobytes())
        assert tool.frame_indices(1, 4, dump, width, height, [run]) == [1, 3, 4]
        with contextlib.redirect_stdout(io.StringIO()):
            tool.main([str(dump), str(width), str(height), str(root / "png"), "off=%s" % run])
        assert (root / "png" / "edit-off.png").exists()


def test_main_short_sequence():
    tool = load_tool()
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        dump = root / "dump"
        run = root / "run"
        dump.mkdir()
        run.mkdir()
        width, height = 96, 64
        for index in range(5):
            frame = np.full((height, width, 4), 100, np.uint8)
            (dump / ("ACUUpscale-frame-in%d.raw" % index)).write_bytes(frame.tobytes())
            np.zeros((height, width, 2), np.float16).tofile(dump / ("ACUUpscale-frame-motion%d.raw" % index))
            (run / ("out%d.raw" % index)).write_bytes(frame.tobytes())
        with contextlib.redirect_stdout(io.StringIO()):
            tool.main([str(dump), str(width), str(height), str(root / "png"), "off=%s" % run])
        assert (root / "png" / "edit-off.png").exists()
        assert Image.open(root / "png" / "strip.png").size[0] == 480 * 3


def test_no_stable_pixels_is_excluded():
    tool = load_tool()
    height = width = 20
    motion = np.zeros((height, width, 2), np.float32)
    previous = np.full((height, width, 3), 50.0, np.float32)
    current = np.full((height, width, 3), 150.0, np.float32)
    result = tool.frame_metrics(previous, current, previous, current + 20,
                                motion, (0, 0), (0, 0), 1.0)
    assert not result["stable"].any() and result["changed"].any()
    for key in ("added", "edit_change", "ghost"):
        assert np.isnan(result[key])
    assert tool.mean([2.0, result["ghost"], 4.0]) == 3.0
    assert tool.p95([result["ghost"], 4.0]) == 4.0
    assert np.isnan(tool.mean([result["ghost"]]))


def test_ghost_without_changed_pixels_is_undefined():
    tool = load_tool()
    motion = np.zeros((20, 20, 2), np.float32)
    base = np.full((20, 20, 3), 100.0, np.float32)
    result = tool.frame_metrics(base, base, base + 5, base + 5, motion, (0, 0), (0, 0), 1.0)
    assert result["valid"].all()
    assert np.isnan(result["ghost"])


def test_edit_image_after_gap():
    tool = load_tool()
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        dump = root / "dump"
        run = root / "run"
        dump.mkdir()
        run.mkdir()
        width, height = 96, 64
        for index in (0, 1, 3):
            frame = np.full((height, width, 4), 100, np.uint8)
            (dump / ("ACUUpscale-frame-in%d.raw" % index)).write_bytes(frame.tobytes())
            np.zeros((height, width, 2), np.float16).tofile(dump / ("ACUUpscale-frame-motion%d.raw" % index))
            (run / ("out%d.raw" % index)).write_bytes((frame + 10).tobytes())
        with contextlib.redirect_stdout(io.StringIO()):
            tool.main([str(dump), str(width), str(height), str(root / "png"), "up=%s" % run])
        with Image.open(root / "png" / "edit-up.png") as image:
            assert image.size == (960, 270)
            assert image.getpixel((10, 10)) == (168, 168, 168)
            assert image.getpixel((490, 10)) == (168, 168, 168)


def test_truncated_motion_excludes_frame():
    tool = load_tool()
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        dump = root / "dump"
        run = root / "run"
        dump.mkdir()
        run.mkdir()
        width, height = 96, 64
        for index in range(4):
            frame = np.full((height, width, 4), 100, np.uint8)
            (dump / ("ACUUpscale-frame-in%d.raw" % index)).write_bytes(frame.tobytes())
            np.zeros((height, width, 2), np.float16).tofile(dump / ("ACUUpscale-frame-motion%d.raw" % index))
            (run / ("out%d.raw" % index)).write_bytes(frame.tobytes())
        motion = dump / "ACUUpscale-frame-motion2.raw"
        motion.write_bytes(motion.read_bytes()[:-3])
        assert tool.available_frames(dump, width, height, [run]) == [0, 1, 3]
        with contextlib.redirect_stdout(io.StringIO()):
            tool.main([str(dump), str(width), str(height), str(root / "png"), "off=%s" % run])
        assert (root / "png" / "added-off.png").exists()


def test_main_writes_outputs():
    tool = load_tool()
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        dump = root / "dump"
        run = root / "run"
        out = root / "png"
        dump.mkdir()
        run.mkdir()
        width, height = 96, 64
        for index in range(10):
            frame = np.full((height, width, 4), 100, np.uint8)
            frame[:, :, 3] = 255
            (dump / ("ACUUpscale-frame-in%d.raw" % index)).write_bytes(frame.tobytes())
            motion = np.zeros((height, width, 2), np.float16)
            motion.tofile(dump / ("ACUUpscale-frame-motion%d.raw" % index))
            (run / ("out%d.raw" % index)).write_bytes(frame.tobytes())
        (dump / "jitter.txt").write_text("", encoding="utf-8")
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            tool.main([str(dump), str(width), str(height), str(out), "off=%s" % run,
                       "--first", "0", "--count", "10", "--reuse", "off=2"])
        text = output.getvalue()
        assert text.startswith("self-check r_in:")
        assert "off:" in text
        assert (out / "strip.png").exists()
        assert (out / "edit-off.png").exists()
        assert (out / "added-off.png").exists()


if __name__ == "__main__":
    test_warp_shift_right()
    test_jitter_sign()
    test_added_and_ghost()
    test_ghost_edit_only_on_changed()
    test_main_gaps_and_count()
    test_main_short_sequence()
    test_no_stable_pixels_is_excluded()
    test_ghost_without_changed_pixels_is_undefined()
    test_edit_image_after_gap()
    test_truncated_motion_excludes_frame()
    test_main_writes_outputs()
    print("OK")
