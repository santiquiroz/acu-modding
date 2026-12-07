# Convert a game F12 screenshot PNG to a 960-wide network-input frame PNG.
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import numpy as np
from PIL import Image

import dump_to_frame


def png_to_frame(in_path, out_path, min_mean=None, min_std=None):
    img = Image.open(in_path).convert("RGB")
    w, h = img.size
    rgb = np.asarray(img)
    out = dump_to_frame.resample_bilinear(rgb, 960, dump_to_frame.out_height(w, h))
    flat, mean, std = dump_to_frame.is_flat(out, min_mean, min_std)
    if flat:
        print(f"skip: mean {mean:.1f} std {std:.1f}")
        return 4
    parent = os.path.dirname(out_path)
    if parent:
        os.makedirs(parent, exist_ok=True)
    Image.fromarray(out).save(out_path)
    return 0


def parse_args(argv):
    p = argparse.ArgumentParser()
    p.add_argument("src")
    p.add_argument("dst")
    p.add_argument("--min-mean", type=float, default=None)
    p.add_argument("--min-std", type=float, default=None)
    return p.parse_args(argv)


def main(argv):
    args = parse_args(argv[1:])
    return png_to_frame(args.src, args.dst, args.min_mean, args.min_std)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
