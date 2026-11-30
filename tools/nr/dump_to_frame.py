# Convert an ACUUpscale RGBA8 frame dump to a 960-wide network-input PNG.
import argparse
import os
import sys

import numpy as np
from PIL import Image

OUT_W = 960


def round_even(x):
    return 2 * int(np.floor(x / 2 + 0.5))


def out_height(width, height):
    return round_even(height * OUT_W / width)


def resample_bilinear(rgb, out_w, out_h):
    height, width, _ = rgb.shape
    sx = (np.arange(out_w) + 0.5) * width / out_w - 0.5
    sy = (np.arange(out_h) + 0.5) * height / out_h - 0.5
    sx = np.clip(sx, 0, width - 1)
    sy = np.clip(sy, 0, height - 1)
    x0 = np.floor(sx).astype(np.int64)
    y0 = np.floor(sy).astype(np.int64)
    x1 = np.minimum(x0 + 1, width - 1)
    y1 = np.minimum(y0 + 1, height - 1)
    fx = (sx - x0).reshape(1, out_w, 1)
    fy = (sy - y0).reshape(out_h, 1, 1)
    src = rgb.astype(np.float64)
    top = src[y0][:, x0] * (1 - fx) + src[y0][:, x1] * fx
    bot = src[y1][:, x0] * (1 - fx) + src[y1][:, x1] * fx
    return np.floor(top * (1 - fy) + bot * fy + 0.5).astype(np.uint8)


def read_rgb(raw_path, width, height):
    data = np.fromfile(raw_path, dtype=np.uint8)
    want = width * height * 4
    if data.size != want:
        raise ValueError(f"{raw_path}: {data.size} bytes, want {want}")
    return data.reshape(height, width, 4)[:, :, :3]


def is_flat(out, min_mean, min_std):
    mean = float(out.mean())
    std = float(out.std())
    if min_mean is not None and mean < min_mean:
        return True, mean, std
    if min_std is not None and std < min_std:
        return True, mean, std
    return False, mean, std


def parse_args(argv):
    p = argparse.ArgumentParser()
    p.add_argument("raw")
    p.add_argument("width", type=int)
    p.add_argument("height", type=int)
    p.add_argument("out")
    p.add_argument("--min-mean", type=float, default=None)
    p.add_argument("--min-std", type=float, default=None)
    return p.parse_args(argv)


def main(argv):
    args = parse_args(argv[1:])
    try:
        rgb = read_rgb(args.raw, args.width, args.height)
    except ValueError as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    out = resample_bilinear(rgb, OUT_W, out_height(args.width, args.height))
    flat, mean, std = is_flat(out, args.min_mean, args.min_std)
    if flat:
        print(f"skip: mean {mean:.1f} std {std:.1f}")
        return 4
    parent = os.path.dirname(args.out)
    if parent:
        os.makedirs(parent, exist_ok=True)
    Image.fromarray(out).save(args.out)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
