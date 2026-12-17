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
Vulkan batch records count eligible commands. Calls count successful batches.
Replay timing covers sampled host calls including their synchronous tails.
The tail fraction counts sampled calls that included a boundary command.
Wine wait rates count entries per second. Mean durations use completed samples
per kind. Wake latency overlaps alert waits and includes mutex reacquisition.
Wake histogram bins count sampled wakes in disjoint microsecond ranges.
Pager paths use the recording thread's observed-to-begin window. VM wait,
read, joined wait and reacquisition times can overlap each other and Wine
waits. Only the union fields count overlapping intervals once.
Vulkan recorder shares use per-thread counter deltas over observed intervals.
Their wall times can overlap across threads. Recorder ordinals match CPU paths.
Submit CPU and wall times span consecutive submissions by the same thread,
including driver work. Idle and busy refer to queue state at the next submission.
CPU ms/s counts all threads and can exceed 1000. Cache reads are disk misses.
GPU deltas require two complete consecutive RADV reports. Size classes 0, 1,
2 and their combined totals cover the same interval. CPU bounds and earlier
recording overlap the prefix before recording begins. All durations are totals.
Present timings cover only reported slow frames and failures.
FPS percentiles describe one-second samples. Exact flip statistics use complete
HUD reports with all submitted intervals. 1% low uses the mean duration of the
slowest ceil(N/100) flips. Older logs provide only one-second flip summaries.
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
MESSAGE = re.compile(rb"(?:[A-Z][A-Z0-9_]*\s+)?(pw_pc5_hud: (?:second|flips)|alive|memory|PC5 file cache|PC5 pager(?:_path(?:_lost)?|_locks)?|"
                     rb"PC5 Vulkan draw batch(?: enabled)?|PC5 Vulkan replay|PC5 Vulkan mix|PC5 Vulkan payload|PC5 Vulkan device|PC5 Wine waits|PC5 Wine wake_hist|"
                     rb"PC5 Wine (?:wait_path|path_lost)|radv/ps5: (?:cpu_path|path_lost|recorder|agc_sample)|"
                     rb"PC5 present|radv/ps5: (?:GPU (?:stall|lost)|stream|checkpoints|point|layout|interlock|shader cache|phases|"
                     rb"rt_recorded|latency|submit_cpu|handoff|shader_compile|copy_work|gpu_(?:span|feed|record|prefix)))(?:\s+|$)")
FIELD = re.compile(rb"(?:^|\s)([a-z][a-z0-9_]{0,23})=(-?\d{1,20})(?=\s|$)")
FLIP_CHUNK = re.compile(rb"hud=(\d{1,10}) first=(\d{1,3}) us=(\d{1,20}(?:,\d{1,20}){0,9})\s*")
FLIP_COLUMNS = ("over33", "flip_count", "flip_lost", "flip_samples", "flip_p50_us", "flip_p95_us",
                "flip_p99_us", "flip_low1_fps", "flip_over25", "flip_over33", "flip_over50")
SUD = re.compile(rb"WINE wine-ps5: kstuff SUD (?:off:|enable rc=(-?\d{1,19})(?=\s|$))")
DIRECT_CALLS = re.compile(rb"PC5 game (?:.*\s)?direct_system_calls=([01])(?=\s|$)")
OOM = re.compile(rb"\b(?:out of (?:device |host |video )?memory|outofmemory(?:error|exception)?|"
                 rb"(?:vk_error_)?out_of_(?:device|host)_memory|e_outofmemory|bad_alloc|enomem|"
                 rb"could not allocate memory|failed to allocate memory|memory allocation failed|"
                 rb"ran out of memory|out_of_memory|status_no_memory)\b", re.I)

HUD = ("fps", "frame_us", "gpu", "cpu", "busiest_cpu", "p50_ms", "p95_ms", "p99_ms", "max_us", "over25", "over50")
CACHE = ("views", "reads", "refaults", "evictions", "errors", "fault_us", "slow")
SHADERS = ("hits", "misses", "writes", "failed", "duplicates")
RT = ("builds", "structures", "direct", "indirect", "indirect2")
LATENCY = ("acquire_us", "acquire_calls", "present_us", "present_calls", "flip_us", "sync_us",
           "sync_calls", "clock_us", "clock_calls", "query_us", "query_calls", "idle_submits")
PAGER = ("open_us", "prepare_us", "read_us", "publish_us", "bytes", "first", "open_fail", "read_fail", "calls",
         "remaps", "recycled")
PHASES = ("deps_us", "lock_us", "plan_us", "trace_us", "claim_us", "assemble_us", "agc_us", "parts", "words")
BUFFERS = ("bo_created", "win_pages", "win_maps", "win_fallback", "win_other", "submits", "backing_us", "clear_us")
COUNTERS = {b"alive": ("cpu", ("cpu_ms",)), b"memory": ("dmem", ("dmem_failures",)),
            b"pw_pc5_hud: second": ("buffers", BUFFERS),
            b"PC5 pager": ("pager", PAGER), b"radv/ps5: phases": ("submit", PHASES),
            b"radv/ps5: rt_recorded": ("rt", RT),
            b"radv/ps5: latency": ("latency", LATENCY),
            b"PC5 file cache": ("cache", CACHE), b"radv/ps5: shader cache": ("shader", SHADERS)}
COLUMNS = ("input", "second", *HUD, "cpu_ms_delta", "cpu_interval_ms", "cpu_ms_per_s",
           "resident_kib", "cache_interval_ms", *("cache_" + k + "_delta" for k in CACHE), "cache_worst_us",
           "present_reports", "queue_us", "fence_us", "present_errors", "gpu_stalls", "gpu_lost",
           "gpu_wait_ms", "dmem_failures_delta", "oom_reports", *("shader_" + k + "_delta" for k in SHADERS),
           *(k + "_delta" for k in BUFFERS), "buffers_interval_ms",
           *("pager_" + k + "_delta" for k in PAGER), "pager_interval_ms",
           *("submit_" + k + "_delta" for k in PHASES), "submit_interval_ms", "submit_gap_us")
NS = 1_000_000_000
MEMORY_COLUMNS = ("direct_free_mib", "largest_free_mib", "device_failure_max_bytes",
                  "split_buffers", "split_flex_bytes", "split_refusals", "split_map_failures")
RT_COLUMNS = tuple("rt_" + k + "_delta" for k in RT)
LATENCY_COLUMNS = tuple("latency_" + k + "_delta" for k in LATENCY)
BATCH_COLUMNS = ("batch_calls_delta", "batch_records_delta", "batch_interval_ms")
REPLAY = ("samples", "ticks", "frequency", "commands", "tails")
REPLAY_COLUMNS = ("replay_samples_delta", "replay_us_delta", "replay_commands_delta", "replay_tails_delta",
                  "replay_interval_ms", "replay_mean_us", "replay_tail_fraction")
WAIT_KINDS = ("single", "multi", "alert", "server", "wake", "presignal", "coalesced", "spin_hit", "spin_miss")
WAIT_TAGS = {b"kind=" + kind.encode("ascii"): "wait_" + kind for kind in WAIT_KINDS}
WAIT_COUNTERS = ("calls", "samples", "elapsed_us")
WAKE_BINS = ("us0_10", "us11_25", "us26_100", "us101_1000", "us_gt1000")
SUBMIT_CPU = ("idle_count", "idle_wall_us", "idle_cpu_us", "busy_count", "busy_wall_us", "busy_cpu_us",
              "switches", "invalid")
DRAW_MIX = ("direct", "indexed", "indirect", "dispatch", "pipeline", "sets",
            "vertex", "index", "push", "viewport", "scissor")
DRAW_PAYLOAD = ("instances", "vertices", "indices", "push_bytes", "set_count",
                "repeat_pipeline", "repeat_index", "ends", "barriers", "other")
DRAW_DEVICE = ("scalar", "single_set", "dynamic_sets", "multi_sets")
HANDOFF = ("idle_count", "idle_wall_us", "cpu_min_us", "cpu_max_us",
           "unknown", "busy_count", "busy_wall_us")
# radv_ps5_report_spans emits these four rows in order for each size.
GPU_FIELDS = {
    b"radv/ps5: gpu_span": ("retired", "words", "busy_us", "gap_us", "barriers", "submit_us",
                            "empty_gap_us", "pre_submit_us"),
    b"radv/ps5: gpu_feed": ("before_ready_us", "same_us", "other_us", "cpu_min_us", "cpu_max_us", "unknown_us"),
    b"radv/ps5: gpu_record": ("before_begin_us", "same_us", "other_us", "cpu_min_us", "cpu_max_us", "unmarked_us"),
    b"radv/ps5: gpu_prefix": ("earlier_us", "incomplete_us", "cpu_min_us", "cpu_max_us"),
}
GPU_ORDER = tuple((tag, size) for size in range(3) for tag in GPU_FIELDS)
GPU_SIZES = (("", "all"), ("_0", "0"), ("_1", "1"), ("_2", "2"))
GPU_COLUMNS = ("gpu_interval_ms", "gpu_intervals", *(f"gpu_prefix{s}_count_delta" for s, _ in GPU_SIZES)) + tuple(
    f"{tag.split()[-1].decode('ascii')}{suffix}_{key}_delta"
    for suffix in ("", "_0", "_1", "_2") for tag, keys in GPU_FIELDS.items() for key in keys)
# Each group has a common baseline. A reset of any member invalidates the whole interval.
COUNTER_GROUPS = {tag: (prefix, WAIT_COUNTERS) for tag, prefix in WAIT_TAGS.items()}
COUNTER_GROUPS[b"PC5 Vulkan mix"] = ("mix", DRAW_MIX)
COUNTER_GROUPS[b"PC5 Vulkan payload"] = ("payload", DRAW_PAYLOAD)
COUNTER_GROUPS[b"PC5 Vulkan device"] = ("device", DRAW_DEVICE)
COUNTER_GROUPS[b"PC5 Wine wake_hist"] = ("wake_hist", WAKE_BINS)
COUNTER_GROUPS[b"radv/ps5: submit_cpu"] = ("submit_cpu", SUBMIT_CPU)
COUNTER_GROUPS[b"radv/ps5: handoff"] = ("handoff", HANDOFF)
AGC_SAMPLE = ("batches", "parts", "words", "flush_ns", "submit_ns", "suspend_ns", "invalid")
COUNTER_GROUPS[b"radv/ps5: agc_sample"] = ("agc_sample", AGC_SAMPLE)
PAGER_LOCKS = ("parallel", "joined", "locked", "stale", "wait_us", "relock_us")
COMPILE = ("calls", "wall_us", "cpu_us", "invalid")
COPY_WORK = ("offers", "words", "assisted", "shared_words", "wait_us", "delayed")
COUNTER_GROUPS[b"radv/ps5: copy_work"] = ("copy_work", COPY_WORK)
COUNTER_GROUPS[b"PC5 pager_locks"] = ("pager_locks", PAGER_LOCKS)
COUNTER_GROUPS[b"radv/ps5: shader_compile"] = ("compile", COMPILE)
RESOURCE_COLUMNS = tuple(f"{prefix}_{key}_delta"
                         for prefix, keys in (("pager_locks", PAGER_LOCKS), ("compile", COMPILE), ("copy_work", COPY_WORK))
                         for key in keys) + ("pager_locks_interval_ms", "compile_interval_ms", "copy_work_interval_ms")
MIX_COLUMNS = tuple(f"mix_{key}_delta" for key in DRAW_MIX) + ("mix_interval_ms",)
PAYLOAD_COLUMNS = tuple(f"payload_{key}_delta" for key in DRAW_PAYLOAD) + ("payload_interval_ms",)
DEVICE_COLUMNS = tuple(f"device_{key}_delta" for key in DRAW_DEVICE) + ("device_interval_ms",)
HANDOFF_COLUMNS = tuple(f"handoff_{key}_delta" for key in HANDOFF) + ("handoff_interval_ms",)
AGC_SAMPLE_COLUMNS = tuple(f"agc_sample_{key}_delta" for key in AGC_SAMPLE) + ("agc_sample_interval_ms",)
SUBMIT_CPU_COLUMNS = tuple(f"submit_cpu_{key}_delta" for key in SUBMIT_CPU) + ("submit_cpu_interval_ms",)
WAKE_COLUMNS = tuple(f"wake_hist_{key}_delta" for key in WAKE_BINS) + ("wake_hist_interval_ms",)
WAIT_COLUMNS = tuple(f"{prefix}_{key}" for prefix in WAIT_TAGS.values()
                     for key in ("calls_delta", "samples_delta", "elapsed_us_delta",
                                 "interval_ms", "calls_per_s", "mean_us"))
DEVICE_FAILURE = re.compile(rb"WINE .{0,100}:vkd3d_allocate_device_memory: Failed to allocate device memory "
                            rb"\(size (\d{1,20}),")
SPLIT = re.compile(rb"(?:WINESERVER )?radv/ps5: (\d{1,20}) bytes of device memory taken in "
                   rb"(\d{1,5}) blocks(?: flex_bytes=(\d{1,20}))?\s*$")
SPLIT_REFUSED = re.compile(rb"(?:WINESERVER )?radv/ps5: split refused bytes=(\d{1,20}) direct=(\d{1,20}) "
                           rb"blocks=\d{1,5} map_failed=([01])\s*$")
DIRECT_FREE = re.compile(rb"PW_WINE64 direct memory free=(\d{1,9}) MiB of (\d{1,9}) MiB, "
                         rb"largest free block (\d{1,9}) MiB\s*$")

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
            if tag == b"pw_pc5_hud: flips":
                chunk = FLIP_CHUNK.fullmatch(line, match.end())
                values = {}
                if chunk:
                    values = {"hud": int(chunk[1]), "first": int(chunk[2]),
                              "us": tuple(map(int, chunk[3].split(b",")))}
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
            if tag == b"PC5 Wine waits":
                parts = line[match.end():].split(None, 1)
                if (not parts or parts[0] not in WAIT_TAGS
                        or not all(0 <= values.get(k, -1) < (1 << 64) for k in WAIT_COUNTERS)
                        or values["samples"] > values["calls"]):
                    continue
                tag = parts[0]
            elif tag in COUNTER_GROUPS and not all(
                    0 <= values.get(k, -1) < (1 << 64) for k in COUNTER_GROUPS[tag][1]):
                continue
            if tag == b"PC5 Vulkan draw batch" and not all(
                    0 <= values.get(k, -1) < (1 << 64) for k in ("calls", "records")):
                continue
            if tag == b"PC5 Vulkan replay" and (
                    not all(0 <= values.get(k, -1) < (1 << 64) for k in REPLAY)
                    or not values["frequency"] or not values["tails"] <= values["samples"] <= values["commands"]):
                continue
        elif match := DEVICE_FAILURE.match(line):
            tag, values = b"allocation", {"bytes": int(match[1])}
        elif match := DIRECT_FREE.match(line):
            free, pool, largest = map(int, match.groups())
            if not largest <= free <= pool or not pool:
                continue
            tag, values = b"direct", {"direct_free_mib": free, "largest_free_mib": largest}
        elif match := SPLIT.match(line):
            if not int(match[1]) or not int(match[2]) or int(match[3] or 0) > int(match[1]):
                continue
            tag, values = b"split", {"flex_bytes": int(match[3])} if match[3] is not None else {}
        elif match := SPLIT_REFUSED.match(line):
            if not int(match[1]) or int(match[2]) > int(match[1]):
                continue
            tag, values = b"refused", {"map_failed": int(match[3])}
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


RECORDER_TAG = b"radv/ps5: recorder"
RECORDER_COUNTERS = ("count", "words", "wall_us", "cpu_us", "invalid")
RECORDER_ERRORS = ("moved", "bad_wall", "bad_cpu", "overrun")
RECORDER_DETAILS = RECORDER_ERRORS + ("rounded",)
PATH_TAGS = {RECORDER_TAG, b"radv/ps5: cpu_path", b"PC5 Wine wait_path", b"radv/ps5: path_lost", b"PC5 Wine path_lost",
             b"PC5 pager_path", b"PC5 pager_path_lost"}
PAGER_KINDS = {1: "owner", 2: "joined", 3: "locked", 4: "hit"}
PAGER_PATH_FIELDS = {"thread", "tid", "request", "acquired", "read_start", "read_end", "resume", "finish", "kind"}


def collect_paths(source, paths):
    """Keep delayed path reports out of the ordinary one-second bins."""
    for clock, number, tag, fields in source:
        if tag in PATH_TAGS:
            paths.append((clock, tag, fields))
        else:
            # A single valid AGC snapshot identifies the dense Wine sampler
            # even before a second snapshot makes a counter delta available.
            if tag == b"radv/ps5: agc_sample" or (tag == b"startup" and "requested" in fields):
                paths.append((clock, tag, fields))
            yield clock, number, tag, fields


def interval_union(intervals):
    total = right = 0
    for start, end in sorted(intervals):
        total += max(0, end - max(start, right))
        right = max(right, end)
    return total


def valid_pager_path(clock, v):
    if (not PAGER_PATH_FIELDS <= v.keys() or not v["thread"] or not 0 < v["tid"] < 1 << 32
            or v["kind"] not in PAGER_KINDS):
        return False
    if not 0 < v["request"] <= v["acquired"] <= v["finish"] <= clock or clock - v["request"] > 10 * NS:
        return False
    if v["read_start"] == v["read_end"] == v["resume"] == 0:
        return True
    return (v["kind"] != 4 and v["acquired"] <= v["read_start"] <= v["read_end"]
            <= v["resume"] <= v["finish"])


def path_intersections(samples, left, right):
    for first, last, event in samples:
        if first >= right:
            break
        if last > left and first < last:
            yield max(left, first), min(right, last), event


def pager_overlap(faults, waits):
    phases = {"vm_wait": [], "read": [], "join": [], "reacquire": []}
    for left, right, fault in faults:
        phases["vm_wait"].append((left, min(right, fault["acquired"])))
        if fault["read_start"]:
            # A joining thread waits for another thread's read.
            key = "join" if fault["kind"] == 2 else "read"
            phases[key].append((max(left, fault["read_start"]), min(right, fault["read_end"])))
            phases["reacquire"].append((max(left, fault["read_end"]), min(right, fault["resume"])))
    totals = {key: interval_union(parts) for key, parts in phases.items()}
    all_parts = [part for parts in phases.values() for part in parts]
    totals["union"] = interval_union(all_parts)
    totals["with_wait_union"] = interval_union(all_parts + [(a, b) for a, b, _ in waits])
    return totals


def recorder_cpu_bounds(window, waits, cpu):
    """Bound recorder runtime from same-thread clock samples bracketing the left edge."""
    left, right = window["observed"], window["begin"]
    duration = right - left
    if cpu is not None:
        return cpu, cpu
    if window["observer"] == window["recorder"] or window["cpu1"] == (1 << 64) - 1:
        return 0, duration

    # At an anchor inside the window, all CPU time since the anchor is
    # inside, and the unmeasured prefix could have been entirely on CPU.
    # An earlier anchor instead bounds how much CPU could precede left.
    lower, upper = 0, duration
    anchors = set()
    for _, _, wait in waits:
        for wall_key, cpu_key in (("start", "cpu0"), ("end", "cpu1")):
            wall = wait[wall_key] * 1000
            stamp = wait.get(cpu_key)
            if wall <= right and stamp is not None and stamp != (1 << 64) - 1:
                anchors.add((wall, stamp))
    later_wall, later_cpu = right, window["cpu1"]
    for wall, stamp in sorted(anchors, reverse=True):
        if not 0 <= later_cpu - stamp <= later_wall - wall:
            return 0, duration
        used = window["cpu1"] - stamp
        lower = max(lower, used - max(0, left - wall))
        upper = min(upper, used + max(0, wall - left))
        later_wall, later_cpu = wall, stamp
    return lower, upper


def dense_signals(hits):
    """Keep a single unambiguous return per alert signaled inside this prefix."""
    returns = {}
    for left, right, wait in hits:
        if wait["kind"] != 2 or not 0 < wait["sender"] < 1 << 32 or wait["sender"] == wait["tid"]:
            continue
        signal = wait["signal"]
        if not left <= signal * 1000 < right or wait["end"] * 1000 > right:
            continue
        key = wait["sender"], signal
        duration = wait["end"] - signal
        if returns.setdefault(key, duration) != duration:
            returns[key] = None
    return [duration for duration in returns.values() if duration is not None]


def dense_wait_report(group, thread, size):
    """0310 records starts at 80–100 ms. Reserve the first 5 ms for incoming waits."""
    windows = [p for p in group if p.get("dense_returns") is not None]
    if not windows:
        return []
    durations = sorted(us for p in windows for us in p["dense_returns"])
    multiple = sum(len(p["dense_returns"]) >= 2 for p in windows)
    lower = sum(p["recorder_cpu_min"] for p in windows)
    upper = sum(p["recorder_cpu_max"] for p in windows)
    prefix = sum(p["begin"] - p["observed"] for p in windows)
    waited = sum(p["wait_ns"] for p in windows)
    midpoint = median(durations) if durations else "n/a"
    p95 = durations[(95 * len(durations) + 99) // 100 - 1] if durations else "n/a"
    return [f"Dense waits [85,100) ms recorder={thread} size={size} windows={len(windows)} "
            f"prefix_ns={prefix} wait_union_ns={waited} multi_signal_windows={multiple} "
            f"cpu_min_ns={lower} cpu_max_ns={upper} signals={len(durations)} "
            f"signal_to_return_median_us={midpoint} signal_to_return_p95_us={p95}"]


def path_summary(records, dense=False):
    """Compare wall clocks in ns. A sampled wait can contain CPU work and another wait."""
    windows = {}
    waits = {}
    faults = {}
    lost = rejected = 0
    for clock, tag, v in records:
        if tag == RECORDER_TAG:
            continue
        if any(x < 0 or x >= 1 << 64 for x in v.values()):
            rejected += 1
            continue
        if tag.endswith(b"path_lost"):
            lost += v.get("count", 0)
        elif tag == b"PC5 pager_path":
            if not valid_pager_path(clock, v):
                rejected += 1
                continue
            # A report can be present in both parts of a rotated archive.
            key = v["thread"], v["request"]
            if key in faults and faults[key] != v:
                if faults[key] is not None:
                    rejected += 1
                faults[key] = None
            else:
                faults[key] = v
        elif tag == b"PC5 Wine wait_path":
            required = {"thread", "tid", "start", "end", "kind", "signal", "sender"}
            if not required <= v.keys() or not v["thread"] or not v["tid"] or v["kind"] > 3:
                rejected += 1
                continue
            first, last = v["start"] * 1000, v["end"] * 1000
            if not 0 < first < last <= clock or clock - last > 10 * NS:
                rejected += 1
                continue
            waits.setdefault(v["thread"], []).append((first, last, v))
        elif tag == b"radv/ps5: cpu_path":
            required = {"seq", "size", "observed", "begin", "ready", "entry", "recorder",
                        "observer", "finalizer", "submitter", "cpu0", "cpu1"}
            if (not required <= v.keys() or not v["recorder"] or v["size"] > 2
                    or not 0 < v["observed"] < v["begin"] <= v["ready"] <= v["entry"] <= clock
                    or clock - v["entry"] > 5 * NS):
                rejected += 1
                continue
            key = v["seq"], v["observed"]
            if key in windows and windows[key] != v:
                windows[key] = None
                rejected += 1
            else:
                windows[key] = v
    for samples in waits.values():
        samples.sort(key=lambda row: row[0])
    by_thread = {}
    for fault in faults.values():
        if fault is not None:
            by_thread.setdefault(fault["thread"], []).append((fault["request"], fault["finish"], fault))
    for samples in by_thread.values():
        samples.sort(key=lambda row: row[0])
    result = []
    # Reused pthread values with distinct Wine TIDs cannot identify a
    # single lifetime in RADV. Keep them out of the dense aggregation.
    ambiguous = set()
    if dense:
        for thread in waits.keys() | by_thread.keys():
            tids = {w["tid"] for _, _, w in waits.get(thread, ())}
            tids.update(w["tid"] for _, _, w in by_thread.get(thread, ()))
            if len(tids) > 1 or any(tid >= 1 << 32 for tid in tids):
                ambiguous.add(thread)
    for v in windows.values():
        if v is None:
            continue
        left, right = v["observed"], v["begin"]
        cpu = v["cpu1"] - v["cpu0"]
        if (v["observer"] != v["recorder"] or v["cpu1"] == (1 << 64) - 1
                or not 0 <= cpu <= right - left):
            cpu = None
        # The same native ID may later be reused by another Wine thread.
        # Exclude ambiguous windows rather than joining different lifetimes.
        hits = list(path_intersections(waits.get(v["recorder"], ()), left, right))
        pages = list(path_intersections(by_thread.get(v["recorder"], ()), left, right))
        tids = {event["tid"] for _, _, event in hits + pages}
        if len(tids) > 1:
            rejected += 1
            hits.clear()
            pages.clear()
        by_kind = [interval_union((a, b) for a, b, wait in hits if wait["kind"] == k) for k in range(4)]
        signals = {(wait["sender"], wait["signal"]) for a, b, wait in hits if wait["kind"] == 2
                   and wait["sender"] and a <= wait["signal"] * 1000 < b}
        # Even when the poller differs, the last sampled return and begin
        # are on the recorder. Keep this measured suffix separate from the bounds.
        tail_wall = tail_cpu = None
        if hits:
            last_wait = max((w for _, _, w in hits), key=lambda w: w["end"])
            elapsed = right - last_wait["end"] * 1000
            used = v["cpu1"] - last_wait.get("cpu1", 1 << 64)
            if v["cpu1"] < (1 << 64) - 1 and 0 <= used <= elapsed:
                tail_wall, tail_cpu = elapsed, used
        lower, upper = recorder_cpu_bounds(v, hits, cpu)
        returns = None
        phase = left % NS
        if (dense and v["recorder"] not in ambiguous and 85_000_000 <= phase
                and phase + right - left < 100_000_000):
            returns = dense_signals(hits)
        result.append(dict(v, cpu=cpu, tail_wall=tail_wall, tail_cpu=tail_cpu,
                           dense_returns=returns,
                           recorder_cpu_min=lower, recorder_cpu_max=upper,
                           pager_ns=pager_overlap(pages, hits), pager_kinds=[p["kind"] for _, _, p in pages],
                           wait_ns=interval_union((a, b) for a, b, _ in hits),
                           waits_by_kind=by_kind, signals=signals, tid=next(iter(tids)) if len(tids) == 1 else None))
    return result, lost, rejected


def valid_recorder_details(fields):
    # RADV 0070 emits the five counters together. Rounded times have already
    # been clamped to elapsed time and contribute to the valid count.
    return (all(0 <= fields.get(k, -1) < 1 << 64 for k in RECORDER_DETAILS)
            and fields["invalid"] == sum(fields[k] for k in RECORDER_ERRORS)
            and fields["rounded"] <= fields["count"])


def recorder_counts(row):
    parts = [f"{k}={row[k]}" for k in RECORDER_COUNTERS]
    if "rounded" in row:
        parts.extend(f"{k}={row[k]}" for k in RECORDER_DETAILS)
        if row["detailed_count"] != row["count"] or row["detailed_invalid"] != row["invalid"]:
            parts.extend(f"{k}={row[k]}" for k in ("detailed_count", "detailed_invalid"))
    return " ".join(parts)


def recorder_report(records, threads):
    """Accumulate recording work independently of sampled idle windows."""
    previous = {}
    work = {}
    rejected = resets = 0
    for clock, tag, fields in records:
        if tag != RECORDER_TAG:
            continue
        thread = fields.get("thread", 0)
        if not 0 < thread < 1 << 64 or not all(0 <= fields.get(k, -1) < 1 << 64 for k in RECORDER_COUNTERS):
            rejected += 1
            continue
        detailed = any(k in fields for k in RECORDER_DETAILS)
        if detailed and not valid_recorder_details(fields):
            rejected += 1
            continue
        last = previous.get(thread)
        if last and clock <= last[0]:
            if fields != last[1]:
                rejected += 1
            continue
        previous[thread] = clock, fields
        if last is None:
            continue
        delta = {k: fields[k] - last[1][k] for k in RECORDER_COUNTERS}
        # Across a format transition only the original fields have a baseline.
        if detailed and "rounded" in last[1]:
            delta.update({k: fields[k] - last[1][k] for k in RECORDER_DETAILS})
            delta["detailed_count"] = delta["count"]
            delta["detailed_invalid"] = delta["invalid"]
        if min(delta.values()) < 0:
            resets += 1
            continue
        if delta.get("rounded", 0) > delta["count"]:
            rejected += 1
            continue
        if not any(delta.values()):
            continue
        ordinal = threads.setdefault(thread, len(threads) + 1)
        row = work.setdefault(ordinal, {})
        for key, value in delta.items():
            add(row, key, value)
    if not previous and not rejected:
        return []
    totals = dict.fromkeys(RECORDER_COUNTERS, 0)
    for row in work.values():
        for key, value in row.items():
            add(totals, key, value)
    reports = [f"Vulkan recording threads={len(work)} resets={resets} rejected={rejected} "
               + recorder_counts(totals)]
    for ordinal, row in sorted(work.items()):
        shares = []
        for key in ("count", "words", "wall_us", "cpu_us"):
            percent = f"{100 * row[key] / totals[key]:.2f}%" if totals[key] else "n/a"
            shares.append(f"{key.removesuffix('_us')}_share={percent}")
        reports.append(f"Vulkan recorder={ordinal} " + recorder_counts(row)
                       + " " + " ".join(shares))
    return reports


def path_report(records):
    # Start a new lifetime and version check on every logged game launch.
    reports = []
    session = []
    for record in records:
        if record[1] == b"startup":
            reports.extend(session_path_report(session))
            session = []
        else:
            session.append(record)
    reports.extend(session_path_report(session))
    return reports


def session_path_report(records):
    if not any(tag in PATH_TAGS for _, tag, _ in records):
        return []
    dense = any(tag == b"radv/ps5: agc_sample" and all(0 <= fields.get(k, -1) < 1 << 64 for k in AGC_SAMPLE)
                for _, tag, fields in records)
    paths, lost, rejected = path_summary(records, dense)
    reports = []
    if any(tag != RECORDER_TAG for _, tag, _ in records):
        reports.append(f"Sampled paths {len(paths)} lost={lost} rejected={rejected}")
    have_pager = any(tag == b"PC5 pager_path" for _, tag, _ in records)
    # Use per-input ordinals for native threads. Never print raw pointers or clocks.
    threads = {}
    groups = {}
    for p in paths:
        ordinal = threads.setdefault(p["recorder"], len(threads) + 1)
        groups.setdefault((ordinal, p["size"]), []).append(p)
    for (thread, size), group in sorted(groups.items()):
        measured = [p for p in group if p["cpu"] is not None]
        total = sum(p["begin"] - p["observed"] for p in group)
        covered = sum(p["begin"] - p["observed"] for p in measured)
        cpu = sum(p["cpu"] for p in measured)
        tails = [p for p in group if p["tail_cpu"] is not None]
        tail_wall = sum(p["tail_wall"] for p in tails)
        tail_cpu = sum(p["tail_cpu"] for p in tails)
        wait = sum(p["wait_ns"] for p in group)
        kinds = [sum(p["waits_by_kind"][k] for p in group) // 1000 for k in range(4)]
        reports.append(f"recorder={thread} size={size} samples={len(group)} prefix_us={total // 1000} "
                       f"cpu_samples={len(measured)} cpu_window_us={covered // 1000} cpu_us={cpu // 1000} "
                       f"sampled_wait_union_us={wait // 1000} single_us={kinds[0]} multi_us={kinds[1]} "
                       f"alert_us={kinds[2]} server_us={kinds[3]} signals={sum(len(p['signals']) for p in group)} "
                       f"return_samples={len(tails)} return_to_begin_us={tail_wall // 1000} "
                       f"return_cpu_us={tail_cpu // 1000} return_off_cpu_us={(tail_wall - tail_cpu) // 1000}")
        lower = sum(p["recorder_cpu_min"] for p in group)
        upper = sum(p["recorder_cpu_max"] for p in group)
        constrained = sum(p["recorder_cpu_min"] > 0 or
                          p["recorder_cpu_max"] < p["begin"] - p["observed"] for p in group)
        reports.append(f"Recorder runtime bounds  recorder={thread} size={size} constrained={constrained}/{len(group)} "
                       f"recorder_cpu_min_ns={lower} recorder_cpu_max_ns={upper} "
                       f"recorder_off_cpu_min_ns={total - upper} unresolved_ns={upper - lower}")
        if have_pager:
            counts = [kind for path in group for kind in path["pager_kinds"]]
            kinds = " ".join(f"pager_{label}={counts.count(k)}" for k, label in PAGER_KINDS.items())
            durations = " ".join(f"pager_{key}_us={sum(p['pager_ns'][key] for p in group) // 1000}"
                                 for key in group[0]["pager_ns"])
            reports.append(f"recorder={thread} size={size} pager_samples={len(counts)} {kinds} {durations}")
        if dense:
            reports.extend(dense_wait_report(group, thread, size))
    reports.extend(recorder_report(records, threads))
    return reports


def flip_stats(intervals):
    ordered = sorted(intervals)
    count = len(ordered)
    stats = {"flip_samples": count}
    for p in (50, 95, 99):
        stats[f"flip_p{p}_us"] = ordered[(count * p + 99) // 100 - 1]
    for limit in (25, 33, 50):
        stats[f"flip_over{limit}"] = sum(us > limit * 1000 for us in ordered)
    tail = (count + 99) // 100
    duration = sum(ordered[-tail:])
    if duration:
        stats["flip_low1_fps"] = round(1_000_000 * tail / duration, 3)
    return stats


class FlipReports:
    """Delay acceptance until the next HUD header so trailing duplicates invalidate a burst."""
    def __init__(self):
        self.hud = -1
        self.header = None
        self.by_second = {}

    def finish(self):
        if self.header is None:
            return
        header, self.header = self.header, None
        if len(self.samples) != header["flip_count"]:
            return
        checks = {"max_us": min(max(self.samples), (1 << 32) - 1)}
        for limit in (25, 33, 50):
            checks[f"over{limit}"] = sum(us > limit * 1000 for us in self.samples)
        if all(header.get(k, v) == v for k, v in checks.items()):
            self.by_second.setdefault(self.second, []).extend(self.samples)

    def start(self, clock, number, fields):
        self.finish()
        hud = fields.get("hud", -1)
        if not self.hud < hud < 1 << 32:
            return
        self.hud = hud
        if fields.get("flip_lost") != 0 or not 0 < fields.get("flip_count", 0) <= 256:
            return
        self.header = fields
        self.second = clock // NS
        self.clock, self.number = clock, number
        self.samples = []

    def chunk(self, clock, number, fields):
        if self.header is None:
            return
        values = fields.get("us", ())
        expected = min(10, self.header["flip_count"] - len(self.samples))
        if (fields.get("hud") != self.hud or fields.get("first") != len(self.samples)
                or number <= self.number or clock < self.clock or not values or len(values) != expected
                or any(us > ((1 << 64) - 1) // 1000 for us in values)):
            self.header = None
            return
        self.samples.extend(values)
        self.clock, self.number = clock, number


def consistent_gpu_window(span, feed, recording, prefix, *, delta=False):
    """Reject torn reads of the cumulative counters at either endpoint."""
    # Subtracting two independently truncated cumulative readings allows
    # a one-microsecond inversion of a pair of nested durations.
    rounding = 1 if delta else 0
    if (span["pre_submit_us"] > span["empty_gap_us"] + rounding
            or span["empty_gap_us"] > span["gap_us"] + rounding):
        return False
    for group, wall in ((feed, feed["same_us"]), (recording, recording["same_us"]),
                        (prefix, recording["before_begin_us"])):
        if group["cpu_min_us"] > group["cpu_max_us"] + rounding or group["cpu_max_us"] > wall + rounding:
            return False
    if prefix["earlier_us"] + prefix["incomplete_us"] > recording["before_begin_us"] + 2 * rounding:
        return False
    # The driver truncates each of four components to us independently.
    # Pre-submit additionally truncates each accepted duration to 10 ns ticks.
    ready = recording["before_begin_us"] + recording["same_us"] + recording["other_us"] + recording["unmarked_us"]
    before = feed["before_ready_us"] + feed["same_us"] + feed["other_us"] + feed["unknown_us"]
    tick_error = (9 * span["retired"] + 999) // 1000
    return (-3 * rounding <= feed["before_ready_us"] - ready <= 3
            and -tick_error - 3 * rounding <= span["pre_submit_us"] - before <= 3 + rounding)


class GpuReports:
    """Keep only the current burst and the preceding complete sample."""
    def __init__(self):
        self.parts = []
        self.previous = None
        self.last_clock = self.last_number = -1

    def push(self, clock, number, tag, fields, row):
        key = tag, fields.get("size")
        # A new burst can follow a truncated rotation. Other log producers
        # may interleave records, so sequence numbers need only increase.
        if key != GPU_ORDER[len(self.parts)] or number <= self.last_number or clock < self.last_clock:
            self.parts.clear()
            self.previous = None
        if not self.parts:
            if key != GPU_ORDER[0]:
                return
            self.start = clock
        if clock - self.start > NS // 4 or any(
                not 0 <= fields.get(name, -1) < (1 << 64) for name in GPU_FIELDS[tag]):
            self.parts.clear()
            self.previous = None
            return
        self.parts.append(fields)
        self.last_clock, self.last_number = clock, number
        if len(self.parts) != len(GPU_ORDER):
            return

        parts, self.parts = self.parts, []
        if not all(consistent_gpu_window(*parts[i:i + 4]) for i in range(0, len(parts), 4)):
            self.previous = None
            return
        previous = self.previous
        self.previous = clock, parts
        if not previous:
            return
        old_clock, old_parts = previous
        # HUD reports once a second. Skip gaps, including a whole missing
        # burst, and keep the new complete snapshot as the next baseline.
        if not 0 < clock - old_clock <= 3 * NS // 2 or self.start <= old_clock:
            return
        changes = []
        for (group, _), current, old in zip(GPU_ORDER, parts, old_parts):
            change = {name: current[name] - old[name] for name in GPU_FIELDS[group]}
            if min(change.values()) < 0:
                return
            changes.append(change)
        if not all(consistent_gpu_window(*changes[i:i + 4], delta=True) for i in range(0, len(changes), 4)):
            return
        # Older RADV versions omit prefix_count. Only combine the optional
        # counters when all sizes cover the same interval as the other fields.
        counts = []
        for i in (3, 7, 11):
            old = old_parts[i].get("prefix_count", -1)
            new = parts[i].get("prefix_count", -1)
            if not (0 <= old <= new < 1 << 64 and old <= old_parts[i - 3]["retired"]
                    and new <= parts[i - 3]["retired"] and new - old <= changes[i - 3]["retired"]):
                break
            counts.append(new - old)
        if len(counts) == 3 and ("gpu_intervals" not in row or "gpu_prefix_count_delta" in row):
            add(row, "gpu_prefix_count_delta", sum(counts))
            for size, count in enumerate(counts):
                add(row, f"gpu_prefix_{size}_count_delta", count)
        else:
            for suffix, _ in GPU_SIZES:
                row.pop(f"gpu_prefix{suffix}_count_delta", None)
        for (group, size), change in zip(GPU_ORDER, changes):
            prefix = group.split()[-1].decode("ascii")
            for name, value in change.items():
                add(row, f"{prefix}_{size}_{name}_delta", value)
                add(row, f"{prefix}_{name}_delta", value)
        add(row, "gpu_interval_ms", (clock - old_clock) / 1_000_000)
        add(row, "gpu_intervals", 1)


def summarize_records(source, events=None, startup=None, flips=None):
    """Keep one numeric row per observed second, including only measured fields."""
    rows, previous, cp = {}, {}, {}
    previous_batch = None
    previous_replay = None
    previous_groups = {}
    gpu = GpuReports()
    pacing = FlipReports()
    min_second = None
    for clock, number, tag, fields in source:
        if tag == b"PC5 Vulkan draw batch enabled":
            gpu = GpuReports()
            previous_batch = None
            previous_replay = None
            previous_groups.pop(b"PC5 Vulkan mix", None)
            previous_groups.pop(b"PC5 Vulkan payload", None)
            previous_groups.pop(b"PC5 Vulkan device", None)
            continue
        if tag == b"startup":
            if "requested" in fields:
                pacing.finish()
                pacing.hud = -1
                gpu = GpuReports()
                previous_groups.clear()
                if startup is not None:
                    startup.setdefault("requested", fields["requested"])
            elif startup is not None and "off" not in startup and "rc" not in startup:
                startup.update(fields)
            continue
        if tag == b"alive":
            if startup is not None:
                for key in ("shown", "vk_shown"):
                    if fields.get(key, -1) >= 0:
                        maximum(startup, key, fields[key])
            if "cpu_ms" not in fields:
                continue
        if tag == b"pw_pc5_hud: flips":
            pacing.chunk(clock, number, fields)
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
            pacing.start(clock, number, fields)
            for key in ("over33", "flip_count", "flip_lost"):
                if 0 <= fields.get(key, -1) < 1 << 32:
                    add(row, key, fields[key])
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
        if tag in GPU_FIELDS:
            gpu.push(clock, number, tag, fields, row)
        elif tag == b"PC5 Vulkan draw batch":
            # Both deltas must cover the same interval for records per call.
            calls, records = fields["calls"], fields["records"]
            if previous_batch:
                old_time, old_calls, old_records = previous_batch
                if clock > old_time and calls > old_calls and records > old_records:
                    add(row, "batch_calls_delta", calls - old_calls)
                    add(row, "batch_records_delta", records - old_records)
                    add(row, "batch_interval_ms", (clock - old_time) / 1_000_000)
            previous_batch = clock, calls, records
        elif tag == b"PC5 Vulkan replay":
            # Treat a reset of any operand as a new baseline. Convert ticks before
            # merging multiple intervals that end in the same CSV second.
            if previous_replay:
                old_time, old = previous_replay
                count = fields["samples"] - old["samples"]
                ticks = fields["ticks"] - old["ticks"]
                commands = fields["commands"] - old["commands"]
                tails = fields["tails"] - old["tails"]
                if (clock > old_time and fields["frequency"] == old["frequency"] and ticks >= 0
                        and count > 0 and 0 <= tails <= count <= commands):
                    add(row, "replay_samples_delta", count)
                    add(row, "replay_us_delta", ticks * 1_000_000 / fields["frequency"])
                    add(row, "replay_commands_delta", commands)
                    add(row, "replay_tails_delta", tails)
                    add(row, "replay_interval_ms", (clock - old_time) / 1_000_000)
            previous_replay = clock, fields
        elif tag in COUNTER_GROUPS:
            # Calls start before sleeping. A previous interval's wait can finish
            # in this one, even when there are no new calls of that kind.
            baseline = previous_groups.get(tag)
            previous_groups[tag] = clock, fields
            if baseline:
                old_time, old = baseline
                prefix, counters = COUNTER_GROUPS[tag]
                if clock > old_time and all(fields[k] >= old[k] for k in counters):
                    for key in counters:
                        add(row, f"{prefix}_{key}_delta", fields[key] - old[key])
                    add(row, prefix + "_interval_ms", (clock - old_time) / 1_000_000)
        elif tag in COUNTERS:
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
                name = prefix + "_" + key if prefix in ("cache", "shader", "pager", "submit", "rt", "latency") else key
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
        elif tag == b"allocation":
            maximum(row, "device_failure_max_bytes", fields["bytes"])
        elif tag == b"direct":
            row.update(fields)
        elif tag == b"split":
            add(row, "split_buffers", 1)
            if "flex_bytes" in fields:
                add(row, "split_flex_bytes", fields["flex_bytes"])
        elif tag == b"refused":
            add(row, "split_refusals", 1)
            add(row, "split_map_failures", fields["map_failed"])
        elif tag == b"oom":
            add(row, "oom_reports", 1)
        else:
            add(row, "gpu_lost" if tag.endswith(b"lost") else "gpu_stalls", 1)
            if fields.get("wait_ms", -1) >= 0:
                maximum(row, "gpu_wait_ms", fields["wait_ms"])
        if not row:
            rows.pop(second)

    pacing.finish()
    for second, intervals in pacing.by_second.items():
        rows.setdefault(second, {}).update(flip_stats(intervals))
        if flips is not None:
            flips.extend(intervals)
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
        if "replay_samples_delta" in row:
            row["replay_mean_us"] = round(row["replay_us_delta"] / row["replay_samples_delta"], 6)
            row["replay_tail_fraction"] = round(row["replay_tails_delta"] / row["replay_samples_delta"], 6)
        for prefix in WAIT_TAGS.values():
            interval = row.get(prefix + "_interval_ms")
            if interval:
                row[prefix + "_calls_per_s"] = round(row[prefix + "_calls_delta"] * 1000 / interval, 3)
                count = row[prefix + "_samples_delta"]
                if count:
                    row[prefix + "_mean_us"] = round(row[prefix + "_elapsed_us_delta"] / count, 3)
        for k in ("cpu_interval_ms", "cache_interval_ms", "buffers_interval_ms", "cpu_ms_per_s",
                  "pager_interval_ms", "submit_interval_ms", "batch_interval_ms", "replay_interval_ms",
                  "wake_hist_interval_ms", "submit_cpu_interval_ms", "handoff_interval_ms",
                  "agc_sample_interval_ms",
                  "mix_interval_ms", "payload_interval_ms", "device_interval_ms", "gpu_interval_ms"):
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


def report(rows, flips=None):
    """Report nearest-rank tails, arithmetic medians and directly observed maxima."""
    def samples(key):
        return [r[key] for r in rows if key in r]

    def total(key):
        data = samples(key)
        return str(sum(data)) if data else "n/a"

    if flips:
        stats = flip_stats(flips)
        yield (f"Complete flip intervals  samples={stats['flip_samples']}  "
               f"p50_us={stats['flip_p50_us']}  p95_us={stats['flip_p95_us']}  p99_us={stats['flip_p99_us']}  "
               f"1% low={stats.get('flip_low1_fps', 'n/a')} FPS  over25={stats['flip_over25']}  "
               f"over33={stats['flip_over33']}  over50={stats['flip_over50']}")
    if samples("flip_count"):
        yield f"HUD flip intervals  reported={total('flip_count')}  lost={total('flip_lost')}  over33={total('over33')}"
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
    for prefix, label, keys in (("pager", "Pager", PAGER), ("submit", "Host submission", PHASES),
                                ("pager_locks", "Pager VM", PAGER_LOCKS), ("compile", "Shader backend", COMPILE),
                                ("copy_work", "Command copy", COPY_WORK)):
        measured = [k for k in keys if samples(f"{prefix}_{k}_delta")]
        if measured:
            yield label + " deltas  " + "  ".join(f"{k}={total(f'{prefix}_{k}_delta')}" for k in measured)
    if samples("submit_gap_us"):
        yield f"Longest gap between submissions  {max(samples('submit_gap_us'))/1000:g} ms"
    if samples("submit_cpu_interval_ms"):
        yield (f"Submit interval exclusions  switches={total('submit_cpu_switches_delta')}  "
               f"invalid={total('submit_cpu_invalid_delta')}")
        for state in ("idle", "busy"):
            prefix = f"submit_cpu_{state}_"
            count = sum(samples(prefix + "count_delta"))
            wall = sum(samples(prefix + "wall_us_delta"))
            cpu = sum(samples(prefix + "cpu_us_delta"))
            share = f"{100 * cpu / wall:.2f}%" if wall else "n/a"
            yield (f"Same-thread submit intervals  queue={state}  count={count}  "
                   f"wall_us={wall}  cpu_us={cpu}  cpu_share={share}")
    if samples("mix_interval_ms"):
        mix = {key: sum(samples(f"mix_{key}_delta")) for key in DRAW_MIX}
        draws = mix["direct"] + mix["indexed"] + mix["indirect"]
        state = sum(mix.values()) - draws - mix["dispatch"]
        ratio = f"{state / draws:.3f}" if draws else "n/a"
        yield (f"Vulkan sampled commands  records={sum(mix.values())}  draws={draws}  "
               f"state_per_draw={ratio}  " + "  ".join(f"{key}={value}" for key, value in mix.items()))
    if samples("payload_interval_ms"):
        yield "Vulkan sampled payload  " + "  ".join(
            f"{key}={total('payload_' + key + '_delta')}" for key in DRAW_PAYLOAD)
    if samples("device_interval_ms"):
        yield "Vulkan sampled device commands  " + "  ".join(
            f"{key}={total('device_' + key + '_delta')}" for key in DRAW_DEVICE)
    if samples("agc_sample_interval_ms"):
        # A batch contributes timing only when all its parts succeeded.
        counts = {key: sum(samples(f"agc_sample_{key}_delta")) for key in AGC_SAMPLE}
        coverage = sum(samples("agc_sample_interval_ms"))
        yield (f"RADV AGC sampled complete batches  report_interval_ms={coverage:g}  "
               + "  ".join(f"{key}={value}" for key, value in counts.items()))
        if counts["batches"]:
            yield "AGC sampled mean per complete batch  " + "  ".join(
                f"{key}={counts[key] / counts['batches']:.3f}" for key in ("flush_ns", "submit_ns", "suspend_ns"))
    if samples("gpu_intervals"):
        yield (f"RADV GPU totals  intervals={total('gpu_intervals')}  "
               f"elapsed_ms={sum(samples('gpu_interval_ms')):g}")
        for suffix, size in GPU_SIZES:
            for tag, keys in GPU_FIELDS.items():
                group = tag.split()[-1].decode("ascii")
                values = {key: sum(samples(f"{group}{suffix}_{key}_delta")) for key in keys}
                if group == "gpu_prefix" and len(samples("gpu_prefix_count_delta")) == len(samples("gpu_intervals")):
                    values["prefix_count"] = total(f"gpu_prefix{suffix}_count_delta")
                if "cpu_min_us" in values:
                    lower = values.pop("cpu_min_us")
                    upper = values.pop("cpu_max_us")
                    values["cpu_bounds_us"] = f"{lower}..{upper}" if lower <= upper else "n/a"
                yield f"{group} size={size}  " + "  ".join(f"{k}={v}" for k, v in values.items())
        yield "Prefix CPU bounds and earlier recording can overlap within before_begin_us."
    if samples("handoff_interval_ms"):
        count = sum(samples("handoff_idle_count_delta"))
        wall = sum(samples("handoff_idle_wall_us_delta"))
        lower = sum(samples("handoff_cpu_min_us_delta"))
        upper = sum(samples("handoff_cpu_max_us_delta"))
        unknown = sum(samples("handoff_unknown_delta"))
        # Clock granularity and asynchronous reads can skew very short windows.
        bounds = "n/a"
        if wall and 0 <= lower <= upper <= wall and unknown <= count:
            bounds = f"{100 * lower / wall:.2f}..{100 * upper / wall:.2f}%"
        yield (f"Changed submitter  queue=idle  count={count}  wall_us={wall}  "
               f"incoming_cpu_share={bounds}  unknown={unknown}")
        yield (f"Changed submitter  queue=busy  count={total('handoff_busy_count_delta')}  "
               f"wall_us={total('handoff_busy_wall_us_delta')}")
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
    if any(samples(k) for k in RT_COLUMNS):
        yield ("Recorded RT command deltas (excludes inline queries)  " +
               "  ".join(f"{k}={total('rt_' + k + '_delta')}" for k in RT))
    if any(samples(k) for k in LATENCY_COLUMNS):
        yield ("Vulkan host deltas (overlapping waits)  " +
               "  ".join(f"{k}={total('latency_' + k + '_delta')}" for k in LATENCY))
    if samples("batch_calls_delta"):
        calls = sum(samples("batch_calls_delta"))
        records = sum(samples("batch_records_delta"))
        yield (f"Vulkan draw batch deltas  calls={calls}  records={records}  "
               f"records_per_call={records / calls:.2f}")
    if samples("replay_samples_delta"):
        count = sum(samples("replay_samples_delta"))
        elapsed = sum(samples("replay_us_delta"))
        tails = sum(samples("replay_tails_delta"))
        yield (f"Vulkan sampled replay  samples={count}  commands={total('replay_commands_delta')}  "
               f"mean_us={elapsed / count:.3f}  tail_fraction={tails / count:.4f}")
    for kind in WAIT_KINDS:
        prefix = f"wait_{kind}_"
        interval = sum(samples(prefix + "interval_ms"))
        if interval:
            calls = sum(samples(prefix + "calls_delta"))
            count = sum(samples(prefix + "samples_delta"))
            elapsed = sum(samples(prefix + "elapsed_us_delta"))
            mean = f"{elapsed / count:.3f}" if count else "n/a"
            yield (f"Wine waits  kind={kind}  calls={calls}  calls_per_s={calls * 1000 / interval:.2f}  "
                   f"samples={count}  mean_us={mean}")
    if samples("wake_hist_interval_ms"):
        bins = {key: sum(samples(f"wake_hist_{key}_delta")) for key in WAKE_BINS}
        counts = "  ".join(f"{key}={count}" for key, count in bins.items())
        yield f"Wine wake histogram  samples={sum(bins.values())}  {counts}"
    if samples("direct_free_mib"):
        low = min((r for r in rows if "direct_free_mib" in r), key=lambda r: r["direct_free_mib"])
        yield (f"Lowest sampled direct memory  free={low['direct_free_mib']} MiB  "
               f"largest={low['largest_free_mib']} MiB at second {low['second']}")
    if samples("device_failure_max_bytes"):
        peak = max(rows, key=lambda r: r.get("device_failure_max_bytes", -1))
        yield (f"Largest failed VKD3D request  {peak['device_failure_max_bytes'] / 1048576:g} MiB "
               f"at second {peak['second']}")
    if samples("split_buffers") or samples("split_refusals"):
        yield (f"RADV split buffers  completed={sum(samples('split_buffers'))}  "
               f"flex_bytes={total('split_flex_bytes')}  refusals={sum(samples('split_refusals'))}  "
               f"map_failures={sum(samples('split_map_failures'))}")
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
                columns = (COLUMNS + CP_COLUMNS + MEMORY_COLUMNS + RT_COLUMNS + LATENCY_COLUMNS
                           + BATCH_COLUMNS + REPLAY_COLUMNS + WAIT_COLUMNS + WAKE_COLUMNS + SUBMIT_CPU_COLUMNS + HANDOFF_COLUMNS
                           + AGC_SAMPLE_COLUMNS
                           + MIX_COLUMNS + PAYLOAD_COLUMNS + GPU_COLUMNS + FLIP_COLUMNS + RESOURCE_COLUMNS + DEVICE_COLUMNS)
                writer = csv.DictWriter(output, fieldnames=columns, lineterminator="\n")
                writer.writeheader()
            except (ValueError, OSError):
                print("Cannot create CSV. Choose a new writable file.", file=sys.stderr)
                return 2
        for index, path in enumerate(args.logs, 1):
            try:
                events = []
                startup = {}
                flips = []
                paths = []
                rows = list(summarize_records(collect_paths(read_log(path), paths), events, startup, flips))
            except (OSError, ValueError, RuntimeError, EOFError, zipfile.BadZipFile, zlib.error):
                print(f"Input {index} could not be read as a log or ZIP.", file=sys.stderr)
                failed = True
                continue
            if not rows and not startup and not paths:
                print(f"Input {index} contains no recognized PC5 metrics.", file=sys.stderr)
                failed = True
                continue
            print(f"Input {index}", *startup_report(startup), *report(rows, flips), *checkpoint_report(events),
                  *path_report(paths), sep="\n  ", file=summary)
            if writer:
                for row in rows:
                    writer.writerow(dict(row, input=index))
    return int(failed)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, UnicodeError):
        sys.exit("Unable to write the analysis.")
