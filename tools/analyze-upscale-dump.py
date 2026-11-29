"""Infer ACU's matrix storage and depth convention from an 'upscale dump' line of ACUUpscale.log.

Usage: analyze-upscale-dump.py ACUUpscale.log   (uses the last dump line)
"""
import re
import sys

import numpy as np


def parse(line: str) -> dict:
    fields = {}
    depth = re.search(r"depth center/tl/tr/bl/br ([^|]+)", line)
    fields["depth"] = [float(v) for v in depth.group(1).split()]
    for name in ("VP", "P", "cam"):
        match = re.search(r"\| %s ([^|]+)" % name, line)
        if match:
            fields[name] = np.array([float(v) for v in match.group(1).split()], dtype=np.float64)
    fov = re.search(r"\| fov ([^ |]+)", line)
    fields["fov"] = float(fov.group(1)) if fov else None
    return fields


def as_matrix(values: np.ndarray, column_major: bool) -> np.ndarray:
    return values.reshape(4, 4).T if column_major else values.reshape(4, 4)


def camera_position(cam: np.ndarray, column_major: bool) -> np.ndarray:
    matrix = as_matrix(cam, column_major)
    return matrix[:3, 3]


def describe(fields: dict) -> None:
    print("depth samples:", fields["depth"])
    print("fov:", fields["fov"])
    for column_major in (True, False):
        vp = as_matrix(fields["VP"], column_major)
        position = camera_position(fields["cam"], column_major)
        clip = vp @ np.append(position, 1.0)
        print("%s storage: camera %s -> clip %s" % ("column-major" if column_major else "row-major", position, clip))
    for column_major in (True, False):
        p = as_matrix(fields["P"], column_major)
        print("P (%s):\n%s" % ("column-major" if column_major else "row-major", np.array2string(p, precision=5)))
    vp = as_matrix(fields["VP"], True)
    inverse = np.linalg.inv(vp)
    position = camera_position(fields["cam"], True)
    for convention, to_ndc in (("standard", lambda d: d), ("reversed", lambda d: 1.0 - d)):
        world = inverse @ np.array([0.0, 0.0, to_ndc(fields["depth"][0]), 1.0])
        world = world[:3] / world[3]
        print("%s depth: center pixel at %s, %.3f units from the camera" % (convention, world, np.linalg.norm(world - position)))


if __name__ == "__main__":
    lines = [l for l in open(sys.argv[1], encoding="utf-8", errors="replace") if "upscale dump:" in l]
    if not lines:
        sys.exit("no 'upscale dump:' line in " + sys.argv[1])
    describe(parse(lines[-1]))
