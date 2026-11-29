# Reads ACUUpscale-frame-{in,out,motion,depth}{0,1}.raw, written when ACUUpscale-dumpframe.txt appears next to the plugin.
import sys
from pathlib import Path

import numpy as np
from PIL import Image


def load(directory: Path, name: str, width: int, height: int) -> np.ndarray:
    raw = (directory / ("ACUUpscale-frame-%s.raw" % name)).read_bytes()
    if name.startswith(("in", "out")):
        return np.frombuffer(raw, np.uint8).reshape(height, width, 4)[..., :3].astype(np.float64)
    if name.startswith("motion"):
        return np.frombuffer(raw, np.float16).reshape(height, width, 2).astype(np.float64)
    return np.frombuffer(raw, np.float32).reshape(height, width).astype(np.float64)


def gray(rgb: np.ndarray) -> np.ndarray:
    return rgb @ np.array([0.299, 0.587, 0.114])


def gradient_energy(image: np.ndarray) -> float:
    g = gray(image)
    return float(np.mean(np.abs(np.diff(g, axis=0))) + np.mean(np.abs(np.diff(g, axis=1))))


def sample_bilinear(image: np.ndarray, x: np.ndarray, y: np.ndarray) -> np.ndarray:
    height, width = image.shape[:2]
    x = np.clip(x, 0, width - 1.001)
    y = np.clip(y, 0, height - 1.001)
    x0, y0 = np.floor(x).astype(int), np.floor(y).astype(int)
    fx, fy = (x - x0)[..., None], (y - y0)[..., None]
    top = image[y0, x0] * (1 - fx) + image[y0, x0 + 1] * fx
    bottom = image[y0 + 1, x0] * (1 - fx) + image[y0 + 1, x0 + 1] * fx
    return top * (1 - fy) + bottom * fy


def reprojection_errors(previous: np.ndarray, current: np.ndarray, motion: np.ndarray) -> tuple:
    height, width = current.shape[:2]
    ys, xs = np.mgrid[0:height, 0:width].astype(np.float64)
    warped = sample_bilinear(previous, xs + motion[..., 0], ys + motion[..., 1])
    flipped = sample_bilinear(previous, xs - motion[..., 0], ys - motion[..., 1])
    return (float(np.abs(gray(previous) - gray(current)).mean()),
            float(np.abs(gray(warped) - gray(current)).mean()),
            float(np.abs(gray(flipped) - gray(current)).mean()))


def measured_shift(previous: np.ndarray, current: np.ndarray) -> tuple:
    # Upper middle of the screen: away from the HUD, which does not move with the camera.
    height, width = current.shape[:2]
    y0, y1, x0, x1 = int(height * 0.07), int(height * 0.5), int(width * 0.5), int(width * 0.97)
    a, b = gray(previous)[y0:y1, x0:x1], gray(current)[y0:y1, x0:x1]
    spectrum = np.fft.fft2(a - a.mean()) * np.conj(np.fft.fft2(b - b.mean()))
    peak = np.fft.ifft2(spectrum / (np.abs(spectrum) + 1e-9)).real
    dy, dx = np.unravel_index(np.argmax(peak), peak.shape)
    dx = dx - a.shape[1] if dx > a.shape[1] // 2 else dx
    dy = dy - a.shape[0] if dy > a.shape[0] // 2 else dy
    return (dx, dy), (y0, y1, x0, x1)


def describe_frame(index: int, frame: dict) -> None:
    source, result = frame["in"], frame["out"]
    print("frame %d: mean rgb in %s out %s | |out-in| %.2f | edges in %.2f out %.2f | in clipped %.1f %% black %.1f %%"
          % (index, source.reshape(-1, 3).mean(0).round(1), result.reshape(-1, 3).mean(0).round(1),
             np.abs(gray(result) - gray(source)).mean(), gradient_energy(source), gradient_energy(result),
             100 * np.mean(gray(source) > 245), 100 * np.mean(gray(source) < 10)))
    motion, depth = frame["motion"], frame["depth"]
    magnitude = np.hypot(motion[..., 0], motion[..., 1])
    print("  motion px mean %.3f max %.2f (x %.3f y %.3f) | depth min %.4f max %.4f mean %.4f"
          % (magnitude.mean(), magnitude.max(), motion[..., 0].mean(), motion[..., 1].mean(), depth.min(), depth.max(), depth.mean()))


def save_pngs(directory: Path, index: int, frame: dict) -> None:
    for name in ("in", "out"):
        Image.fromarray(frame[name].astype(np.uint8)).save(directory / ("frame-%s%d.png" % (name, index)))
    magnitude = np.hypot(frame["motion"][..., 0], frame["motion"][..., 1])
    scaled = np.clip(magnitude / max(magnitude.max(), 1e-6) * 255, 0, 255).astype(np.uint8)
    Image.fromarray(scaled).save(directory / ("frame-motion%d.png" % index))


def selftest() -> None:
    rng = np.random.default_rng(1)
    previous = np.repeat(rng.uniform(0, 255, (64, 80, 1)), 3, axis=2)
    current = np.roll(previous, 3, axis=1)
    motion = np.zeros((64, 80, 2))
    motion[..., 0] = -3.0
    static, warped, flipped = reprojection_errors(previous, current, motion)
    # np.roll wraps 3 of 80 columns around, so the warped error is not zero at the border.
    assert warped < static / 10 and warped < flipped / 10, (static, warped, flipped)
    print("OK fsr-frame-dump selftest")


def alpha_changed(directory: Path, index: int) -> float:
    alphas = [np.frombuffer((directory / ("ACUUpscale-frame-%s%d.raw" % (name, index))).read_bytes(), np.uint8)[3::4]
              for name in ("in", "out")]
    return float(np.mean(alphas[0] != alphas[1]))


def main() -> None:
    if sys.argv[1] == "--selftest":
        selftest()
        return
    directory, width, height = Path(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3])
    frames = [{name: load(directory, name + str(i), width, height) for name in ("in", "out", "motion", "depth")} for i in (0, 1)]
    for index, frame in enumerate(frames):
        describe_frame(index, frame)
        print("  alpha changed by FSR in %.1f %% of pixels" % (100 * alpha_changed(directory, index)))
        if "--png" in sys.argv:
            save_pngs(directory, index, frame)
    static, warped, flipped = reprojection_errors(frames[0]["in"], frames[1]["in"], frames[1]["motion"])
    print("reprojection in0 -> in1: no motion %.2f | with motion %.2f | motion flipped %.2f" % (static, warped, flipped))
    (dx, dy), (y0, y1, x0, x1) = measured_shift(frames[0]["in"], frames[1]["in"])
    motion = frames[1]["motion"][y0:y1, x0:x1].reshape(-1, 2).mean(0)
    print("measured shift (%d, %d) px vs motion1 mean (%.2f, %.2f) in the same area" % (dx, dy, motion[0], motion[1]))


if __name__ == "__main__":
    main()
