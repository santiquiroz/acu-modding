import argparse
import re
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw


def read_rgba(path, width, height):
    data = np.fromfile(str(path), dtype=np.uint8)
    expected = width * height * 4
    if data.size != expected:
        return None
    return data.reshape(height, width, 4)[..., :3].astype(np.float32)


def read_motion(path, width, height):
    data = np.fromfile(str(path), dtype=np.float16)
    expected = width * height * 2
    if data.size != expected:
        return None
    return data.reshape(height, width, 2).astype(np.float32)


def read_jitter(path):
    result = {}
    if not Path(path).exists():
        return result
    with open(path, "r", encoding="utf-8") as handle:
        for line in handle:
            fields = line.split()
            if len(fields) >= 3:
                result[int(fields[0])] = (float(fields[1]), float(fields[2]))
    return result


def warp(image, motion, jitter_prev=(0.0, 0.0), jitter_cur=(0.0, 0.0), sign=1.0, **kwargs):
    if "jit_sign" in kwargs:
        sign = kwargs["jit_sign"]
    source = np.asarray(image, dtype=np.float32)
    motion = np.asarray(motion, dtype=np.float32)
    height, width = source.shape[:2]
    yy, xx = np.mgrid[0:height, 0:width].astype(np.float32)
    qx = xx + motion[..., 0] + float(sign) * (float(jitter_prev[0]) - float(jitter_cur[0]))
    qy = yy + motion[..., 1] + float(sign) * (float(jitter_prev[1]) - float(jitter_cur[1]))
    x0 = np.floor(qx).astype(np.int32)
    y0 = np.floor(qy).astype(np.int32)
    x1 = x0 + 1
    y1 = y0 + 1
    valid = (qx >= 0) & (qx <= width - 1) & (qy >= 0) & (qy <= height - 1)
    fx = qx - x0
    fy = qy - y0
    safe_x0 = np.clip(x0, 0, width - 1)
    safe_x1 = np.clip(x1, 0, width - 1)
    safe_y0 = np.clip(y0, 0, height - 1)
    safe_y1 = np.clip(y1, 0, height - 1)
    top = source[safe_y0, safe_x0] * (1.0 - fx[..., None]) + source[safe_y0, safe_x1] * fx[..., None]
    bottom = source[safe_y1, safe_x0] * (1.0 - fx[..., None]) + source[safe_y1, safe_x1] * fx[..., None]
    sampled = top * (1.0 - fy[..., None]) + bottom * fy[..., None]
    sampled = np.where(valid[..., None], sampled, 0.0).astype(np.float32)
    return sampled, valid


def residual(current, previous, previous_valid=None):
    value = np.abs(np.asarray(current, dtype=np.float32) - np.asarray(previous, dtype=np.float32))
    return value.mean(axis=2)


def frame_metrics(in_prev, in_cur, out_prev, out_cur, motion, jitter_prev, jitter_cur, sign=1.0):
    warped_in, valid = warp(in_prev, motion, jitter_prev, jitter_cur, sign)
    warped_out, _ = warp(out_prev, motion, jitter_prev, jitter_cur, sign)
    r_in = residual(in_cur, warped_in)
    r_out = residual(out_cur, warped_out)
    stable = valid & (r_in < 6.0)
    changed = valid & (r_in > 24.0)

    edit_cur = out_cur.astype(np.float32) - in_cur.astype(np.float32)
    edit_prev = out_prev.astype(np.float32) - in_prev.astype(np.float32)
    warped_edit, _ = warp(edit_prev, motion, jitter_prev, jitter_cur, sign)
    edit_change_map = np.abs(edit_cur - warped_edit).mean(axis=2)

    edit_change = mean(edit_change_map[stable])
    added = mean((r_out - r_in)[stable])
    changed_edit = mean(np.abs(edit_cur)[changed])
    stable_edit = mean(np.abs(edit_cur)[stable])
    ghost = ghost_ratio(changed_edit, stable_edit)
    return {
        "r_in": r_in,
        "r_out": r_out,
        "valid": valid,
        "stable": stable,
        "changed": changed,
        "edit": edit_cur,
        "edit_change": edit_change,
        "added": added,
        "ghost": ghost,
    }


def finite(values):
    values = np.asarray(values, dtype=np.float64)
    return values[np.isfinite(values)]


def p95(values):
    values = finite(values)
    return float(np.percentile(values, 95)) if values.size else float("nan")


def mean(values):
    values = finite(values)
    return float(values.mean()) if values.size else float("nan")


def ghost_ratio(changed_edit, stable_edit):
    if np.isnan(changed_edit) or np.isnan(stable_edit) or changed_edit == stable_edit == 0.0:
        return float("nan")
    return changed_edit / max(stable_edit, 1e-6)


def available_frames(dump_dir, width, height, run_dirs):
    indices = set()
    pattern = re.compile(r"^ACUUpscale-frame-in(\d+)\.raw$")
    for path in dump_dir.iterdir():
        match = pattern.match(path.name)
        if match:
            index = int(match.group(1))
            motion = dump_dir / ("ACUUpscale-frame-motion%d.raw" % index)
            if (motion.exists() and motion.stat().st_size == width * height * 4
                    and read_rgba(path, width, height) is not None):
                indices.add(index)
    for run_dir in run_dirs:
        out_indices = set()
        for path in run_dir.iterdir():
            match = re.match(r"^out(\d+)\.raw$", path.name)
            if match:
                index = int(match.group(1))
                if (run_dir / ("out%d.raw" % index)).stat().st_size == width * height * 4:
                    out_indices.add(index)
        indices &= out_indices
    return sorted(indices)


def frame_indices(first, count, dump_dir, width, height, run_dirs):
    available = available_frames(dump_dir, width, height, run_dirs)
    selected = [index for index in available if index >= first]
    if count is not None:
        selected = [index for index in selected if index < first + count]
    return selected


def crop_tile(frame, width, height):
    center_x = width // 2
    center_y = int(height * 0.6)
    left = max(0, center_x - 240)
    top = max(0, center_y - 135)
    right = min(width, left + 480)
    bottom = min(height, top + 270)
    left = max(0, right - 480)
    top = max(0, bottom - 270)
    tile = frame[top:bottom, left:right]
    image = Image.fromarray(np.clip(tile, 0, 255).astype(np.uint8), "RGB")
    if image.size != (480, 270):
        canvas = Image.new("RGB", (480, 270), (0, 0, 0))
        canvas.paste(image, (0, 0))
        image = canvas
    return image


def column_block(indices):
    middle = len(indices) // 2
    return indices[middle:middle + 8]


def write_strip(out_dir, input_frames, run_frames, indices, width, height, names):
    block = column_block(indices)
    if not block:
        return
    rows = [("in", [input_frames[index] for index in block])]
    for name in names:
        rows.append((name, [run_frames[name][index] for index in block]))
    strip = Image.new("RGB", (480 * len(block), 270 * len(rows)), (0, 0, 0))
    draw = ImageDraw.Draw(strip)
    for row_index, (name, frames) in enumerate(rows):
        for column, frame in enumerate(frames):
            strip.paste(crop_tile(frame, width, height), (480 * column, 270 * row_index))
        draw.text((8, 270 * row_index + 8), name, fill=(255, 255, 255), stroke_width=1, stroke_fill=(0, 0, 0))
    strip.save(out_dir / "strip.png")


def write_edit_image(out_dir, name, edit_frames, indices, width, height):
    block = column_block(indices)
    strip = Image.new("RGB", (480 * max(1, len(block)), 270), (0, 0, 0))
    for column, index in enumerate(block):
        edit = np.clip(128.0 + 4.0 * edit_frames[index], 0.0, 255.0).astype(np.uint8)
        strip.paste(crop_tile(edit, width, height), (480 * column, 0))
    strip.save(out_dir / ("edit-%s.png" % name))


def write_added_image(out_dir, name, value, width, height):
    grey = np.clip(value * 8.0, 0.0, 255.0).astype(np.uint8)
    grey = np.repeat(grey[..., None], 3, axis=2)
    Image.fromarray(grey, "RGB").save(out_dir / ("added-%s.png" % name))


def parse_args(argv):
    parser = argparse.ArgumentParser()
    parser.add_argument("dump_dir")
    parser.add_argument("width", type=int)
    parser.add_argument("height", type=int)
    parser.add_argument("out_png_dir")
    parser.add_argument("runs", nargs="+")
    parser.add_argument("--first", type=int, default=0)
    parser.add_argument("--count", type=int, default=None)
    parser.add_argument("--jit-sign", type=float, default=1.0)
    parser.add_argument("--reuse", nargs="+", default=[], metavar="name=N")
    return parser


def main(argv=None):
    parser = parse_args(argv)
    args = parser.parse_args(argv)
    dump_dir = Path(args.dump_dir)
    out_dir = Path(args.out_png_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    run_dirs = {}
    for specification in args.runs:
        if "=" not in specification:
            parser.error("run must be name=run_dir")
        name, run_dir = specification.split("=", 1)
        run_dirs[name] = Path(run_dir)

    indices = frame_indices(args.first, args.count, dump_dir, args.width, args.height, list(run_dirs.values()))
    jitter = read_jitter(dump_dir / "jitter.txt")

    input_frames = {}
    motion_frames = {}
    for index in indices:
        input_frames[index] = read_rgba(dump_dir / ("ACUUpscale-frame-in%d.raw" % index), args.width, args.height)
        motion_frames[index] = read_motion(dump_dir / ("ACUUpscale-frame-motion%d.raw" % index), args.width, args.height)

    if len(indices) < 2:
        print("insufficient frames")
        return

    self_values = []
    for sign in (1.0, 0.0, -1.0):
        residuals = []
        for t in indices:
            if t == indices[0]:
                continue
            if t - 1 not in input_frames or t not in input_frames:
                continue
            previous = t - 1
            warped, valid = warp(input_frames[previous], motion_frames[t],
                                 jitter.get(previous, (0.0, 0.0)), jitter.get(t, (0.0, 0.0)), sign)
            r_in = residual(input_frames[t], warped)
            if np.any(valid):
                residuals.append(float(r_in[valid].mean()))
        self_values.append(mean(residuals))
    print("self-check r_in: S=+1 %.2f | S=0 %.2f | S=-1 %.2f" % tuple(self_values))

    reuse = {name: 2 for name in run_dirs}
    for specification in args.reuse:
        if "=" not in specification:
            parser.error("reuse must be name=N")
        name, period = specification.split("=", 1)
        if name in reuse:
            reuse[name] = max(1, int(period))

    run_frames = {}
    for name, run_dir in run_dirs.items():
        frames = {}
        for index in indices:
            frames[index] = read_rgba(run_dir / ("out%d.raw" % index), args.width, args.height)
        run_frames[name] = frames

    for name in run_dirs:
        added = []
        edit_change = []
        ghosts = []
        phases = [[] for _ in range(reuse[name])]
        added_maps = {}
        for t in indices:
            previous = t - 1
            if previous not in input_frames:
                continue
            result = frame_metrics(
                input_frames[previous], input_frames[t],
                run_frames[name][previous], run_frames[name][t],
                motion_frames[t], jitter.get(previous, (0.0, 0.0)), jitter.get(t, (0.0, 0.0)), args.jit_sign)
            added.append(result["added"])
            edit_change.append(result["edit_change"])
            ghosts.append(result["ghost"])
            phases[t % reuse[name]].append(result["added"])
            added_maps[t] = result["r_out"] - result["r_in"]
        middle = indices[len(indices) // 2]
        write_added_image(out_dir, name, added_maps.get(middle, np.zeros((args.height, args.width))), args.width, args.height)
        edit_frames = {t: run_frames[name][t] - input_frames[t] for t in column_block(indices)}
        write_edit_image(out_dir, name, edit_frames, indices, args.width, args.height)
        phase_text = " ".join("%.3f" % mean(values) for values in phases)
        print("%s: added mean %.3f p95 %.3f | edit_change mean %.3f p95 %.3f | ghost mean %.2f p95 %.2f | by phase %s"
              % (name, mean(added), p95(added), mean(edit_change), p95(edit_change),
                 mean(ghosts), p95(ghosts), phase_text))

    write_strip(out_dir, input_frames, run_frames, indices, args.width, args.height, list(run_dirs))


if __name__ == "__main__":
    main(sys.argv[1:])
