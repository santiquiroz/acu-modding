import argparse
import csv
import os
import sys
import tempfile

SAMPLE_FIELDS = ("unix_ms", "pid", "io_read_bytes", "io_read_ops", "io_other_bytes", "cpu_ms",
                 "top_thread_pct", "busy_threads", "ws_mb", "private_mb", "disk_read_Bps",
                 "sys_cpu_pct", "gpu_3d_pct", "gpu_compute_pct")
NUMERIC_FIELDS = ("unix_ms",) + SAMPLE_FIELDS[2:]


def load_samples(path):
    with open(path, "r", encoding="utf-8", newline="") as handle:
        rows = list(csv.DictReader(handle))
    samples = []
    for row in rows:
        sample = {name: float(row[name]) if row.get(name) else None for name in NUMERIC_FIELDS}
        sample["process"] = (row.get("pid") or "").strip() != "0" and sample["io_read_bytes"] is not None
        samples.append(sample)
    # Sorted so window, pair and cumulative-counter logic can assume time order.
    return sorted(samples, key=lambda row: row["unix_ms"])


def load_events(path):
    with open(path, "r", encoding="utf-8", newline="") as handle:
        pairs = [line.rstrip("\r\n").split(",", 1) for line in handle if line.strip()]
    return [(float(time), name) for time, name in pairs]


def load_inputs(directory):
    return (load_samples(os.path.join(directory, "samples.csv")),
            load_events(os.path.join(directory, "events.csv")))


def event_time(events, name):
    matches = [time for time, event_name in events if event_name == name]
    if not matches:
        raise KeyError(name)
    return matches[0]


def mean(values):
    return sum(values) / len(values) if values else 0.0


def known_values(rows, key):
    return [row[key] for row in rows if row[key] is not None]


def last_known(rows, key):
    # Missing cells are skipped so one gap does not blank a whole phase.
    values = known_values(rows, key)
    return values[-1] if values else ""


def ws_text(value):
    return "" if value == "" else f"{value:.0f}"


def counter_deltas(rows, process, ta, tb):
    if not process:
        return 0.0, 0.0
    before = [row for row in rows if row["process"] and row["unix_ms"] < ta]
    base = before[-1] if before else {"io_read_bytes": 0.0, "cpu_ms": 0.0}
    last = process[-1]
    cpu = (last["cpu_ms"] or 0.0) - (base["cpu_ms"] or 0.0)
    return (last["io_read_bytes"] - base["io_read_bytes"]) / 1e6, cpu / (tb - ta)


def phase_stats(rows, ta, tb):
    window = [row for row in rows if ta <= row["unix_ms"] < tb]
    process = [row for row in window if row["process"]]
    logical, cores = counter_deltas(rows, process, ta, tb)
    tops = known_values(process, "top_thread_pct")
    disk = sum((current["disk_read_Bps"] or 0.0) * (current["unix_ms"] - previous["unix_ms"]) / 1000.0
               for previous, current in zip(window, window[1:]))
    return {"logical": logical, "cores": cores, "physical": disk / 1e6,
            "top_avg": mean(tops), "top_max": max(tops, default=0.0),
            "top_pct": 100.0 * mean([value >= 90 for value in tops]),
            "sys": mean(known_values(window, "sys_cpu_pct")),
            "gpu3d": mean(known_values(process, "gpu_3d_pct")),
            "ws": last_known(process, "ws_mb")}


def phase_line(a, b, ms, stats):
    return (f"{a:>14} -> {b:<14} {ms / 1000:6.1f}s"
            f"  logical {stats['logical']:8.1f} MB  physical {stats['physical']:7.1f} MB"
            f"  cores {stats['cores']:5.2f}"
            f"  top thread avg {stats['top_avg']:5.1f} max {stats['top_max']:5.1f}"
            f" >=90% {stats['top_pct']:3.0f}%"
            f"  sys {stats['sys']:5.1f}%  gpu3d {stats['gpu3d']:5.1f}%"
            f"  ws {ws_text(stats['ws'])} MB")


def phase_lines(rows, events):
    return [phase_line(a, b, tb - ta, phase_stats(rows, ta, tb))
            for (ta, a), (tb, b) in zip(events, events[1:])
            if any(ta <= row["unix_ms"] < tb for row in rows)]


def series_samples(rows, from_ms, to_ms):
    return [row for row in rows if row["process"] and from_ms - 1000 <= row["unix_ms"] <= to_ms]


def bucket_stats(chunk, eligible, from_ms):
    first, last = chunk[0], chunk[-1]
    span = last["unix_ms"] - first["unix_ms"]
    read = last["io_read_bytes"] - first["io_read_bytes"]
    cpu = (last["cpu_ms"] or 0.0) - (first["cpu_ms"] or 0.0)
    # Nominal one-second window ending at the bucket close, so stats do not depend on pair grouping.
    nominal = [row for row in eligible if last["unix_ms"] - 1000 < row["unix_ms"] <= last["unix_ms"]]
    return {"time": (last["unix_ms"] - from_ms) / 1000.0,
            "read": read / span * 1000.0 / 1e6 if span else 0.0,
            "disk": mean(known_values(nominal, "disk_read_Bps")) / 1e6,
            "cores": cpu / span if span else 0.0,
            "top": max(known_values(nominal, "top_thread_pct"), default=0.0),
            "busy": max(known_values(nominal, "busy_threads"), default=0.0),
            "gpu": mean(known_values(nominal, "gpu_3d_pct")),
            "ws": last_known(nominal, "ws_mb")}


def series_buckets(eligible, from_ms):
    buckets, chunk, close = [], eligible[:1], from_ms + 1000
    for row in eligible[1:]:
        chunk.append(row)
        if row["unix_ms"] >= close:
            buckets.append(bucket_stats(chunk, eligible, from_ms))
            chunk, close = [row], row["unix_ms"] + 1000
    return buckets


def read_quantiles(samples, from_ms):
    first = samples[0]["io_read_bytes"] if samples else 0.0
    total = (samples[-1]["io_read_bytes"] - first) if samples else 0.0
    times = []
    for percent in (50, 90, 99):
        hits = [row for row in samples if row["io_read_bytes"] - first >= total * percent / 100.0]
        times.append((hits[0]["unix_ms"] - from_ms) / 1000.0 if total > 0 and hits else None)
    return (total / 1e6, *times)


def quantile_text(value):
    return "None" if value is None else f"{value:.3f}"


def series_lines(rows, from_ms, to_ms):
    eligible = series_samples(rows, from_ms, to_ms)
    total, t50, t90, t99 = read_quantiles(eligible, from_ms)
    lines = [(f"+{bucket['time']:5.1f}s read {bucket['read']:7.1f} MB/s"
              f" disk {bucket['disk']:7.1f} MB/s cores {bucket['cores']:4.2f}"
              f" top {bucket['top']:5.1f} busy {bucket['busy']:3.0f}"
              f" gpu {bucket['gpu']:4.0f}% ws {ws_text(bucket['ws'])}")
             for bucket in series_buckets(eligible, from_ms)]
    return lines + [f"total {total:.0f} MB  t50 {quantile_text(t50)} t90 {quantile_text(t90)}"
                    f" t99 {quantile_text(t99)} window {(to_ms - from_ms) / 1000:.3f}"]


def write_synthetic_dir(directory):
    # Machine-only row (pid 0) first, as the sampler writes before the game process exists.
    rows = [{"unix_ms": 999_750, "pid": 0, "disk_read_Bps": 0, "sys_cpu_pct": 40}]
    for index, time in enumerate(range(1_000_000, 1_020_000, 250)):
        read = min(max(time - 1_012_000, 0) // 250 * 25_000_000, 400_000_000)
        growing = 1_012_000 <= time < 1_016_000
        rows.append({"unix_ms": time, "pid": 1, "io_read_bytes": read, "io_read_ops": 0,
                     "io_other_bytes": 0, "cpu_ms": 500 * (index + 1), "top_thread_pct": 95,
                     "busy_threads": 1, "ws_mb": 1000, "private_mb": 50,
                     "disk_read_Bps": 100_000_000 if growing else 0,
                     "sys_cpu_pct": 40, "gpu_3d_pct": 50, "gpu_compute_pct": 0})
    with open(os.path.join(directory, "samples.csv"), "w", encoding="utf-8", newline="") as handle:
        writer = csv.writer(handle)
        writer.writerow(SAMPLE_FIELDS)
        writer.writerows([[row.get(name, "") for name in SAMPLE_FIELDS] for row in rows])
    with open(os.path.join(directory, "events.csv"), "w", encoding="utf-8", newline="") as handle:
        handle.write("1000000,start\n1010000,load\n1020000,end\n")


def verify_outputs(rows, events):
    start, load, end = (event_time(events, name) for name in ("start", "load", "end"))
    before, growth = phase_stats(rows, start, load), phase_stats(rows, load, end)
    samples = series_samples(rows, load, end)
    total, t50, _, t99 = read_quantiles(samples, load)
    bucket = next((item for item in series_buckets(samples, load) if abs(item["time"] - 4.0) < 0.01), {})
    checks = [("start->load logical MB", before["logical"], 0.0, 0.01),
              ("load->end logical MB", growth["logical"], 400.0, 0.01),
              ("start->load cores", before["cores"], 2.0, 0.01),
              ("load->end cores", growth["cores"], 2.0, 0.01),
              ("start->load top >=90%", before["top_pct"], 100.0, 0.0),
              ("load->end top >=90%", growth["top_pct"], 100.0, 0.0),
              ("series total MB", total, 400.0, 0.01),
              ("series t50 s", t50, 4.0, 0.26),
              ("series t99 s", t99, 6.0, 0.26),
              ("bucket +4.0s read MB/s", bucket.get("read"), 100.0, 0.01),
              ("bucket +4.0s disk MB/s", bucket.get("disk"), 100.0, 0.01)]
    for label, actual, expected, tolerance in checks:
        if actual is None or abs(actual - expected) > tolerance:
            raise AssertionError(f"{label}: got {actual}, expected {expected} +/- {tolerance}")


def run_selftest():
    try:
        with tempfile.TemporaryDirectory() as directory:
            write_synthetic_dir(directory)
            rows, events = load_inputs(directory)
        verify_outputs(rows, events)
    except Exception as error:
        print(f"acu-load-report selftest: FAIL: {type(error).__name__}: {error}", file=sys.stderr)
        return 1
    print("acu-load-report selftest: OK")
    return 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--selftest", action="store_true")
    commands = parser.add_subparsers(dest="command")
    commands.add_parser("phases").add_argument("dir")
    series = commands.add_parser("series")
    for name in ("dir", "from_name", "to_name"):
        series.add_argument(name)
    args = parser.parse_args()
    if args.selftest:
        return run_selftest()
    if args.command is None:
        parser.print_help()
        return 0
    rows, events = load_inputs(args.dir)
    if args.command == "phases":
        lines = phase_lines(rows, events)
    else:
        try:
            lines = series_lines(rows, event_time(events, args.from_name), event_time(events, args.to_name))
        except KeyError as error:
            print(f"unknown event: {error.args[0]}", file=sys.stderr)
            return 2
    for line in lines:
        print(line)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
