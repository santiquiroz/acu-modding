import contextlib
import importlib.util
import io
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image

TOOL = Path(__file__).resolve().parents[1] / "flicker-metrics.py"
FRAMES, HEIGHT, WIDTH = 40, 64, 96
MAIN_HEIGHT, MAIN_WIDTH = 200, 320


def load_tool():
    spec = importlib.util.spec_from_file_location("flicker_metrics", TOOL)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def patch_mask(height=HEIGHT, width=WIDTH):
    mask = np.zeros((height, width), bool)
    mask[8:24, 8:24] = True
    return mask


def write_burst(directory: Path, label: str, frames: np.ndarray) -> None:
    stamps = np.arange(len(frames)) / 60.0
    np.savez(directory / ("%s.npz" % label), frames=frames, stamps=stamps)


def metric(line: str, name: str) -> float:
    for token in line.split():
        key, _, value = token.partition("=")
        if key == name:
            return float(value)
    raise AssertionError(line)


def line_for(output: str, label: str) -> str:
    return next(v for v in output.splitlines() if v.startswith(label + " "))


def test_drop_duplicates_removes_repeated_frames():
    tool = load_tool()
    dark = np.zeros((4, 4), np.uint8)
    bright = np.ones((4, 4), np.uint8)
    frames = np.array([dark, dark, bright, bright, dark])
    kept, dropped = tool.drop_duplicates(frames)
    assert len(kept) == 3 and dropped == 2
    assert kept.dtype == frames.dtype
    assert np.array_equal(kept[0], dark) and np.array_equal(kept[1], bright) and np.array_equal(kept[2], dark)


def test_alternating_patch_scores_high_d2_inside_and_zero_outside():
    tool = load_tool()
    static = np.full((FRAMES, HEIGHT, WIDTH), 100, np.uint8)
    assert tool.static_mask(static).all()
    frames = static.copy()
    frames[::2, 8:24, 8:24] = 140
    frames[1::2, 8:24, 8:24] = 60
    _, inside = tool.diff_series(frames, patch_mask())
    assert inside.mean() > 30
    _, outside = tool.diff_series(frames, ~patch_mask())
    assert outside.mean() == 0


def test_period_three_toggle_reports_lag_three():
    tool = load_tool()
    frames = np.full((FRAMES, HEIGHT, WIDTH), 100, np.uint8)
    for tick in range(0, FRAMES, 3):
        frames[tick, 8:24, 8:24] = 140
    d1, _ = tool.diff_series(frames, patch_mask())
    lag, _ = tool.dominant_period(d1)
    assert lag == 3


def test_constant_or_short_series_has_no_period():
    tool = load_tool()
    assert tool.dominant_period(np.zeros(20)) == (0, 0.0)
    assert tool.dominant_period(np.ones(30)) == (0, 0.0)
    assert tool.dominant_period(np.arange(5, dtype=float)) == (0, 0.0)


def test_hot_window_finds_the_bright_block():
    tool = load_tool()
    std = np.zeros((HEIGHT, WIDTH), np.float32)
    std[30:50, 50:80] = 1.0
    found = tool.hot_window(std, np.ones((HEIGHT, WIDTH), bool), size=(20, 30))
    assert found == (30, 50)


def test_main_reports_flicker_and_writes_pngs():
    tool = load_tool()
    with tempfile.TemporaryDirectory() as tmp:
        directory = Path(tmp)
        write_burst(directory, "off", np.full((FRAMES, MAIN_HEIGHT, MAIN_WIDTH), 100, np.uint8))
        flick = np.full((FRAMES, MAIN_HEIGHT, MAIN_WIDTH), 100, np.uint8)
        flick[::2, 10:26, 10:26] = 140
        flick[1::2, 10:26, 10:26] = 60
        write_burst(directory, "flick", flick)
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            tool.main(str(directory))
        output = out.getvalue()
        assert output.splitlines()[0].startswith("off ")
        off_d2 = metric(line_for(output, "off"), "static_d2")
        flick_d2 = metric(line_for(output, "flick"), "static_d2")
        assert off_d2 == 0.0 and flick_d2 > off_d2
        for label in ("off", "flick"):
            assert (directory / ("%s-std.png" % label)).exists()
            strip = directory / ("%s-strip.png" % label)
            assert strip.exists()
            with Image.open(strip) as img:
                assert img.size == (1920, 180)


def test_main_without_off_exits_2():
    tool = load_tool()
    with tempfile.TemporaryDirectory() as tmp:
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            try:
                tool.main(tmp)
            except SystemExit as exc:
                assert exc.code == 2
            else:
                raise AssertionError("expected SystemExit")
        assert (out.getvalue() + err.getvalue()).strip() != ""


def test_main_skips_mismatched_shapes():
    tool = load_tool()
    with tempfile.TemporaryDirectory() as tmp:
        directory = Path(tmp)
        write_burst(directory, "off", np.full((FRAMES, MAIN_HEIGHT, MAIN_WIDTH), 100, np.uint8))
        write_burst(directory, "small", np.zeros((FRAMES, 32, 48), np.uint8))
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            tool.main(str(directory))
        assert "skipped: shape" in line_for(out.getvalue(), "small")
        assert not (directory / "small-std.png").exists()
        assert not (directory / "small-strip.png").exists()


if __name__ == "__main__":
    test_drop_duplicates_removes_repeated_frames()
    test_alternating_patch_scores_high_d2_inside_and_zero_outside()
    test_period_three_toggle_reports_lag_three()
    test_constant_or_short_series_has_no_period()
    test_hot_window_finds_the_bright_block()
    test_main_reports_flicker_and_writes_pngs()
    test_main_without_off_exits_2()
    test_main_skips_mismatched_shapes()
    print("OK")
