import importlib.util
import sys
from pathlib import Path

import numpy as np

TOOL = Path(__file__).resolve().parents[1] / "fsr-frame-dump.py"
WIDTH, HEIGHT, SHIFT = 80, 64, 3


def load_tool():
    spec = importlib.util.spec_from_file_location("fsr_frame_dump", TOOL)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def write_dump(directory: Path) -> None:
    rng = np.random.default_rng(7)
    first = rng.integers(0, 256, (HEIGHT, WIDTH, 4), dtype=np.uint8)
    first[..., 3] = 0
    frames = [first, np.roll(first, SHIFT, axis=1)]
    motion = np.zeros((HEIGHT, WIDTH, 2), np.float16)
    motion[..., 0] = -SHIFT
    depth = np.full((HEIGHT, WIDTH), 0.02, np.float32)
    for index, color in enumerate(frames):
        upscaled = color.copy()
        upscaled[: HEIGHT // 4, :, 3] = 255
        (directory / ("ACUUpscale-frame-in%d.raw" % index)).write_bytes(color.tobytes())
        (directory / ("ACUUpscale-frame-out%d.raw" % index)).write_bytes(upscaled.tobytes())
        (directory / ("ACUUpscale-frame-motion%d.raw" % index)).write_bytes(motion.tobytes())
        (directory / ("ACUUpscale-frame-depth%d.raw" % index)).write_bytes(depth.tobytes())


def run_main(tool, monkeypatch, capsys, *args) -> str:
    monkeypatch.setattr(sys, "argv", ["fsr-frame-dump.py", *args])
    tool.main()
    return capsys.readouterr().out


def test_report_matches_a_known_camera_pan(tmp_path, monkeypatch, capsys):
    tool = load_tool()
    write_dump(tmp_path)
    out = run_main(tool, monkeypatch, capsys, str(tmp_path), str(WIDTH), str(HEIGHT), "--png")
    assert "alpha changed by FSR in 25.0 % of pixels" in out
    assert "measured shift (%d, 0) px vs motion1 mean (%.2f, 0.00)" % (-SHIFT, -SHIFT) in out
    static, warped = (float(v) for v in out.split("no motion ")[1].split(" | motion flipped")[0].split(" | with motion "))
    assert warped < static / 10
    assert (tmp_path / "frame-motion1.png").exists()


def test_selftest_flag_runs_the_builtin_check(monkeypatch, capsys):
    assert "OK fsr-frame-dump selftest" in run_main(load_tool(), monkeypatch, capsys, "--selftest")


def test_load_reads_each_dump_format(tmp_path):
    tool = load_tool()
    write_dump(tmp_path)
    assert tool.load(tmp_path, "in0", WIDTH, HEIGHT).shape == (HEIGHT, WIDTH, 3)
    assert tool.load(tmp_path, "motion0", WIDTH, HEIGHT)[0, 0, 0] == -SHIFT
    assert tool.load(tmp_path, "depth0", WIDTH, HEIGHT)[0, 0] == np.float32(0.02)
