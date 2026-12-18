"""Mide grano y temblor sobre las capturas del banco visual.

grano   = energia de alta frecuencia (|imagen - mediana 3x3|), en niveles 0-255.
          El ruido por dither o por un denoiser que no acumula sale aqui; una escena
          con mucho detalle tambien, asi que solo se compara entre capturas del mismo punto.
temblor = diferencia media entre dos capturas seguidas de una escena quieta.
"""
import os
import re
import sys

from PIL import Image, ImageChops, ImageFilter, ImageStat


def load(path):
    return Image.open(path).convert("RGB")


def grain(image):
    smooth = image.filter(ImageFilter.MedianFilter(3))
    return sum(ImageStat.Stat(ImageChops.difference(image, smooth)).mean) / 3


def shake(a, b):
    if a.size != b.size:
        return None
    return sum(ImageStat.Stat(ImageChops.difference(a, b)).mean) / 3


def black(image):
    return sum(ImageStat.Stat(image).mean) / 3 < 2.0


def scenes(folder):
    found = {}
    for name in os.listdir(folder):
        match = re.fullmatch(r"(.+)-(\d)\.png", name)
        if match:
            found.setdefault(match.group(1), {})[int(match.group(2))] = os.path.join(folder, name)
    return dict(sorted(found.items()))


def main(folder):
    print(f"{'escena':28} {'grano':>7} {'temblor':>8}  nota")
    for label, shots in scenes(folder).items():
        if 1 not in shots:
            continue
        first = load(shots[1])
        note = "CAPTURA NEGRA" if black(first) else ""
        second = load(shots[2]) if 2 in shots else None
        move = shake(first, second) if second else None
        print(f"{label:28} {grain(first):7.2f} {('n/a' if move is None else f'{move:8.2f}'):>8}  {note}")


if __name__ == "__main__":
    main(sys.argv[1])
