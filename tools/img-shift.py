"""Measure the translation between two screenshots in a region, by phase correlation.

Usage: img-shift.py A.png B.png x y w h  ->  prints "dx dy peak" (pixels, B relative to A).
"""
import sys

import numpy as np
from PIL import Image


def load_gray(path: str, box: tuple[int, int, int, int]) -> np.ndarray:
    x, y, w, h = box
    image = Image.open(path).convert("L").crop((x, y, x + w, y + h))
    return np.asarray(image, dtype=np.float64)


def phase_shift(a: np.ndarray, b: np.ndarray) -> tuple[float, float, float]:
    window = np.outer(np.hanning(a.shape[0]), np.hanning(a.shape[1]))
    fa = np.fft.fft2((a - a.mean()) * window)
    fb = np.fft.fft2((b - b.mean()) * window)
    cross = fb * np.conj(fa)
    cross /= np.abs(cross) + 1e-12
    surface = np.abs(np.fft.ifft2(cross))
    py, px = np.unravel_index(np.argmax(surface), surface.shape)
    dy = py - a.shape[0] if py > a.shape[0] // 2 else py
    dx = px - a.shape[1] if px > a.shape[1] // 2 else px
    return float(dx), float(dy), float(surface[py, px])


def edge_bands(path: str, search: int = 128) -> tuple[int, int, int, int]:
    """Width of the smeared bands a viewport shift leaves at the left, right, top and bottom edges.

    A band is a run of near-identical columns (rows) at the edge that ends in a sharp jump.
    """
    image = np.asarray(Image.open(path).convert("L"), dtype=np.float64)
    height, width = image.shape
    rows = image[height // 4: height * 3 // 4]
    columns = image[:, width // 3: width * 2 // 3]

    def band(steps: np.ndarray) -> int:
        edge = int(np.argmax(steps[:search]))
        smeared = edge > 0 and steps[:edge].mean() < 4.0
        return edge + 1 if smeared and steps[edge] > 40.0 else 0

    column_steps = np.abs(np.diff(rows, axis=1)).mean(axis=0)
    row_steps = np.abs(np.diff(columns, axis=0)).mean(axis=1)
    return band(column_steps), band(column_steps[::-1]), band(row_steps), band(row_steps[::-1])


def demo() -> None:
    rng = np.random.default_rng(1)
    base = rng.random((128, 160))
    moved = np.roll(base, (3, -7), axis=(0, 1))
    dx, dy, _ = phase_shift(base, moved)
    assert (dx, dy) == (-7.0, 3.0), (dx, dy)
    shifted = np.zeros((40, 60))
    shifted[:, 5:] = rng.random((40, 55)) * 155 + 100
    Image.fromarray(shifted.astype(np.uint8)).save("_bands_demo.png")
    try:
        assert edge_bands("_bands_demo.png") == (5, 0, 0, 0), edge_bands("_bands_demo.png")
    finally:
        import os
        os.remove("_bands_demo.png")


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--bands":
        print("bands left %d right %d top %d bottom %d" % edge_bands(sys.argv[2]))
        sys.exit(0)
    if len(sys.argv) == 2 and sys.argv[1] == "--demo":
        demo()
        print("OK img-shift demo")
        sys.exit(0)
    box = tuple(int(v) for v in sys.argv[3:7])
    dx, dy, peak = phase_shift(load_gray(sys.argv[1], box), load_gray(sys.argv[2], box))
    print(f"{dx:.0f} {dy:.0f} {peak:.3f}")
