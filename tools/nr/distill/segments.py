"""Student/teacher block segments for distillation (pure: plans and indices only)."""
from __future__ import annotations

import sys
from pathlib import Path
from typing import NamedTuple

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from tools.nr.small_from_ht import SMALL_FROM_HT


class Segment(NamedTuple):
    name: str
    student_blocks: tuple[int, ...]
    teacher_blocks: tuple[int, ...]
    trainable: bool


SEGMENTS = [
    Segment("pre", (0,), (0,), False),
    Segment("enc1", (1, 2), (1, 2, 3, 4), True),
    Segment("enc2", (3, 4), (5, 6, 7, 8), True),
    Segment("enc3", (5, 6), (9, 10, 11, 12, 13, 14), True),
    Segment("enc4", (7, 8), (15, 16, 17, 18, 19, 20, 21, 22), True),
    Segment("split_enc", (9, 10), (23, 24, 25, 26, 27, 28, 29, 30), True),
    Segment("vit", (11, 12, 13, 14, 15, 16, 17, 18), (31, 32, 33, 34, 35, 36, 37, 38), False),
    Segment("dec_in", (19,), (39,), False),
    Segment("split_dec", (20, 21), (40, 41, 42, 43, 44, 45, 46, 47), True),
    Segment("dec4", (22, 23), (48, 49, 50, 51, 52, 53, 54, 55), True),
    Segment("dec3", (24, 25), (56, 57, 58, 59, 60, 61), True),
    Segment("dec2", (26, 27), (62, 63, 64, 65), True),
    Segment("dec1", (28, 29), (66, 67, 68, 69), True),
    Segment("post", (30,), (70,), False),
]


def teacher_index(teacher_plan, student_spec) -> int:
    """Plan index of the teacher layer a student layer learns from."""
    table = {(spec.block, spec.layer): spec.index for spec in teacher_plan}
    return table[(SMALL_FROM_HT[student_spec.block], student_spec.layer)]


def student_range(student_plan, segment) -> tuple[int, int]:
    """Plan slice [start, stop) covering the segment's blocks."""
    indices = [spec.index for spec in student_plan if spec.block in segment.student_blocks]
    start, stop = min(indices), max(indices) + 1
    assert stop - start == len(indices), segment.name
    return start, stop


def seed_indices(net, start: int, stop: int) -> list[int]:
    """Outputs outside [start, stop) the range reads: start - 1 and outside skips."""
    seeds = {start - 1} if start > 0 else set()
    for index in range(start, stop):
        source = net.skip_source[index]
        if source is not None and not start <= source < stop:
            seeds.add(source)
    return sorted(seeds)
