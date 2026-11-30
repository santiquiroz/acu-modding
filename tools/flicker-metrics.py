# Temporal flicker metrics from WGC frame bursts: which config flickers, where, and with what period.
import sys
from pathlib import Path

import numpy as np
from PIL import Image


def _kept_indices(frames: np.ndarray) -> list:
    keep = []
    for index in range(len(frames)):
        if not keep or not np.array_equal(frames[index], frames[keep[-1]]):
            keep.append(index)
    return keep


def drop_duplicates(frames: np.ndarray) -> tuple:
    keep = _kept_indices(frames)
    return frames[keep], len(frames) - len(keep)


def static_mask(frames: np.ndarray, max_std: float = 2.0) -> np.ndarray:
    return frames.astype(np.float32).std(axis=0) < max_std


def edge_mask(frames: np.ndarray, static: np.ndarray, min_grad: float = 12.0) -> np.ndarray:
    gy, gx = np.gradient(frames.astype(np.float32).mean(axis=0))
    return static & (np.hypot(gy, gx) > min_grad)


def diff_series(frames: np.ndarray, mask: np.ndarray) -> tuple:
    f = frames.astype(np.float32)
    d1 = np.abs(f[1:] - f[:-1])
    d2 = np.abs(f[1:-1] - (f[:-2] + f[2:]) / 2)
    if not mask.any():
        return np.zeros(len(d1), np.float32), np.zeros(len(d2), np.float32)
    return d1[:, mask].mean(axis=1), d2[:, mask].mean(axis=1)


def dominant_period(series: np.ndarray, lags: tuple = (2, 3, 4, 5, 6)) -> tuple:
    series = np.asarray(series, dtype=np.float64)
    if series.size < 2 * max(lags):
        return (0, 0.0)
    centered = series - series.mean()
    zero = float(centered @ centered)
    if zero == 0:
        return (0, 0.0)
    scores = [float(centered[:-lag] @ centered[lag:]) / zero for lag in lags]
    best = int(np.argmax(scores))
    return int(lags[best]), scores[best]


def hot_window(std_map: np.ndarray, mask: np.ndarray, size: tuple = (180, 320)) -> tuple:
    scored = np.asarray(std_map * mask, dtype=np.float64)
    height, width = size
    integral = np.zeros((scored.shape[0] + 1, scored.shape[1] + 1))
    integral[1:, 1:] = scored.cumsum(axis=0).cumsum(axis=1)
    sums = integral[height:, width:] - integral[:-height, width:] - integral[height:, :-width] + integral[:-height, :-width]
    row, col = np.unravel_index(int(np.argmax(sums)), sums.shape)
    return int(row), int(col)


def _mean(series: np.ndarray) -> float:
    return float(series.mean()) if series.size else 0.0


def analyze(frames: np.ndarray, stamps: np.ndarray, static: np.ndarray, edges: np.ndarray) -> dict:
    keep = _kept_indices(frames)
    kept = frames[keep]
    span = float(stamps[keep[-1]] - stamps[keep[0]]) if len(keep) > 1 else 0.0
    static_d1, static_d2 = diff_series(kept, static)
    edge_d1, edge_d2 = diff_series(kept, edges)
    period, period_ac = dominant_period(edge_d1)
    return {"frames": len(kept), "dup": len(frames) - len(keep),
            "fps": (len(kept) - 1) / span if span > 0 else 0.0,
            "static_d1": _mean(static_d1), "static_d2": _mean(static_d2),
            "edge_d1": _mean(edge_d1), "edge_d2": _mean(edge_d2),
            "period": period, "period_ac": period_ac}


def main(directory) -> None:
    directory = Path(directory)
    off_path = directory / "off.npz"
    if not off_path.exists():
        print("missing %s" % off_path, file=sys.stderr)
        sys.exit(2)
    with np.load(off_path) as data:
        off_frames = data["frames"]
    reference, _ = drop_duplicates(off_frames)
    static = static_mask(reference)
    edges = edge_mask(reference, static)
    for path in sorted(directory.glob("*.npz"), key=lambda p: (p.stem != "off", p.stem)):
        label = path.stem
        with np.load(path) as data:
            frames, stamps = data["frames"], data["stamps"]
        if frames.shape[1:] != off_frames.shape[1:]:
            print("%s skipped: shape %s != %s" % (label, frames.shape[1:], off_frames.shape[1:]))
            continue
        result = analyze(frames, stamps, static, edges)
        print("%s frames=%d dup=%d fps=%.3f static_d1=%.3f static_d2=%.3f edge_d1=%.3f edge_d2=%.3f period=%d(ac=%.3f)"
              % (label, result["frames"], result["dup"], result["fps"], result["static_d1"], result["static_d2"],
                 result["edge_d1"], result["edge_d2"], result["period"], result["period_ac"]))
        kept, _ = drop_duplicates(frames)
        std = kept.astype(np.float32).std(axis=0)
        Image.fromarray(np.clip(std * 20, 0, 255).astype(np.uint8)).save(directory / ("%s-std.png" % label))
        top, left = hot_window(std, static)
        tiles = kept[:6, top:top + 180, left:left + 320]
        tiles = np.concatenate([tiles] + [tiles[-1:]] * (6 - len(tiles)))
        Image.fromarray(np.concatenate(tiles, axis=1)).save(directory / ("%s-strip.png" % label))


if __name__ == "__main__":
    main(sys.argv[1])
