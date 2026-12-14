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
Present timings cover only reported slow frames and failures.
FPS percentiles describe one-second samples. Flip percentiles are already
summarized by the producer and cannot reconstruct a global frame distribution.
CP reports use numeric fields from the last snapshot in each second. cp_reports
counts distinct snapshots. Summary text describes each observed snapshot.
Startup evidence is reported separately, even before the first FPS sample.
It does not change CSV time offsets or count as a GPU event.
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
MESSAGE = re.compile(rb"(?:[A-Z][A-Z0-9_]*\s+)?(pw_pc5_hud: second|alive|memory|PC5 file cache|PC5 pager|"
                     rb"PC5 present|radv/ps5: (?:GPU (?:stall|lost)|stream|checkpoints|point|layout|interlock|shader cache|phases))(?:\s+|$)")
FIELD = re.compile(rb"(?:^|\s)([a-z][a-z0-9_]{0,23})=(-?\d{1,20})(?=\s|$)")
SUD = re.compile(rb"WINE wine-ps5: kstuff SUD (?:off:|enable rc=(-?\d{1,19})(?=\s|$))")
DIRECT_CALLS = re.compile(rb"PC5 game (?:.*\s)?direct_system_calls=([01])(?=\s|$)")
OOM = re.compile(rb"\b(?:out of (?:device |host |video )?memory|outofmemory(?:error|exception)?|"
                 rb"(?:vk_error_)?out_of_(?:device|host)_memory|e_outofmemory|bad_alloc|enomem|"
                 rb"could not allocate memory|failed to allocate memory|memory allocation failed|"
                 rb"ran out of memory|out_of_memory|status_no_memory)\b", re.I)

HUD = ("fps", "frame_us", "gpu", "cpu", "busiest_cpu", "p50_ms", "p95_ms", "p99_ms", "max_us", "over25", "over50")
CACHE = ("views", "reads", "refaults", "evictions", "errors", "fault_us", "slow")
SHADERS = ("hits", "misses", "writes", "failed", "duplicates")
PAGER = ("open_us", "prepare_us", "read_us", "publish_us", "bytes", "first", "open_fail", "read_fail", "calls",
         "remaps", "recycled")
PHASES = ("deps_us", "lock_us", "plan_us", "trace_us", "claim_us", "assemble_us", "agc_us", "parts", "words")
BUFFERS = ("bo_created", "win_pages", "win_maps", "win_fallback", "win_other", "submits", "backing_us", "clear_us")
COUNTERS = {b"alive": ("cpu", ("cpu_ms",)), b"memory": ("dmem", ("dmem_failures",)),
            b"pw_pc5_hud: second": ("buffers", BUFFERS),
            b"PC5 pager": ("pager", PAGER), b"radv/ps5: phases": ("submit", PHASES),
            b"PC5 file cache": ("cache", CACHE), b"radv/ps5: shader cache": ("shader", SHADERS)}
COLUMNS = ("input", "second", *HUD, "cpu_ms_delta", "cpu_interval_ms", "cpu_ms_per_s",
           "resident_kib", "cache_interval_ms", *("cache_" + k + "_delta" for k in CACHE), "cache_worst_us",
           "present_reports", "queue_us", "fence_us", "present_errors", "gpu_stalls", "gpu_lost",
           "gpu_wait_ms", "dmem_failures_delta", "oom_reports", *("shader_" + k + "_delta" for k in SHADERS),
           *(k + "_delta" for k in BUFFERS), "buffers_interval_ms",
           *("pager_" + k + "_delta" for k in PAGER), "pager_interval_ms",
           *("submit_" + k + "_delta" for k in PHASES), "submit_interval_ms", "submit_gap_us")
NS = 1_000_000_000

# RADV queue telemetry. A slot is reused every 64 submissions.
# Preserve the full unsigned 64-bit sequence internally. Never expose reference
# operands, addresses, absolute times or sequence IDs in either output format.
STREAM = b"radv/ps5: stream"
CHECKPOINTS = b"radv/ps5: checkpoints"
LAYOUT = b"radv/ps5: layout"
POINT = b"radv/ps5: point"
INTERLOCK = b"radv/ps5: interlock"
CP_FIELDS = {
    STREAM: ("words", "parts", "streams", "waits"),
    CHECKPOINTS: ("points", "seen", "last", "holes", "internal_waits", "skipped", "stride"),
    LAYOUT: ("conditions", "rejected"),
    INTERLOCK: ("paired", "released", "actual", "expected"),
    POINT: ("index", "seen", "stream", "unit", "packet", "kind", "op", "src", "fn", "ref"),
}
POINT_FIELDS = ("index", "stream", "unit", "packet", "kind", "op", "src", "fn")
CP_COLUMNS = ("cp_reports", *(f"cp_{k}" for tag in (STREAM, CHECKPOINTS, LAYOUT) for k in CP_FIELDS[tag]),
              *(f"cp_{side}_{k}" for side in ("last", "next") for k in POINT_FIELDS),
              "cp_wait_pairs", "cp_wait_before_only", "cp_wait_after_only",
              "cp_wait_both_seen", "cp_wait_neither_seen", "cp_incomplete", "cp_parser_pairs",
              "cp_barrier_observed")
KINDS = {1: "before", 2: "after", 3: "work sample", 4: "unit boundary", 5: "condition", 6: "unit entry"}
FUNCTIONS = {0: "always", 1: "less than", 2: "less than or equal", 3: "equal", 4: "not equal",
             5: "greater than or equal", 6: "greater than"}
SOURCES = {0: "unclassified", 1: "32-bit release", 2: "timestamp release", 3: "availability",
           4: "query bit", 5: "timestamp high word", 6: "release value mismatch", 7: "queue release"}
WAIT_REG_MEM = 0x3C
WAIT_REG_MEM64 = 0x93


def is_wait(point):
    return (point.get("op") == WAIT_REG_MEM or
            (point.get("op") == WAIT_REG_MEM64 and point.get("src") == 7 and point.get("fn") == 3))


def same_wait(before, after):
    """Require both points to belong to the same hardware dependency."""
    keys = ("stream", "packet", "src", "fn", "ref")
    return (before.get("kind") == 1 and after.get("kind") == 2 and
            is_wait(before) and before.get("op") == after.get("op") and
            before.get("unit") == after.get("unit") and
            all(k in before and before[k] == after.get(k) for k in keys))


def decode_snapshot(parts):
    """Interpret a single report. 'last' is the highest observed one-based index."""
    values, points, ambiguous = {}, {}, set()
    interlock = None
    conflicting = False
    for tag, fields in parts:
        if tag == INTERLOCK:
            conflicting |= interlock is not None and interlock != fields
            interlock = fields
        elif tag == POINT:
            index = fields.get("index", 0)
            if 1 <= index <= 1024 and fields.get("seen") in (0, 1):
                if index in points and points[index] != fields:
                    ambiguous.add(index)
                points[index] = fields
        else:
            values.update(fields)
    for index in ambiguous:
        del points[index]

    result = {"cp_" + key: value for key, value in values.items()}
    result["cp_incomplete"] = 1
    count, last = values.get("points"), values.get("last")
    seen, holes = values.get("seen"), values.get("holes")
    if count is None or last is None or count > 1024 or last > count:
        return result
    if seen is not None and (seen > last or (seen == 0 and last != 0) or
                             (holes is not None and seen + holes != last)):
        return result
    if any(i > count or (i > last and p["seen"]) or (i == last and not p["seen"])
           or (i < last and holes == 0 and not p["seen"]) for i, p in points.items()):
        return result
    complete = not ambiguous and seen is not None and holes is not None
    for side, index in (("last", last), ("next", last + 1)):
        if 1 <= index <= count:
            point = points.get(index, {})
            if not {"kind", "op", "packet", "stream"} <= point.keys():
                complete = False
                continue
            if point["kind"] in (1, 2) and (not is_wait(point) or
                                           not {"src", "fn", "ref"} <= point.keys()):
                complete = False
            for k in POINT_FIELDS:
                if k in point:
                    result[f"cp_{side}_{k}"] = point[k]
    pairs = [(p, points[i + 1]) for i, p in points.items()
             if i + 1 in points and same_wait(p, points[i + 1])]
    result["cp_wait_pairs"] = len(pairs)
    result["cp_parser_pairs"] = sum(p["op"] == WAIT_REG_MEM64 for p, _ in pairs)
    for name, before, after in (("before_only", 1, 0), ("after_only", 0, 1),
                                ("both_seen", 1, 1), ("neither_seen", 0, 0)):
        result["cp_wait_" + name] = sum(p["seen"] == before and q["seen"] == after for p, q in pairs)
    if result.get("cp_last_kind") == 1 and result.get("cp_next_kind") == 2:
        complete &= same_wait(points[last], points[last + 1])
    if conflicting:
        complete = False
    elif interlock is not None:
        before, after = points.get(last, {}), points.get(last + 1, {})
        edge = before.get("op") == WAIT_REG_MEM64 and same_wait(before, after)
        if (interlock.get("paired") != int(edge) or interlock.get("released") not in (0, 1)
                or "actual" not in interlock or "expected" not in interlock):
            complete = False
        elif edge:
            matched = interlock["actual"] == interlock["expected"]
            if (not interlock["expected"] or interlock["expected"] != before["ref"]
                    or matched != bool(interlock["released"])):
                complete = False
            elif complete and not holes:
                result["cp_barrier_observed"] = int(matched)
        elif interlock["expected"] or interlock["released"]:
            complete = False
    result["cp_incomplete"] = int(not complete)
    return result


def snapshots(records):
    """Group out-of-order records by submission and a short reporting burst.

    The driver writes a checkpoint header, optional layout, points and stream
    summary back-to-back. A later stall/lost sample can repeat the same markers.
    An isolated snapshot avoids pairing points across time or ring reuse.
    """
    for events in records.values():
        parts, start, header, previous = [], None, None, None
        for record in sorted(events, key=lambda e: e[:2]):
            if record == previous:
                continue
            previous = record
            clock, _, tag, fields = record
            # Identical data in a new header is a new snapshot. An overlapping
            # copy of the original record has the same timestamp and record ID.
            if parts and (clock - start > NS // 2 or (tag == CHECKPOINTS and header is not None)):
                yield header if header is not None else start, decode_snapshot(parts)
                parts, header = [], None
            if not parts:
                start = clock
            if tag == CHECKPOINTS:
                header = clock
            parts.append((tag, fields))
        if parts:
            yield header if header is not None else start, decode_snapshot(parts)


def marker_text(event, side):
    prefix = "cp_" + side + "_"
    kind = event.get(prefix + "kind")
    if kind is None:
        if (side == "last" and event.get("cp_last") == 0) or (
                side == "next" and "cp_last" in event and event["cp_last"] == event.get("cp_points")):
            return "none"
        return "unavailable"
    label = KINDS.get(kind, "unknown kind")
    if kind in (1, 2) and event[prefix + "op"] in (WAIT_REG_MEM, WAIT_REG_MEM64):
        function = FUNCTIONS.get(event.get(prefix + "fn"), "unknown comparison")
        source = SOURCES.get(event.get(prefix + "src"), "unknown source")
        engine = "ME wait" if event[prefix + "op"] == WAIT_REG_MEM else "parser barrier"
        label += f" {engine} ({function}, {source})"
    position = f"stream {event[prefix + 'stream']}, packet {event[prefix + 'packet']}"
    if prefix + "unit" in event:
        position += f", unit {event[prefix + 'unit']}"
    return f"#{event[prefix + 'index']} {label}, {position}"


def checkpoint_report(events):
    for second, event in events:
        fields = "  ".join(f"{k}={event['cp_' + k]}" for k in
                           ("words", "parts", "streams", "waits", "internal_waits", "points", "seen", "last",
                            "holes", "skipped", "conditions", "rejected") if "cp_" + k in event)
        yield f"CP snapshot at second {second}  {fields}"
        yield f"  Last observed marker  {marker_text(event, 'last')}"
        yield f"  Next marker in trace order  {marker_text(event, 'next')}"
        if event.get("cp_wait_pairs"):
            pair_type = "GPU waits" if event.get("cp_parser_pairs") else "ME waits"
            yield (f"  Paired {pair_type}={event['cp_wait_pairs']}  "
                   f"both observed={event['cp_wait_both_seen']}  neither observed={event['cp_wait_neither_seen']}  "
                   f"before observed without after={event['cp_wait_before_only']}  "
                   f"after observed without before={event['cp_wait_after_only']}")
        if "cp_barrier_observed" in event:
            state = "matched" if event["cp_barrier_observed"] else "did not match"
            yield f"  Queue fence {state} the expected release at sampling time."
        if event.get("cp_holes"):
            yield "  Marker order is ambiguous because the recorded sequence has holes."
        if event.get("cp_incomplete"):
            yield "  Incomplete or inconsistent marker data."
    if events:
        yield "CP markers record observed writes. They do not establish completion or the cause of a stall."


def startup_fields(line):
    """Retain only the request and Wine's result, never paths or arbitrary values."""
    if line.startswith(b"WINE wine-ps5: kstuff SUD "):
        match = SUD.match(line)
        if not match:
            return None
        if match[1] is None:
            return {"off": 1}
        rc = int(match[1])
        if -(1 << 63) <= rc < (1 << 63):
            return {"rc": rc}
    elif line.startswith(b"PC5 game "):
        match = DIRECT_CALLS.match(line)
        if match:
            return {"requested": int(match[1])}
    return None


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
            if tag in CP_FIELDS:
                seq = values.get("seq", -1)
                if not 0 <= seq < (1 << 64):
                    continue  # includes the startup banner
                values = {k: values[k] for k in CP_FIELDS[tag] if 0 <= values.get(k, -1) < (1 << 32)}
                if not values:
                    continue
                values["seq"] = seq
            if tag == b"alive" and not any(k in values for k in ("cpu_ms", "shown", "vk_shown")):
                continue
            if tag == b"memory" and "dmem_failures" not in values:
                continue
        elif OOM.search(line):
            tag, values = b"oom", {}
        else:
            values = startup_fields(line)
            if not values:
                continue
            tag = b"startup"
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


def summarize_records(source, events=None, startup=None):
    """Keep one numeric row per observed second, including only measured fields."""
    rows, previous, cp = {}, {}, {}
    min_second = None
    for clock, number, tag, fields in source:
        if tag == b"startup":
            if startup is not None:
                if "requested" in fields:
                    startup.setdefault("requested", fields["requested"])
                elif "off" not in startup and "rc" not in startup:
                    startup.update(fields)
            continue
        if tag == b"alive":
            if startup is not None:
                for key in ("shown", "vk_shown"):
                    if fields.get(key, -1) >= 0:
                        maximum(startup, key, fields[key])
            if "cpu_ms" not in fields:
                continue
        second = clock // NS
        if min_second is None or second < min_second:
            min_second = second
        if tag in CP_FIELDS:
            # Work on a copy. ZIP merging still compares the original record
            # when the generator resumes after yielding its previous item.
            data = fields.copy()
            submission = data.pop("seq")
            cp.setdefault(submission, []).append((clock, number, tag, data))
            continue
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
        if tag in COUNTERS:
            prefix, counters = COUNTERS[tag]
            if prefix == "submit" and fields.get("gap_us", -1) >= 0:
                maximum(row, "submit_gap_us", fields["gap_us"])
            if prefix == "cache":
                if fields.get("resident_kib", -1) >= 0:
                    row["resident_kib"] = fields["resident_kib"]
                if fields.get("worst_us", -1) >= 0:
                    maximum(row, "cache_worst_us", fields["worst_us"])
            for key in counters:
                value = fields.get(key, -1)
                if value < 0:
                    continue
                old = previous.get((prefix, key))
                previous[prefix, key] = clock, value
                if not old or clock <= old[0] or value < old[1]:
                    continue  # initial reading, counter reset or clock discontinuity
                name = prefix + "_" + key if prefix in ("cache", "shader", "pager", "submit") else key
                add(row, name + "_delta", value - old[1])
                if key in ("reads", "cpu_ms", "bo_created", "calls", "parts"):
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

    # Preserve every snapshot in the summary. CSV has one row per second, so it
    # counts snapshots and includes fields from the last one without mixing them.
    for clock, event in sorted(snapshots(cp), key=lambda item: item[0]):
        second = clock // NS
        if events is not None:
            events.append((second - min_second, event))
        row = rows.setdefault(second, {})
        add(row, "cp_reports", 1)
        for field in CP_COLUMNS[1:]:
            row.pop(field, None)
        row.update(event)
    for second in sorted(rows):
        row = rows[second]
        if "cpu_interval_ms" in row:
            row["cpu_ms_per_s"] = row["cpu_ms_delta"] * 1000 / row["cpu_interval_ms"]
        for k in ("cpu_interval_ms", "cache_interval_ms", "buffers_interval_ms", "cpu_ms_per_s",
                  "pager_interval_ms", "submit_interval_ms"):
            if k in row:
                row[k] = round(row[k], 3)
        row["second"] = second - min_second
        yield row


def startup_report(startup):
    if "requested" in startup or "rc" in startup or "off" in startup:
        requested = {1: "on", 0: "off"}.get(startup.get("requested"), "unknown")
        result = "off" if "off" in startup else "unknown"
        if "rc" in startup:
            result = "active" if startup["rc"] == 0 else "unavailable"
            result += f"  rc={startup['rc']}"
        yield f"Direct system calls  requested={requested}  SUD={result}"
    if "shown" in startup or "vk_shown" in startup:
        yield (f"Highest reported frame counters  shown={startup.get('shown', 'n/a')}  "
               f"vk_shown={startup.get('vk_shown', 'n/a')}")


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
    for prefix, label, keys in (("pager", "Pager", PAGER), ("submit", "Host submission", PHASES)):
        measured = [k for k in keys if samples(f"{prefix}_{k}_delta")]
        if measured:
            yield label + " deltas  " + "  ".join(f"{k}={total(f'{prefix}_{k}_delta')}" for k in measured)
    if samples("submit_gap_us"):
        yield f"Longest gap between submissions  {max(samples('submit_gap_us'))/1000:g} ms"
    if any(samples("shader_" + k + "_delta") for k in SHADERS):
        hits = sum(samples("shader_hits_delta"))
        reads = hits + sum(samples("shader_misses_delta"))
        rate = f"{100 * hits / reads:.1f}%" if reads else "n/a"
        split = bool(samples("shader_duplicates_delta"))
        fields = SHADERS if split else SHADERS[:-1]
        yield ("RADV disk cache deltas  " +
               "  ".join(f"{'rejected_or_duplicate' if k == 'failed' and not split else k}={total('shader_' + k + '_delta')}"
                         for k in fields) + f"  read_hit_rate={rate}")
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
                writer = csv.DictWriter(output, fieldnames=COLUMNS + CP_COLUMNS, lineterminator="\n")
                writer.writeheader()
            except (ValueError, OSError):
                print("Cannot create CSV. Choose a new writable file.", file=sys.stderr)
                return 2
        for index, path in enumerate(args.logs, 1):
            try:
                events = []
                startup = {}
                rows = list(summarize_records(read_log(path), events, startup))
            except (OSError, ValueError, RuntimeError, EOFError, zipfile.BadZipFile, zlib.error):
                print(f"Input {index} could not be read as a log or ZIP.", file=sys.stderr)
                failed = True
                continue
            if not rows and not startup:
                print(f"Input {index} contains no recognized PC5 metrics.", file=sys.stderr)
                failed = True
                continue
            print(f"Input {index}", *startup_report(startup), *report(rows), *checkpoint_report(events),
                  sep="\n  ", file=summary)
            if writer:
                for row in rows:
                    writer.writerow(dict(row, input=index))
    return int(failed)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, UnicodeError):
        sys.exit("Unable to write the analysis.")
