#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Summarize PC5 performance logs locally, without printing paths or log text.

    py tools/pc5-perf.py early.log late.zip --csv seconds.csv
    python3 tools/pc5-perf.py game.zip --csv -

Each input is independent. A PC5 ZIP may contain overlapping rotated logs.
CSV seconds use whole clock seconds relative to the first metric. Gaps are skipped.
Cumulative counters are differences from the previous report in the same input.
Deltas land in the ending second. They may span several seconds, especially for
older cache reports. Blank fields mean unavailable, including CPU/GPU = -1.
CPU ms/s counts all threads and can exceed 1000. Cache reads are disk misses.
Present timings are only slow or failed reports, not every presented frame.
FPS percentiles describe one-second samples. Flip percentiles are already
summarized by the producer and cannot reconstruct a global frame distribution.
"""
import argparse
import csv
import heapq
import re
import sys
import zipfile
import zlib
from contextlib import ExitStack
from pathlib import Path
from statistics import median

# Accept only named metrics. No paths, game names, identifiers, log payloads,
# absolute clocks, or arbitrary key/value pairs enter the report or the CSV.
RECORD = re.compile(rb"REC\s+seq=(\d{1,20})\s+t=(\d{1,15})(?:\.(\d{1,9}))?\s+")
MESSAGE = re.compile(rb"(?:[A-Z][A-Z0-9_]*\s+)?(pw_pc5_hud: second|alive|memory|PC5 file cache|"
                     rb"PC5 present|radv/ps5: GPU (?:stall|lost))(?:\s+|$)")
FIELD = re.compile(rb"(?:^|\s)([a-z][a-z0-9_]{0,23})=(-?\d{1,20})(?=\s|$)")
OOM = re.compile(rb"\b(?:out of (?:device |host |video )?memory|outofmemory(?:error|exception)?|"
                 rb"(?:vk_error_)?out_of_(?:device|host)_memory|e_outofmemory|bad_alloc|enomem|"
                 rb"could not allocate memory|failed to allocate memory|memory allocation failed|"
                 rb"ran out of memory|out_of_memory|status_no_memory)\b", re.I)

HUD = ("fps", "frame_us", "gpu", "cpu", "busiest_cpu", "p50_ms", "p95_ms", "p99_ms", "max_us", "over25", "over50")
CACHE = ("views", "reads", "refaults", "evictions", "errors", "fault_us", "slow")
COUNTERS = {b"alive": ("cpu", ("cpu_ms",)), b"memory": ("dmem", ("dmem_failures",)),
            b"PC5 file cache": ("cache", CACHE)}
COLUMNS = ("input", "second", *HUD, "cpu_ms_delta", "cpu_interval_ms", "cpu_ms_per_s",
           "resident_kib", "cache_interval_ms", *("cache_" + k + "_delta" for k in CACHE), "cache_worst_us",
           "present_reports", "queue_us", "fence_us", "present_errors", "gpu_stalls", "gpu_lost",
           "gpu_wait_ms", "dmem_failures_delta", "oom_reports")
NS = 1_000_000_000


def records(stream):
    """Yield only numeric telemetry. Bound individual lines even in binary or damaged inputs."""
    while True:
        line = stream.readline(65537)
        if not line:
            return
        if len(line) > 65536:
            while line and not line.endswith(b"\n"):
                line = stream.readline(65537)
            continue
        header = RECORD.match(line.removeprefix(b"\xef\xbb\xbf"))
        if not header:
            continue
        line = header.string[header.end():]
        match = MESSAGE.match(line)
        if match:
            tag = match[1]
            values = {m[1].decode("ascii"): int(m[2]) for m in FIELD.finditer(line, match.end() - 1)}
            if tag == b"alive" and "cpu_ms" not in values:
                continue
            if tag == b"memory" and "dmem_failures" not in values:
                continue
        elif OOM.search(line):
            tag, values = b"oom", {}
        else:
            continue
        clock = int(header[2]) * NS + int((header[3] or b"").ljust(9, b"0"))
        yield clock, int(header[1]), tag, values


def read_log(path):
    """Read rotated parts in timestamp order. No archive content is extracted."""
    with path.open("rb") as source:
        if path.suffix.lower() != ".zip" and not zipfile.is_zipfile(source):
            source.seek(0)
            yield from records(source)
            return
        source.seek(0)
        with zipfile.ZipFile(source) as archive, ExitStack() as streams:
            parts = [info for info in archive.infolist() if not info.is_dir()
                     and info.filename.lower().endswith((".log", ".txt"))
                     and info.filename.rsplit("/", 1)[-1].lower() != "about.txt"]
            # PC5 puts the session logs at the root and game attachments in subfolders.
            logs = [p for p in parts if "/" not in p.filename and p.filename.lower().endswith(".log")]
            parts = logs or parts
            previous = None
            sources = (records(streams.enter_context(archive.open(p))) for p in parts)
            for record in heapq.merge(*sources, key=lambda rec: rec[:2]):
                if record != previous:
                    yield record
                previous = record


def add(row, key, value):
    row[key] = row.get(key, 0) + value


def maximum(row, key, value):
    row[key] = max(row.get(key, 0), value)


def summarize_records(source):
    """Keep one numeric row per observed second, including only measured fields."""
    rows, previous = {}, {}
    min_second = None
    for clock, _, tag, fields in source:
        second = clock // NS
        if min_second is None or second < min_second:
            min_second = second
        row = rows.setdefault(second, {})
        if tag == b"pw_pc5_hud: second":
            for key in HUD:
                value = fields.get(key, -1)
                if value < 0 or (key in ("cpu", "gpu", "busiest_cpu") and value > 100):
                    continue
                if key == "max_us":
                    maximum(row, key, value)
                elif key in ("over25", "over50"):
                    add(row, key, value)
                else:
                    row[key] = value
        elif tag in COUNTERS:
            prefix, counters = COUNTERS[tag]
            if prefix == "cache":
                if fields.get("resident_kib", -1) >= 0:
                    row["resident_kib"] = fields["resident_kib"]
                if fields.get("worst_us", -1) >= 0:
                    maximum(row, "cache_worst_us", fields["worst_us"])
            for key in counters:
                value = fields.get(key, -1)
                if value < 0:
                    continue
                old = previous.get(key)
                previous[key] = clock, value
                if not old or clock <= old[0] or value < old[1]:
                    continue  # initial reading, counter reset or clock discontinuity
                name = "cache_" + key if prefix == "cache" else key
                add(row, name + "_delta", value - old[1])
                if key in ("reads", "cpu_ms"):
                    add(row, prefix + "_interval_ms", (clock - old[0]) / 1_000_000)
        elif tag == b"PC5 present":
            if fields.get("fence_us", -1) >= 0 or fields.get("queue_us", -1) >= 0:
                add(row, "present_reports", 1)
                for key in ("fence_us", "queue_us"):
                    if fields.get(key, -1) >= 0:
                        maximum(row, key, fields[key])
                if "result" in fields:
                    add(row, "present_errors", int(fields["result"] != 0))
        elif tag == b"oom":
            add(row, "oom_reports", 1)
        else:
            add(row, "gpu_lost" if tag.endswith(b"lost") else "gpu_stalls", 1)
            if fields.get("wait_ms", -1) >= 0:
                maximum(row, "gpu_wait_ms", fields["wait_ms"])
        if not row:
            rows.pop(second)

    for second in sorted(rows):
        row = rows[second]
        if "cpu_interval_ms" in row:
            row["cpu_ms_per_s"] = row["cpu_ms_delta"] * 1000 / row["cpu_interval_ms"]
        for k in ("cpu_interval_ms", "cache_interval_ms", "cpu_ms_per_s"):
            if k in row:
                row[k] = round(row[k], 3)
        row["second"] = second - min_second
        yield row


def report(rows):
    """Report nearest-rank tails, arithmetic medians and directly observed maxima."""
    def samples(key):
        return [r[key] for r in rows if key in r]

    def total(key):
        data = samples(key)
        return str(sum(data)) if data else "n/a"

    fps = sorted(samples("fps"))
    if fps:
        def percentile(p):
            return fps[(len(fps) * p - 1) // 100]

        yield (f"FPS ({len(fps)} one-second samples)  p01={percentile(1)}  p05={percentile(5)}  "
               f"median={median(fps):g}  p95={percentile(95)}  p99={percentile(99)}")
    else:
        yield "FPS  n/a"
    if samples("frame_us"):
        frames = samples("frame_us")
        yield f"Mean frame time per second (ms)  median={median(frames)/1000:g}  max={max(frames)/1000:g}"
    pacing = []
    for key in ("p50_ms", "p95_ms", "p99_ms"):
        if samples(key):
            pacing.append(f"{key}={median(samples(key)):g}")
    if pacing:
        yield "Median of reported one-second flip percentiles  " + "  ".join(pacing)
    if samples("max_us"):
        worst = max(rows, key=lambda r: r.get("max_us", -1))
        yield (f"Worst reported flip  {worst['max_us']/1000:g} ms at second {worst['second']}  "
               f"over25={total('over25')}  over50={total('over50')}")
    utilization = []
    for key in ("gpu", "cpu", "busiest_cpu"):
        if samples(key):
            utilization.append(f"{key}={median(samples(key)):g}%")
    if utilization:
        yield "Median load  " + "  ".join(utilization)
    cpu = samples("cpu_ms_per_s")
    if cpu:
        yield (f"Process CPU  {total('cpu_ms_delta')} ms across {len(cpu)} samples  "
               f"median={median(cpu):.1f} ms/s  peak={max(cpu):.1f} ms/s")
    if any(samples("cache_" + k + "_delta") for k in CACHE) or samples("resident_kib") or samples("cache_worst_us"):
        yield ("File cache deltas (reads = misses)  " + "  ".join(f"{k}={total('cache_' + k + '_delta')}" for k in CACHE))
        if samples("resident_kib"):
            yield f"Cache peak resident  {max(samples('resident_kib'))} KiB"
        if samples("cache_worst_us"):
            worst = max(rows, key=lambda r: r.get("cache_worst_us", -1))
            yield f"Worst cache read  {worst['cache_worst_us']/1000:g} ms at second {worst['second']}"
        if any(samples("cache_slow_delta")) or max(samples("cache_worst_us"), default=0) >= 2000:
            yield "Hint  Cache reads of at least 2 ms were reported. Compare their intervals with slow flips."
    if samples("present_reports"):
        waits = [f"max_{k}={max(samples(k))}" for k in ("queue_us", "fence_us") if samples(k)]
        yield (f"Present reports  count={total('present_reports')}  errors={total('present_errors')}  "
               + "  ".join(waits))
        if max(samples("fence_us"), default=0) > 50000:
            yield "Hint  A display fence wait exceeded 50 ms. Compare its second with slow flips and GPU stalls."
    events = [f"{key}={sum(samples(key))}" for key in ("gpu_stalls", "gpu_lost", "oom_reports")]
    if samples("gpu_wait_ms"):
        events.append(f"max_gpu_wait_ms={max(samples('gpu_wait_ms'))}")
    if samples("dmem_failures_delta"):
        events.append(f"dmem_failures_delta={total('dmem_failures_delta')}")
    yield "Observed events  " + "  ".join(events)


class Arguments(argparse.ArgumentParser):
    def error(self, message):
        # argparse's default message can echo file names and unknown options.
        self.exit(2, "Invalid arguments. Run pc5-perf.py --help for usage.\n")


def main(argv=None):
    parser = Arguments(prog="pc5-perf.py", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("logs", nargs="+", type=Path, metavar="LOG", help="PC5 log or ZIP, in comparison order")
    parser.add_argument("--csv", type=Path, metavar="FILE", help="write numeric measurements to a new file, or - for stdout")
    args = parser.parse_args(argv)
    summary = sys.stderr if args.csv == Path("-") else sys.stdout
    failed = False
    with ExitStack() as stack:
        writer = None
        if args.csv:
            try:
                output = sys.stdout if args.csv == Path("-") else stack.enter_context(
                    args.csv.open("x", encoding="utf-8", newline=""))
                writer = csv.DictWriter(output, fieldnames=COLUMNS, lineterminator="\n")
                writer.writeheader()
            except (ValueError, OSError):
                print("Cannot create CSV. Choose a new writable file.", file=sys.stderr)
                return 2
        for index, path in enumerate(args.logs, 1):
            try:
                rows = list(summarize_records(read_log(path)))
            except (OSError, ValueError, RuntimeError, EOFError, zipfile.BadZipFile, zlib.error):
                print(f"Input {index} could not be read as a log or ZIP.", file=sys.stderr)
                failed = True
                continue
            if not rows:
                print(f"Input {index} contains no recognized PC5 metrics.", file=sys.stderr)
                failed = True
                continue
            print(f"Input {index}", *report(rows), sep="\n  ", file=summary)
            if writer:
                for row in rows:
                    writer.writerow(dict(row, input=index))
    return int(failed)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, UnicodeError):
        sys.exit("Unable to write the analysis.")
