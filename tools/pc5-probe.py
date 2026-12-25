#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Read PC5 telemetry into memory. Emit one numeric JSON summary per snapshot.

    python tools/pc5-probe.py --samples 3 --interval 5
    python tools/pc5-probe.py --local /path/to/logs
    python tools/pc5-probe.py --local /path/to/logs --archive log-2026-12-22_10-00_game.zip --archive-klog

The first sample covers the retained session, later samples only new records.
A generation change resets the baseline. A local session-N.log selects a slot
directly. Use a directory with next.txt for the same selection as on FTP.
Kernel counts cover the sampled stream or archived parts independently of
the session time filters. appswap_lines counts explicit mentions across all
processes. pid_appswap requires a single matching PID on the same line.
These markers alone establish neither an operation nor its outcome.
"""
import argparse
import io
import ipaddress
import json
import math
from pathlib import Path
import re
import runpy
import socket
import struct
import subprocess
import sys
import time
import zipfile

PERF = runpy.run_path(str(Path(__file__).with_name("pc5-perf.py")))
NS = 1_000_000_000
MAX_BYTES = 16 << 20
KERNEL_MAX = 4 << 20  # Per archive part, as in title/pc5_logs.c.
KERNEL_PID = re.compile(rb"\bpid(?:[ \t]*[=:][ \t]*|[ \t]+)(\d{1,10})(?=$|[ \t,;:)\]}])", re.I)
KERNEL_PID_TAG = re.compile(rb"\bpid\b", re.I)
APPSWAP = re.compile(rb"\b(?:sceappswap(?:io|comp\d{1,3})?|appswap(?:_swap|_flush_raw|_get_saved_mem_size|_delete)?)\b", re.I)
IDENTITY = re.compile(rb"PW_REPORT/1 build=\S+ profile=.+ cycle=(\d+) pid=(\d+) time=(\d+)")
NAME = re.compile(r"session-([0-7])(?:\.(?:start|previous))?\.log")
ARCHIVE = re.compile(r"(?:log|issue)-[0-9]{4}-[0-9]{2}-[0-9]{2}_[0-9]{2}-[0-9]{2}_[a-zA-Z0-9_-]{1,160}\.zip")
AIO_IDS = ("polled_ids", "deleted_ids")
AIO_WIDE = ("depth", "verified", "peak") + AIO_IDS
COUNTERS = {
    "alive": ("cpu_ms", "blocks_in", "blocks_out"),
    "hwq": ("submitted", "completed", "busy_ticks", "gap_ticks", "stamps", "bad", "gap1", "gap5"),
    "hwcpu": ("jobs", "words", "parts", "ready_ns", "lock_ns", "build_ns", "agc_ns"),
    "agc_sample": ("batches", "parts", "words", "flush_ns", "submit_ns", "suspend_ns", "invalid"),
    "pace": ("commit_kib", "closed_kib", "service_us", "skipped"),
    "swap_io": ("pread_calls", "pread_bytes", "pread_us", "pread_bad", "pwrite_calls", "pwrite_bytes",
                "pwrite_us", "pwrite_bad", "window_hits", "clock_bad"),
    "fault_banks": ("exchanged", "borrowed"),
    "file_frames": ("fills", "recycled", "failed", "denied", "maps", "missed"),
    "frame_pressure": ("bypassed", "probes"),
    "restore_streams": ("interleaved", "short_span", "second_hits", "sibling", "sibling_retry"),
    "writeback_extents": ("wide", "capped"),
    "frame_readers": ("parallel", "joined"),
    "spill_spans": ("spans", "span_pages", "span_declined"),
    "swap_batches": ("batch_count", "batch_us", "batch_pwrite_us"),
    "swap_aio": ("submitted", "completed", "bytes", "fallbacks", "errors", "from_bank", "retired"),
    "aio_health": ("stalls", "resumes", "late", "faults"),
    "aio_pairs": ("polls", "deletes", "fallbacks", "held"),
    "aio_multi": ("calls", "errors"),
    "aio_queue": ("sealed", "posted", "discarded", "waits", "resumed", "timeout", "wait_us", "sync_full"),
    "heap_relief": ("peer", "exact", "split", "parts", "aborted", "lost"),
    "fault_read": ("issued", "joined", "busy", "stale", "invalid", "concurrent", "read_us", "relock_us",
                   "during_write", "slow", "prefetched"),
    "refault_guard": ("idle", "commit", "budget"),
    "pressure_burst": ("pulses", "saved_kib", "wide"),
    "deferred_write": ("pages", "submitted", "posted", "flushes", "flushed", "blocked_us", "singles",
                       "cancelled", "failed", "blocked", "breaks"),
    "cache": ("reads", "refaults", "evictions", "errors"),
    "private": ("saved", "restored", "disk_out", "disk_in", "errors"),
    "resident_ram": ("samples", "accepted", "declined", "changed", "hits", "errors", "zero_total",
                     "encoded_kib", "windows", "stalled", "restored", "batch"),
}
GAUGES = {
    "resident_ram": COUNTERS["resident_ram"] + (
        "pages", "raw", "gross_kib", "charged_kib", "net_kib", "used_kib", "mode",
        "le256", "le1024", "le4096", "larger"),
    "upload_reserve": ("pages", "used", "hits"),
    "vm_routes": ("new_kib", "fresh_kib", "tiny_kib", "small_kib", "private_denied_kib",
                  "invalid_kib", "file_copy_kib", "image_copy_kib", "file_paged_kib", "pins",
                  "mixed_kib", "kept_kib"),
    "vk_live": ("ns", "bytes", "chunks", "slices", "pool_valid", "scratch", "images", "buffers", "heaps",
                "staged", "mirror", "placed_mirror", "imports", "allocated", "freed", "balanced", "failure"),
    "vk_sizes": ("ns", "sparse", "small", "s2", "s8", "s16", "s32", "s48", "s64", "mid", "big"),
    "pso_cache": ("queued", "peak", "dropped"),
    "bo_usage": ("ns", "driver", "direct", "flex", "live_direct_only", "live_window", "live_other", "retained"),
    "first_touch": ("single", "stream", "demand_kib", "filled_kib", "issued_kib"),
    "residency": ("direct_kib", "file_kib", "inflight_kib", "heap_kib", "heap_index_kib",
                  "heap_spill_kib", "reserve_kib", "pending_kib", "owned_kib", "saved_pages",
                  "disk_pages", "packed_pages", "zero_pages", "staged_pages", "held_pages",
                  "cells_kib", "store_kib", "relief_kib", "net_kib", "runs", "peak_runs", "run_limit", "table_full"),
    "scratch": ("growth", "available", "returned", "count"),
    "pace": ("slices",),
    "UMA demand": ("small_kib", "burst_kib", "clean_kib", "checks"),
    "UMA placement": ("bytes", "direct", "type"),
    "UMA skip": ("bytes", "reason"),
    "budget": ("extent", "measured", "calls", "us"),
    "fault_bank": ("reserve_kib", "drawn_zero", "drawn_load", "empty", "flex_zero"),
    "exchange": ("zero", "restore", "failed", "saved", "groups", "extra"),
    "flexible_gap": ("mapped", "total_kib", "failed"),
    "iocp exhausted": ("count",),
    "timeline": ("created", "freed", "errors"),
    "pthread": ("attempts", "active", "attr_bad", "create_bad", "joins", "join_bad", "join_rc", "aborts", "abort_status"),
    "host_heap": ("mapped_kib", "peak_kib", "segments", "fallbacks", "extent", "pressure", "trims", "retries",
                  "upload_retired_kib", "gs_retired_kib", "arenas", "cmd_drop", "cmd_trim",
                  "shader_fit", "shader_fit_kib", "shader_grow", "cs_create_fail", "cs_grow_fail", "cs_backoff",
                  "cs_limited", "cs_reused", "cs_shrink"),
    "heap_relief": COUNTERS["heap_relief"] + ("batch_calls", "batch_ok", "batch_parts", "batch_refused", "batch_quarantine", "early"),
    "batch_probe": ("unit", "count", "processed", "rc", "stage", "held", "enabled"),
    "batch_tail": ("bytes", "calls", "mapped", "fallback", "misplaced", "held", "ns", "blocks"),
    "fault_read": COUNTERS["fault_read"] + COUNTERS["restore_streams"] + COUNTERS["fault_banks"] + ("peak", "max_us"),
    "direct_unmap": ("blocks", "runs", "calls", "total_us", "clean"),
    "direct unmap uncertain": ("bytes", "retained"),
    "file_frames": COUNTERS["file_frames"] + COUNTERS["frame_pressure"] + COUNTERS["frame_readers"] + ("count", "held"),
    "pager_io": ("tested", "direct_read", "direct_write", "read_ns", "native_read_ns",
                 "write_ns", "native_write_ns"),
    "refault_guard": COUNTERS["refault_guard"] + ("sample_in", "sample_out", "active", "ceiling_kib"),
    "pressure_burst": COUNTERS["pressure_burst"] + ("cpu_pages", "gpu_kib", "low_kib", "high_kib", "extra_kib"),
    "deferred_write": COUNTERS["deferred_write"] + COUNTERS["writeback_extents"] +
                      ("worst_us", "fault_posts", "fault_polls", "loans", "loan_posts"),
    "batch_map": ("ok", "count", "size", "scalar_ns", "batch_ns", "processed", "stage", "rc", "held_kib", "cleanup"),
    "pthread_failure": ("stage", "rc", "active"),
    "pool": ("direct_kib", "largest_kib", "flex_kib", "dmem_kib", "file_kib",
             "reserve_kib", "drawn_zero", "drawn_load", "empty", "flex_zero"),
    "memory": ("flexible_free", "dmem", "dmem_peak", "runs", "runs_peak", "runs_max",
               "runs_full", "dmem_failures", "heap", "heap_dmem", "heap_spill"),
    "pulse": ("available_kib", "goal_kib", "hints", "hot_hints", "hot_out", "saved_kib", "worst_us"),
    "direct": ("direct_free_mib", "largest_free_mib"),
    "swap_io": ("pread_max_us", "pwrite_max_us", "batch_max_us", "batch_max_write_us", "batch_max_pages",
                "batch_max_calls", "batch_last_us", "batch_last_write_us", "unlocked_runs",
                "unlocked_pages", "unlocked_retired", "batch_split", "disk_high", "disk_holes") + COUNTERS["spill_spans"],
    "cache": ("resident_kib", "worst_us"),
    "swap_aio": ("enabled", "pending", "rc", "submitted", "completed", "bytes", "fallbacks",
                 "errors", "from_bank", "retired", "max_observed_us"),
    "aio_health": ("limit", "ramp", "draining") + COUNTERS["aio_health"],
    "aio_pairs": ("enabled", "rc") + COUNTERS["aio_pairs"],
    "aio_multi": ("enabled", "rc", "live") + COUNTERS["aio_multi"],
    "aio_queue": ("queued", "high", "worst_us", "wait_rc") + COUNTERS["aio_queue"],
}
MESSAGE = re.compile(rb"(?:radv/ps5: (upload_reserve|bo_usage|hwq|hwcpu|agc_sample|allocation|window32=1|timeline|page_tail|batch_tail|batch_probe|direct_unmap|direct unmap uncertain|split refused|bo_failure|upload growth=|budget |host_heap|heap_relief|cs_failure)"
                     rb"|wine-ps5: (vm_routes|resident_ram|residency|first_touch|fault_bank|fault_read|file_frames|pager_io|refault_guard|pressure_burst|deferred_write|batch_map|exchange|swap_io|swap_aio|aio_health\b|aio_pairs|aio_queue|aio_multi|pool|flexible_gap|iocp exhausted|private small_kib=|private|UMA pace|UMA pulse|UMA probe|UMA recover|UMA retry|UMA skip|UMA demand|UMA placement|vk_memory_failure|pthread_failure|pthread)"
                     rb"|PW_WINE64 (alive|memory)|PC5 (vk_live|vk_sizes|pso_cache|file cache|scratch|descriptor|memory kind=|memory_failure|api_failure|vk_failure))")
NUMBER = re.compile(rb"\b([a-z][a-z0-9_]{0,31})=(-?\d{1,20}|0x[\da-fA-F]{1,16})K?(?=\s|$)")
PARK = re.compile(rb"wine-ps5: parked tid4=([.smarSMAR]{1,256})(?=\s|$)")
BLOCKED = re.compile(rb"wait timed out in thread ([0-9a-fA-F]{4,8}), blocked by ([0-9a-fA-F]{4,8})\b")
PAGE_EVENT = re.compile(rb"wine-ps5: (page_failure|terminate) tid=([0-9a-fA-F]{4,8})\b")
PARK_KINDS = {"s": "single", "m": "multi", "a": "alert", "r": "server"}
OBJECT_KINDS = dict(zip("QWIEMSTPDKFOZX", ("message", "message_set", "completion", "event", "mutex",
                                           "semaphore", "thread", "process", "timer", "keyed", "file",
                                           "other", "no_objects", "mixed")))
OBJECTS = re.compile(rb"wine-ps5: objects tid4=([.qwiemstpdkfozx]{1,256})(?=\s|$)", re.I)
DIALOG = re.compile(rb"wine-ps5: dialog tid=([\da-fA-F]{4,8}) width=(\d{1,5}) height=(\d{1,5}) desktop=(\d{1,5})x(\d{1,5})\b")
ATTACHED = re.compile(rb"wine-ps5: notice phase=attach bits=(32|64)\r?$")
VM_STATUS = re.compile(rb"wine-ps5: vm_status op=(allocate|protect|dispatch|inpage) "
                       rb"status=(0xc0000017|0xc000012d|0xc0000022) bytes=(\d{1,20}) enomem=([01])\r?$")
STATIC = re.compile(rb"wine-ps5: notice phase=static kind=(unknown|fatal|device|memory)\r?$")
NOTICE = re.compile(rb"wine-ps5: notice phase=(?:open kind=(unknown|fatal|device|memory) buttons=([0-6]|9)|"
                    rb"return button=([0-7]|10|11))\r?$")
DESKTOP = re.compile(rb"wsi/videoout: desktop stage=(?:(allocate|map) bytes=(\d{1,16}) rc=(0x[\da-f]{1,8}|0)|"
                     rb"register set=(\d) buffers=(\d) rc=(0x[\da-f]{1,8}|0)|"
                     rb"registered set=(\d) buffers=(\d) bytes=(\d{1,16})|sets count=(\d))\r?$")
GDI = re.compile(rb"PW_WINE64 (?:vulkan frames show failed=(-[1-4])|gdi (pending|retry) seq=(\d{1,20}) "
                 rb"status=(-[1-4]|[0-2]) attempts=(\d{1,10})(?: delay_ms=(16|32|64|128|256))?)\r?$")


def display_event(line):
    if match := DESKTOP.search(line):
        if match[1]:
            return dict(stage=match[1].decode(), bytes=int(match[2]), rc=int(match[3], 0))
        if match[4]:
            return dict(stage="register", set=int(match[4]), buffers=int(match[5]), rc=int(match[6], 0))
        if match[7]:
            return dict(stage="registered", set=int(match[7]), buffers=int(match[8]), bytes=int(match[9]))
        return dict(stage="sets", count=int(match[10]))
    if match := GDI.search(line):
        if match[1]:
            return dict(stage="show", status=int(match[1]))
        event = dict(stage=match[2].decode(), frame_seq=int(match[3]), status=int(match[4]), attempts=int(match[5]))
        if match[6]:
            event["delay_ms"] = int(match[6])
        return event
    return None


SPARSE_FAILURE = re.compile(rb"radv/ps5: sparse (bind|unbind) of (\d{1,20}) bytes at \S+ failed\b")
DEVICE_LOSS = re.compile(rb"err:vkd3d-proton:[^\r\n]*, vr -4\.\r?$")


def kernel_summary(data, pid):
    """Only keep counters. The kernel feed can include past events and unrelated titles."""
    target = str(pid).encode()
    result = {"bytes": len(data), "title_lines": 0, "pid_lines": 0, "pid_exit": 0,
              "pid_memory": 0, "pid_fault": 0, "pid_gpu": 0, "appswap_lines": 0, "pid_appswap": 0}
    for line in io.BytesIO(data):
        if not line.endswith(b"\n") or len(line) > 65536:
            continue
        line = line.rstrip(b"\r\n")
        if b"\r" in line or b"\0" in line:
            continue
        if b"PPSA11018" in line:
            result["title_lines"] += 1
        marker = bool(APPSWAP.search(line))
        result["appswap_lines"] += marker
        # Do not attribute a multi-process message, even when one PID matches.
        match = KERNEL_PID.search(line)
        if not match or match[1] != target or pid <= 0 or len(KERNEL_PID_TAG.findall(line)) != 1:
            continue
        result["pid_lines"] += 1
        result["pid_appswap"] += marker
        for key, pattern in (("pid_exit", rb"terminating|processterm|sessionkilled"),
                             ("pid_memory", rb"memory|allocat|ENOMEM|0x800200(?:23|0c)"),
                             ("pid_fault", rb"fault|exception|signal 11|coredump"),
                             ("pid_gpu", rb"gpu|videoout|sceagc")):
            if re.search(pattern, line, re.I):
                result[key] += 1
    return result


def process_layout(sock, pid, deadline):
    """Read only the live PC5 title's VM metadata. Discard names, offsets and addresses."""
    def receive(length):
        data = bytearray()
        while len(data) < length:
            left = deadline - time.monotonic()
            if left <= 0:
                raise TimeoutError
            sock.settimeout(min(5.0, left))
            block = sock.recv(length - len(data))
            if not block:
                raise EOFError
            data.extend(block)
        return data

    def request(cmd):
        sock.sendall(struct.pack("<IIII", 0xFFAABBCC, cmd, 4, pid))
        if struct.unpack("<I", receive(4))[0] != 0x80000000:
            raise ValueError("status")

    def same_title():
        request(0xBDAA000A)
        owner, title = struct.unpack("<I104x16s64x", receive(188))
        return owner == pid and title.split(b"\0", 1)[0] == b"PPSA11018"

    if not 0 < pid < 2 ** 31 or not same_title():
        return {"status": "inactive"}
    request(0xBDAA0004)
    entries, = struct.unpack("<I", receive(4))
    if not 0 < entries <= 1048576:
        return {"status": "invalid"}
    # The debugger can include overlapping views and out-of-order entries.
    # No sum of virtual spans is a physical residency or a free-space estimate.
    counts = dict(none=0, le16=0, le64=0, le256=0, le1024=0, larger=0)
    small_rw = previous_end = unordered = 0
    for first in range(0, entries, 2048):
        packet = receive(min(2048, entries - first) * 58)
        for start, end, prot in struct.iter_unpack("<32xQQ8xH", packet):
            if end <= start:
                return {"status": "invalid"}
            unordered += start < previous_end
            previous_end = end
            size = end - start
            small_rw += (prot & 3) == 3 and size <= 65536
            category = ("none" if not prot else "le16" if size <= 16384 else "le64" if size <= 65536
                        else "le256" if size <= 262144 else "le1024" if size <= 1048576 else "larger")
            counts[category] += 1
    if not same_title():
        return {"status": "changed"}
    return dict(status="sample", entries=entries, sizes_kib=counts, rw_le64_kib=small_rw,
                unordered_or_overlap=unordered)


def read_pc5_layout(host, pid):
    started = time.monotonic()
    try:
        with socket.create_connection((str(host), 744), timeout=5) as sock:
            result = process_layout(sock, pid, started + 6)
    except (OSError, EOFError, ValueError, struct.error):
        return {"status": "unavailable"}
    result["elapsed_ms"] = round((time.monotonic() - started) * 1000, 3)
    return result


def read_kernel_sample(host, pid):
    """Read the ps5debug-NG kernel-log stream without attaching to any process."""
    try:
        result = subprocess.run(["curl", "-q", "--noproxy", "*", "--no-buffer", "--silent",
                                 "--connect-timeout", "5", "--max-time", "5", "--max-filesize", "1048576",
                                 f"telnet://{host}:3232"], stdin=subprocess.DEVNULL, capture_output=True, timeout=6)
    except (OSError, subprocess.TimeoutExpired):
        return {"status": "unavailable"}
    sample = kernel_summary(result.stdout[:1048576], pid)
    sample["curl"] = result.returncode
    sample["status"] = ("truncated" if result.returncode == 63 or len(result.stdout) > 1048576
                        else "sample" if result.stdout and result.returncode in (0, 28)
                        else "empty" if result.returncode in (0, 28) else "unavailable")
    return sample


def read_file(args, name):
    if not (NAME.fullmatch(name) or name == "next.txt" or ARCHIVE.fullmatch(name)):
        raise ValueError("Недопустимое имя")
    maximum = 32 if name == "next.txt" else MAX_BYTES
    if args.local:
        root = args.local if args.local.is_dir() else args.local.parent
        try:
            with (root / name).open("rb") as stream:
                data = stream.read(maximum + 1)
        except FileNotFoundError:
            return None
    else:
        url = f"ftp://{args.host}:{args.port}/data/prospero-win/logs/{name}"
        result = subprocess.run(["curl", "-q", "--silent", "--show-error", "--noproxy", "*",
                                 "--connect-timeout", "5", "--max-time", "6", "--max-filesize",
                                 str(maximum), url], capture_output=True, timeout=6)
        if result.returncode == 78:
            return None
        if result.returncode:
            raise ValueError(f"FTP {name}, curl {result.returncode}")
        data = result.stdout
    if len(data) > maximum:
        raise ValueError(f"Превышен предел {name}")
    return data


def select_slot(args):
    if args.local and not args.local.is_dir():
        match = NAME.fullmatch(args.local.name)
        if not match or not args.local.is_file():
            raise ValueError("Нужен каталог с next.txt либо session-N.log")
        return int(match[1])
    raw = (read_file(args, "next.txt") or b"").strip()
    if not re.fullmatch(rb"[0-7]", raw):
        raise ValueError("Недоступен или повреждён next.txt")
    return (int(raw) - 1) % 8


def merge(parts):
    records = {}
    identity = None
    for data in parts:
        if data is None:
            continue
        # Ignore the still-growing fragment at the tail, never a partial record.
        lines = data[:data.rfind(b"\n") + 1].splitlines()
        if not lines or not IDENTITY.fullmatch(lines[0]):
            raise ValueError("Нет заголовка поколения")
        if identity is not None and identity != lines[0]:
            raise ValueError("Несовместимые поколения")
        identity = lines[0]
        for line in lines[1:]:
            if line.startswith(b"PW_REPORT/"):
                raise ValueError("Смена поколения внутри файла")
            match = PERF["RECORD"].match(line)
            if not match:
                continue
            seq = int(match[1])
            if seq in records and records[seq] != line:
                raise ValueError(f"Конфликт seq={seq}")
            records[seq] = line
    return identity, records


def archive_kernel_summary(archive, names, pid):
    parts = [item for item in archive.infolist() if item.filename in names]
    if (len(parts) != len({item.filename for item in parts}) or
            any(item.file_size > KERNEL_MAX or item.compress_type not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED)
                for item in parts)):
        raise ValueError("Некорректный набор системных журналов PC5")
    result = kernel_summary(b"", pid)
    for item in parts:
        # Process the two rotated files separately. Never join partial lines.
        with archive.open(item) as source:
            data = source.read(KERNEL_MAX + 1)
        if len(data) != item.file_size:
            raise ValueError("Некорректный размер системного журнала PC5")
        sample = kernel_summary(data, pid)
        for key, value in sample.items():
            result[key] += value
    result["parts"] = len(parts)
    return result


def snapshot(args, kernel_archive=None):
    if getattr(args, "archive", None):
        blob = read_file(args, args.archive)
        if not blob:
            raise ValueError("Архив PC5 не найден")
        try:
            with zipfile.ZipFile(io.BytesIO(blob)) as archive:
                # 2.7 includes kernel messages without the PW_REPORT header.
                # Use the exact archive stem so a profile ending in "-kernel" still works.
                kernel = {args.archive[:-4] + tail for tail in ("-kernel.log", "-kernel-earlier.log")}
                parts = [i for i in archive.infolist() if i.filename.endswith(".log")
                         and i.filename not in kernel and "/" not in i.filename and "\\" not in i.filename]
                if not 1 <= len(parts) <= 4 or sum(i.file_size for i in parts) > MAX_BYTES * 3:
                    raise ValueError("Некорректный набор частей журнала PC5")
                identity, records = merge([archive.read(i) for i in parts])
                if kernel_archive is not None and identity:
                    pid = int(IDENTITY.fullmatch(identity)[2])
                    kernel_archive.update(archive_kernel_summary(archive, kernel, pid))
        except (zipfile.BadZipFile, EOFError, RuntimeError) as exc:
            raise ValueError("Не удалось прочитать архив PC5") from exc
        if not identity:
            raise ValueError("В архиве нет заголовка сеанса")
        return None, identity, records
    for attempt in range(2):
        slot = select_slot(args)
        stem = f"session-{slot}"
        parts = [read_file(args, stem + suffix) for suffix in (".start.log", ".previous.log", ".log")]
        if select_slot(args) != slot or parts[-1] is None:
            continue
        try:
            identity, records = merge(parts)
        except ValueError:
            if attempt:
                raise
            continue
        if identity:
            return slot, identity, records
    raise ValueError("Поколение изменилось во время опроса или нет активного журнала")


def aio_fields(tag, row, data, line):
    """Reject incomplete snapshots before updating either gauges or counters."""
    if tag == "aio_health":
        # The limit may fall while requests from the old window still
        # own slots. Cumulative faults can precede a later recovery.
        return (len(row) == len(GAUGES[tag]) and all(0 <= v < 1 << 64 for v in row.values())
                and row["limit"] in (1, 2, 4, 8)
                and (not row["ramp"] or row["ramp"] == row["limit"] < 8)
                and row["draining"] in (0, 1) and row["resumes"] <= row["stalls"])
    status = "wait_rc" if tag == "aio_queue" else "rc"
    if (len(row) != len(GAUGES[tag]) or not -(1 << 31) <= row[status] < 1 << 31 or
            any(not 0 <= value < 1 << 64 for key, value in row.items() if key != status)):
        return False
    if tag == "aio_multi":
        return (row["enabled"] in (0, 1) and row["live"] <= 2 and row["errors"] <= row["calls"]
                and not (row["enabled"] and (row["errors"] or row["rc"])))
    if tag == "aio_queue":
        # A timed-out wait may observe completion during its final poll.
        return (row["queued"] <= row["high"] <= 2 and
                row["posted"] + row["discarded"] <= row["sealed"] and
                max(row["resumed"], row["timeout"]) <= row["waits"])
    depth = data.get("depth", 2)
    if (row["enabled"] not in (0, 1) or not 2 <= depth <= 16 or
            ("depth" not in data and b" depth=" in line)):
        return False
    row["depth"] = depth
    if tag == "swap_aio":
        return row["pending"] <= depth and row["completed"] <= row["submitted"]
    if (row["deletes"] + row["fallbacks"] > row["polls"] or row["held"] > depth or
            (row["enabled"] and (row["rc"] or row["held"] or row["fallbacks"]))):
        return False
    if not any(k in data for k in AIO_WIDE):
        return True
    if not all(0 <= data.get(k, -1) < 1 << 64 for k in AIO_WIDE):
        return False
    row.update({k: data[k] for k in AIO_WIDE})
    # A verified vector path can be disabled later. Each vector operation
    # covers at least two live IDs. Single completions use scalar calls.
    return (row["verified"] in (0, depth) and (not row["enabled"] or row["verified"] == depth)
            and row["peak"] <= max(1, row["verified"])
            and 2 * row["polls"] <= row["polled_ids"] <= depth * row["polls"]
            and 2 * row["deletes"] <= row["deleted_ids"] <= depth * row["deletes"]
            and row["deleted_ids"] <= row["polled_ids"])


def delta(name, rows):
    if len(rows) < 2:
        return {}
    keys = COUNTERS[name]
    # Earlier PC5 versions logged vector calls without ID counts. Never
    # invent a zero baseline for the first extended sample in a mixed log.
    if name == "aio_pairs" and all("polled_ids" in row for _, row in rows):
        keys += AIO_IDS
    prev_time, first = rows[0]
    for tick, curr in rows[1:]:
        if tick <= prev_time or any(curr[k] < first[k] for k in keys):
            return {"reset": True}
        prev_time, first = tick, curr
    elapsed = rows[-1][0] - rows[0][0]
    result = {k: rows[-1][1][k] - rows[0][1][k] for k in keys}
    result["elapsed_s"] = round(elapsed / NS, 6)
    if name == "alive":
        result["cpu_ms_per_s"] = round(result["cpu_ms"] * NS / elapsed, 2)
    elif name == "hwq":
        for key in ("busy", "gap"):
            result[key + "_ms"] = result.pop(key + "_ticks") / 100000
        result["inflight_end"] = rows[-1][1]["submitted"] - rows[-1][1]["completed"]
    elif name == "agc_sample" and result["batches"]:
        for stage in ("flush", "submit", "suspend"):
            result[stage + "_us_per_batch"] = round(result[stage + "_ns"] / (1000 * result["batches"]), 3)
    elif name == "aio_queue" and result["waits"]:
        result["mean_wait_us"] = round(result["wait_us"] / result["waits"], 2)
    elif name == "swap_io":
        for op in ("pread", "pwrite"):
            calls = result[op + "_calls"]
            if calls:
                result[op + "_mean_us"] = round(result[op + "_us"] / calls, 2)
                result[op + "_mean_kib"] = round(result[op + "_bytes"] / (1024 * calls), 2)
    elif name == "swap_batches" and result["batch_count"]:
        # Duration counters are independently truncated to microseconds.
        other = result["batch_us"] - result["batch_pwrite_us"]
        if other >= -1:
            result["other_us"] = max(0, other)
            result["mean_us"] = round(result["batch_us"] / result["batch_count"], 2)
    return result


def record_time(line):
    header = PERF["RECORD"].match(line)
    return int(header[2]) * NS + int((header[3] or b"").ljust(9, b"0"))


def report_flips(report, pacing, records, last, until):
    # The HUD header dates the interval. Its chunks can be logged after
    # the cutoff. Read only that burst, without advancing any other metric.
    if until is not None and pacing.header is not None:
        for n in range(last + 1, max(records, default=last) + 1):
            line = records.get(n)
            if line is None:
                pacing.finish()
                break
            if b"pw_pc5_hud:" not in line:
                continue
            for tick, _, tag, data in PERF["records"](io.BytesIO(line + b"\n")):
                if tag == b"pw_pc5_hud: second":
                    pacing.finish()
                elif tag == b"pw_pc5_hud: flips":
                    pacing.chunk(tick, n, data)
            if pacing.header is None:
                break
    # A snapshot may end mid-burst. Keep incomplete samples for the next
    # snapshot, and drain accepted intervals exactly once.
    if pacing.header is not None and len(pacing.samples) == pacing.header["flip_count"]:
        pacing.finish()
    flips = [x for group in pacing.by_second.values() for x in group]
    pacing.by_second.clear()
    if flips:
        report.update(PERF["flip_stats"](flips))


# These three producers report window totals, unlike cumulative AGC
# counters. Never difference them or infer a refresh rate from an FPS label.
_LSFG = re.compile(rb"\bpc5_lsfg: real=(\d{1,10}) generated=(\d{1,10}) shown=(\d{1,10}) "
                   rb"elapsed_us=(\d{1,18}) factor=([23])\s*$")
_RESOLVE = re.compile(rb"\bpc5_lsfg: resolve transfer=(SDR|PQ10) format=(\d{1,5}) in_place=1\s*$")
_WINDOWS = {
    b"pc5_lsfg: cpu ": ("lsfg_host", "samples misses reuse_us submit_us extra_us real_us max_reuse_us max_submit_us"),
    b"PC5 scanout ": ("scanout", "submitted confirmed delayed stale errors software_peak native_peak declined "
                      "queue_us max_queue_us observed_us max_observed_us wait_us max_wait_us"),
}


def display_window(groups, line, tick, since):
    """Report presentation calls separately from observed display serials."""
    if match := _LSFG.search(line):
        real, extra, shown, us, factor = map(int, match.groups())
        if (not real or shown != real + extra or extra > real * (factor - 1) or us < 1_000_000 or
                (since is not None and tick - us * 1000 < since)):
            return
        totals = groups.setdefault("lsfg", dict(real=0, generated=0, shown=0, elapsed_us=0, windows=0))
        for key, value in zip(("real", "generated", "shown", "elapsed_us"), (real, extra, shown, us)):
            totals[key] += value
        totals["windows"] += 1
        return
    for prefix, (name, fields) in _WINDOWS.items():
        if prefix not in line:
            continue
        values = line.partition(prefix)[2].split()
        keys = fields.split()
        if len(values) != len(keys):
            return
        row = {}
        for key, field in zip(keys, values):
            label, _, value = field.partition(b"=")
            if label != key.encode() or not value.isdigit() or len(value) > 20:
                return
            row[key] = int(value)
        if not row[keys[0]] or row.get("misses", 0) > row[keys[0]]:
            return
        totals = groups.setdefault(name, {})
        for key, value in row.items():
            old = totals.get(key, 0)
            totals[key] = max(old, value) if key.startswith("max_") or key.endswith("_peak") else old + value
        return


def display_means(groups):
    if totals := groups.get("lsfg"):
        for name in ("real", "generated", "shown"):
            totals[name + "_fps"] = round(totals[name] * 1_000_000 / totals["elapsed_us"], 3)
    for name in ("lsfg_host", "scanout"):
        if row := groups.get(name):
            n = row.get("samples", row.get("submitted"))
            for key, value in list(row.items()):
                if key.endswith("_us") and not key.startswith("max_"):
                    denom = row["confirmed"] if key == "observed_us" else n
                    if denom:
                        row["mean_" + key] = round(value / denom, 3)


def summarize(slot, identity, records, after=0, baseline=None, since=None, until=None):
    cycle, pid, epoch = map(int, IDENTITY.fullmatch(identity).groups())
    seqs = sorted(records)
    new = [n for n in seqs if n > after and (since is None or record_time(records[n]) >= since)
           and (until is None or record_time(records[n]) <= until)]
    report = dict(slot=slot, cycle=cycle, pid=pid, time=epoch, records=len(new))
    base = baseline or {}
    if not new:
        if "pacing" in base:
            report_flips(report, base["pacing"], records, after, until)
        return report, base
    counters = {k: [base[k]] if k in base else [] for k in COUNTERS}
    last, failed, descriptors, windows, probes = {}, [], [], [], []
    # The title samples DMEM and cumulative first touches on the same
    # heartbeat. Pair only complete records from one contiguous sequence.
    vm_pending = base.get("vm_pending")
    vm_previous = base.get("vm_previous")
    vm_burst = None
    recovery, retries, tails, refused = [], [], [], []
    skips, skip_counts = [], {}
    memory_events = []
    hw = base.get("pending_hw", {})
    elapsed = frames = zero = longest = samples = 0
    streak = base.get("streak", 0)
    gpu = gpu_ns = cpu = cpu_ns = 0
    gaps = misses = oom = waits = 0
    pacing = base.get("pacing") or PERF["FlipReports"]()
    prev = after if base and after else new[0] - 1
    first_failure = base.get("first_failure")
    exhaustion = []
    park = base.get("park")
    objects = base.get("objects")
    dialogs, notices, display_events, vm_status, commits = [], [], [], [], []
    sparse = []
    device_loss = base.get("device_loss")
    loss_reports = 0
    blocked, faults, terminating = [], [], []
    post_frames = post_ns = 0
    last_hud = base.get("last_hud", -1)
    first_tick = None
    last_tick = base.get("last_tick", 0)
    hud_gaps = 0
    display = {}
    mode = base.get("lsfg_mode")
    debug_stamp = base.get("debug_stamp")
    for n in new:
        line = records[n]
        tick = record_time(line)
        if tick < last_tick:
            raise ValueError(f"Убывание времени seq={n}")
        if first_tick is None:
            first_tick = tick
        last_tick = tick
        if n != prev + 1:
            vm_pending = vm_previous = None
            debug_stamp = None
            mode = None  # a replacement chain may be in the missing records
            gaps += 1
            misses += n - prev - 1
            streak = 0
            pacing.finish()
            park = None
            objects = None
        prev = n
        if b"pc5_lsfg:" in line or b"PC5 scanout " in line:
            if match := _RESOLVE.search(line):
                mode = dict(transfer=match[1].decode(), format=int(match[2]), seq=n)
            elif b"pc5_lsfg: presentation interrupted" in line or b"real frames only" in line:
                mode = None
            display_window(display, line, tick, since)
        if b"pw_pc5_hud:" in line or b"direct memory free=" in line:
            for _, _, tag, data in PERF["records"](io.BytesIO(line + b"\n")):
                if tag == b"direct":
                    last["direct"] = data
                if tag == b"pw_pc5_hud: flips":
                    pacing.chunk(tick, n, data)
                if tag != b"pw_pc5_hud: second":
                    continue
                count, ns, hud = data.get("presented", -1), data.get("elapsed_ns", 0), data.get("hud", -1)
                # Debug includes raw flip samples but lacks the older
                # presented / elapsed_ns pair. Validate its complete
                # bursts independently without estimating elapsed time.
                if ("presented" not in data and "elapsed_ns" not in data and "fps" in data
                        and "frame_us" in data and hud > last_hud):
                    if last_hud >= 0 and hud != last_hud + 1:
                        hud_gaps += hud - last_hud - 1
                    last_hud = hud
                    if since is None or (debug_stamp is not None and debug_stamp >= since):
                        pacing.start(tick, n, data)
                    else:
                        pacing.finish()
                    debug_stamp = tick
                    continue
                if (not (0 <= count < 1 << 32 and 0 < ns < 1 << 64 and hud > last_hud)
                        or (since is not None and tick - ns < since)):
                    pacing.header = None
                    continue
                if last_hud >= 0 and last_hud != hud - 1:
                    streak = 0
                    hud_gaps += hud - last_hud - 1
                last_hud = hud
                pacing.start(tick, n, data)
                if data.get("flip_count") != count:
                    pacing.header = None
                frames += count
                elapsed += ns
                samples += 1
                zero += not count
                streak = 0 if count else streak + ns
                longest = max(longest, streak)
                if first_failure and tick - ns >= first_failure:
                    post_frames += count
                    post_ns += ns
                if 0 <= data.get("gpu", -1) <= 100:
                    gpu += data["gpu"] * ns
                    gpu_ns += ns
                if 0 <= data.get("cpu", -1) <= 100:
                    cpu += data["cpu"] * ns
                    cpu_ns += ns
            continue
        if PERF["OOM"].search(line):
            oom += 1
        if b"err:vkd3d-proton:" in line and DEVICE_LOSS.search(line):
            loss_reports += 1
            if device_loss is None:
                device_loss = dict(seq=n, t=round(tick / NS, 6),
                                   sparse=b"Failed to perform sparse binding," in line)
        if b"radv/ps5: sparse " in line or b"radv/ps5: map fixed " in line:
            event = None
            if failure := SPARSE_FAILURE.search(line):
                event = dict(op=failure[1].decode(), bytes=int(failure[2]))
            elif b"radv/ps5: sparse split mapped " in line:
                event = dict(op="mapped")
            elif b"radv/ps5: sparse source " in line:
                event = dict(op="source")
            elif b"radv/ps5: sparse partial " in line:
                event = dict(op="partial")
            elif b"radv/ps5: map fixed " in line:
                event = dict(op="map_error")
            if event:
                # Keep only numeric fields. Drop addresses and unrelated messages.
                keys = (b"bytes", b"block", b"blocks", b"offset", b"pieces", b"source_bytes",
                        b"direct", b"flexible", b"mapped", b"rc", b"misplaced", b"cleanup", b"src", b"dst")
                event.update({k.decode(): int(v, 16 if v.startswith(b"0x") else 10)
                              for k, v in NUMBER.findall(line) if k in keys})
                sparse.append(dict(seq=n, t=round(tick / NS, 6), **event))
        if b"[ScePthread/System] Internal Memory is running out" in line:
            exhaustion.append(dict(seq=n, t=round(tick / NS, 6)))
        if b"wait timed out in thread " in line:
            waits += 1
            if pair := BLOCKED.search(line):
                event = dict(seq=n, t=round(tick / NS, 6), waiter=pair[1].decode().lower(),
                             owner=pair[2].decode().lower())
                owner = int(pair[2], 16)
                if park and 0 <= tick - park[0] <= 6 * NS and 0 < owner <= 1024 and owner % 4 == 0:
                    code = park[1][owner // 4 - 1:owner // 4]
                    event["sample_age_ms"] = round((tick - park[0]) / 1e6, 3)
                    event["owner_park"] = PARK_KINDS.get(code.lower(), "unobserved")
                    event["same_generation"] = code.isupper()
                if objects and 0 <= tick - objects[0] <= 6 * NS and 0 < owner <= 1024 and owner % 4 == 0:
                    code = objects[1][owner // 4 - 1:owner // 4]
                    if code.upper() in OBJECT_KINDS:
                        event["owner_object"] = OBJECT_KINDS[code.upper()]
                        event["timed"] = code.islower()
                        event["object_age_ms"] = round((tick - objects[0]) / 1e6, 3)
                blocked.append(event)
        if b"wine-ps5: objects" in line:
            sample = OBJECTS.search(line)
            objects = (tick, sample[1].decode()) if sample else None
            continue
        if b"wine-ps5: commit_edges " in line or b"wine-ps5: commit_recovery " in line:
            edge = b"wine-ps5: commit_edges " in line
            keys = (("bytes", "offset", "code", "vprot", "shared") if edge else
                    ("bytes", "offset", "fresh", "runs", "protect", "phase", "restored", "retry", "status"))
            fields = {m[1].decode(): int(m[2], 16 if m[2].startswith(b"0x") else 10)
                      for m in NUMBER.finditer(line) if m[1].decode() in keys}
            if (len(fields) == len(keys) and all(0 <= v < 1 << 64 for v in fields.values())
                    and fields["offset"] < 16384 and fields["bytes"] > 0
                    and (fields["code"] <= 15 and fields["shared"] <= 3 if edge else
                         fields["fresh"] <= fields["bytes"] and fields["runs"] >= 1
                         and fields["phase"] <= 2 and fields["retry"] <= 1 and fields["restored"] <= 1)):
                commits.append(dict(seq=n, t=round(tick / NS, 6), op="edges" if edge else "recovery", **fields))
            continue
        if b"wine-ps5: vm_status " in line:
            if match := VM_STATUS.search(line):
                op, code, size, enomem = match[1].decode(), int(match[2], 16), int(match[3]), int(match[4])
                if ((op in ("allocate", "protect") or not size) and size < 1 << 64 and
                        (op == "protect" and enomem if code == 0xc0000022 else not enomem)):
                    vm_status.append(dict(seq=n, t=round(tick / NS, 6), op=op, status=code,
                                          bytes=size, enomem=enomem))
            continue
        if b"wine-ps5: notice " in line:
            if notice := NOTICE.search(line):
                data = (dict(phase="open", kind=notice[1].decode(), buttons=int(notice[2])) if notice[1]
                        else dict(phase="return", button=int(notice[3])))
                notices.append(dict(seq=n, t=round(tick / NS, 6), **data))
            elif notice := ATTACHED.search(line):
                notices.append(dict(seq=n, t=round(tick / NS, 6), phase="attach", bits=int(notice[1])))
            elif notice := STATIC.search(line):
                notices.append(dict(seq=n, t=round(tick / NS, 6), phase="static", kind=notice[1].decode()))
            continue
        if b"wsi/videoout: desktop " in line or b"PW_WINE64 " in line:
            if event := display_event(line):
                display_events.append(dict(seq=n, t=round(tick / NS, 6), **event))
                continue
        if dialog := DIALOG.search(line):
            dialogs.append(dict(seq=n, t=round(tick / NS, 6), tid=dialog[1].decode().lower(),
                                width=int(dialog[2]), height=int(dialog[3]),
                                desktop_width=int(dialog[4]), desktop_height=int(dialog[5])))
            continue
        if b"wine-ps5: parked" in line:
            sample = PARK.search(line)
            park = (tick, sample[1].decode()) if sample else None
            continue
        if event_match := PAGE_EVENT.search(line):
            data = {x[1]: int(x[2], 16 if x[2].startswith(b"0x") else 10)
                    for x in NUMBER.finditer(line, event_match.end())}
            event = dict(seq=n, t=round(tick / NS, 6), tid=event_match[2].decode().lower())
            if event_match[1] == b"page_failure" and data.get(b"restore") in (0, 1):
                faults.append(dict(event, restore=data[b"restore"], file=data.get(b"file", 0),
                                   cause=data.get(b"cause")))
            if event_match[1] == b"terminate" and data.get(b"final") in (0, 1) and b"code" in data:
                terminating.append(dict(event, code=data[b"code"], final=data[b"final"]))
            continue
        m = MESSAGE.search(line)
        if not m:
            continue
        tag = m[m.lastindex].decode("ascii").rstrip()
        tag = {"file cache": "cache", "UMA pulse": "pulse", "UMA pace": "pace"}.get(tag, tag)
        data = {x[1].decode("ascii"): int(x[2], 0 if x[2].startswith(b"0x") else 10)
                for x in NUMBER.finditer(line, m.start())}
        if tag in GAUGES:
            row = {k: data[k] for k in GAUGES[tag] if k in data}
            if tag in ("swap_aio", "aio_health", "aio_pairs", "aio_queue", "aio_multi"):
                if not aio_fields(tag, row, data, line):
                    continue
            if tag == "resident_ram":
                sizes = re.search(rb"\bbins=(\d{1,20})/(\d{1,20})/(\d{1,20})/(\d{1,20})(?=\s|$)", line)
                if sizes:
                    row.update(zip(("le256", "le1024", "le4096", "larger"), map(int, sizes.groups())))
            if tag == "swap_aio":
                report["aio_sample"] = dict(seq=n, t=round(tick / NS, 6))
            if tag == "UMA skip" and row.get("bytes", 0) > 0 and row.get("reason", 0) > 0:
                reason = str(row["reason"])
                skip_counts[reason] = skip_counts.get(reason, 0) + 1
                skips.append(dict(seq=n, t=round(tick / NS, 6), **row))
            if tag == "residency":
                vm_pending = ((n, tick, row) if row.get("direct_kib", -1) >= 0 else None)
            elif tag == "first_touch" and vm_pending:
                first, stamp, raw = vm_pending
                vm_pending = None
                if 0 <= tick - stamp <= NS // 10 and row.get("filled_kib", -1) >= 0:
                    if vm_previous:
                        prior, when, used, filled = vm_previous
                        growth = raw["direct_kib"] - used
                        touches = row["filled_kib"] - filled
                        if (0 < stamp - when <= 7 * NS and growth > 0 and touches >= 0 and
                                (not vm_burst or growth > vm_burst["growth_kib"])):
                            vm_burst = dict(first_seq=prior, last_seq=first, elapsed_ms=round((stamp - when) / 1e6, 3),
                                            growth_kib=growth, first_touch_kib=touches,
                                            excess_kib=max(0, growth - touches))
                    vm_previous = first, stamp, raw["direct_kib"], row["filled_kib"]
            if tag == "batch_probe":
                if row.get("unit") in (16384, 32768, 65536) and len(row) == len(GAUGES[tag]):
                    last["batch_probe_" + str(row["unit"])] = row
            elif tag == "pager_io":
                if b"pager_io mode=native " in line:
                    ok = data.get("readback")
                    if (ok in (0, 1) and data.get("verified_bytes") == ok * 32768 and
                            data.get("direct_read") == data.get("direct_write") == 1 and "aio_rc" in data
                            and data.get("positioned_bytes", 0) in (0, 16384)):
                        last[tag] = dict(mode="native", direct_read=1, direct_write=1, readback=ok,
                                         verified_bytes=data["verified_bytes"], aio_rc=data["aio_rc"])
                        if "positioned_bytes" in data:
                            last[tag]["positioned_bytes"] = data["positioned_bytes"]
                    continue
                if (len(row) == len(GAUGES[tag]) and min(row.values()) >= 0 and row["tested"] <= 1
                        and max(row["direct_read"], row["direct_write"]) <= row["tested"]):
                    # R114 had a single budget. In R115 each operation
                    # can finish and be selected independently.
                    details = ("read_tested", "write_tested", "read_pairs", "write_pairs",
                               "read_wins", "write_wins", "read_stop", "write_stop")
                    if any(k in data for k in details):
                        if not all(data.get(k, -1) >= 0 for k in details):
                            continue
                        if (max(data["read_tested"], data["write_tested"]) != row["tested"]
                                or data["read_pairs"] > 8 or data["write_pairs"] > 5
                                or any(data[k + "_wins"] > data[k + "_pairs"] or data[k + "_stop"] > 5
                                       or row["direct_" + k] > data[k + "_tested"] for k in ("read", "write"))):
                            continue
                        row.update({k: data[k] for k in details})
                    last[tag] = row
            elif tag == "direct_unmap":
                if (len(row) == len(GAUGES[tag]) and min(row.values()) >= 0 and row["clean"] <= 1
                        and 0 < row["runs"] <= row["calls"] and 16 * row["runs"] <= row["blocks"]):
                    last[tag] = row
                    report["unmap_samples"] = report.get("unmap_samples", 0) + 1
                    for key in ("blocks", "runs", "calls", "total_us"):
                        field = "sampled_unmap_" + key
                        report[field] = report.get(field, 0) + row[key]
            elif tag == "direct unmap uncertain":
                if row.get("retained") == 16 and row.get("bytes") in (262144, 524288, 1048576):
                    last["uncertain_unmap"] = row
                    report["unmap_quarantines"] = report.get("unmap_quarantines", 0) + 1
            elif tag == "batch_tail":
                if (len(row) == len(GAUGES[tag]) and min(row.values()) >= 0 and row["mapped"] <= row["blocks"]
                        and row["mapped"] <= 16 * row["calls"]):
                    last[tag] = row
                    report["batch_samples"] = report.get("batch_samples", 0) + 1
                    for key in ("calls", "mapped", "fallback", "misplaced", "held", "ns"):
                        field = "sampled_batch_" + key
                        report[field] = report.get(field, 0) + row[key]
            elif tag == "vk_sizes":
                if row.get("sparse") in (0, 1) and len(row) == len(GAUGES[tag]):
                    last["vk_sizes_" + str(row["sparse"])] = row
            elif row:
                last["memory_kib" if tag == "memory" else tag] = row
        # Keep older fault_read lines valid even if the new bank fields are absent.
        if tag == "fault_read" and all(data.get(k, -1) >= 0 for k in COUNTERS["restore_streams"]):
            counters["restore_streams"].append((tick, data))
        if tag == "deferred_write" and all(data.get(k, -1) >= 0 for k in COUNTERS["writeback_extents"]):
            counters["writeback_extents"].append((tick, data))
        if tag == "file_frames" and all(data.get(k, -1) >= 0 for k in COUNTERS["frame_pressure"]):
            counters["frame_pressure"].append((tick, data))
        if tag == "file_frames" and all(data.get(k, -1) >= 0 for k in COUNTERS["frame_readers"]):
            counters["frame_readers"].append((tick, data))
        if tag == "fault_read" and all(data.get(k, -1) >= 0 for k in COUNTERS["fault_banks"]):
            counters["fault_banks"].append((tick, data))
        if tag == "swap_io" and all(data.get(k, -1) >= 0 for k in COUNTERS["spill_spans"]):
            if data["spans"] * 2 <= data["span_pages"] <= data["spans"] * 16:
                counters["spill_spans"].append((tick, data))
        if tag == "swap_io" and all(data.get(k, -1) >= 0 for k in COUNTERS["swap_batches"]):
            counters["swap_batches"].append((tick, data))
        if tag in COUNTERS and all(data.get(k, -1) >= 0 for k in COUNTERS[tag]):
            if tag in ("hwq", "hwcpu"):
                if data.get("ns", 0) > 0:
                    hw.setdefault(data["ns"], {})[tag] = data
            else:
                counters[tag].append((tick, data))
        if tag == "descriptor":
            row = {k: data[k] for k in ("class", "flags", "count", "padded", "sets", "stride", "offset",
                                        "bytes", "status", "init_us", "live_bytes") if k in data}
            stage = re.search(rb"\bstage=(allocate|create|fill|host|map)\b", line)
            if stage:
                row["stage"] = stage[1].decode("ascii")
            descriptors.append(row)
        if tag in ("bo_failure", "upload growth=", "vk_memory_failure", "memory_failure",
                   "api_failure", "vk_failure", "cs_failure"):
            # A refused speculative growth may be recovered on the next line.
            # Keep each layer distinct and never infer a device loss from it.
            keys = ("bytes", "align", "domain", "flags", "priority", "reclaim", "driver", "extent",
                    "result", "type", "mapped", "pointer", "imported", "exported", "mask", "pooled",
                    "status", "growth", "requested", "retry", "words", "required", "hr", "vr", "size",
                    "dim", "width", "height", "depth", "format", "heap_flags", "count")
            event = dict(seq=n, t=round(tick / NS, 6), kind=tag.split()[0],
                         **{k: data[k] for k in keys if k in data})
            stage = re.search(rb"\bstage=(sparse_object|sparse_va|object|replay|window|backing|import_object)\b", line)
            if stage:
                event["stage"] = stage[1].decode("ascii")
            if tag == "api_failure":
                api = re.search(rb"\bmethod=((?:d3d12_|dxgi_vk_swap_chain_)[A-Za-z0-9_]{1,96}) stage=([a-z_]{1,32})\b", line)
                if api:
                    event.update(method=api[1].decode("ascii"), stage=api[2].decode("ascii"))
            memory_events.append(event)
        if tag == "window32=1":
            stage = re.search(rb"\bstage=(metadata|reserve|window|deadline|limit|available|allocate|map|misplaced|headroom|success|batch|changed)\b", line)
            keys = ("bytes", "direct", "blocks", "align", "phys_align", "pool", "first", "last", "rc", "unmap", "us")
            if stage and all(k in data for k in keys) and 0 <= data["direct"] <= data["bytes"]:
                entry = dict(seq=n, t=round(tick / NS, 6), stage=stage[1].decode("ascii"),
                             **{k: data[k] for k in keys})
                for k in ("page_level", "skipped", "groups", "mapped", "held", "reprobes", "budget_us"):
                    if k in data:
                        entry[k] = data[k]
                windows.append(entry)
        if tag == "UMA probe":
            keys = ("bytes", "available", "largest", "query_us", "total_us", "saved_kib", "hot_out")
            if all(data.get(k, -1) >= 0 for k in keys):
                probes.append(dict(seq=n, t=round(tick / NS, 6),
                                   **{k: data[k] for k in keys + ("clean_kib", "cpu_kib", "queries", "walk_flags") if k in data}))
        if tag == "private small_kib=" and "small_kib" in data:
            last["small_commit"] = {k: data[k] for k in ("small_kib", "filled_mib", "issued_mib") if k in data}
        if tag in ("UMA recover", "UMA retry", "page_tail", "split refused"):
            dest, keys = {
                "UMA recover": (recovery, ("bytes", "before", "clean", "private", "hot", "after", "largest", "scanned", "retry", "us")),
                "UMA retry": (retries, ("bytes", "type", "result")),
                "page_tail": (tails, ("bytes", "blocks", "page_level", "skipped", "reserve_failed", "failed", "rc", "us")),
                "split refused": (refused, ("bytes", "direct", "blocks", "map_failed", "align", "first", "rc", "metadata", "small", "timeout", "capacity")),
            }[tag]
            if all(k in data for k in keys):
                entry = dict(seq=n, t=round(tick / NS, 6), **{k: data[k] for k in keys})
                if tag == "UMA recover":
                    entry.update({k: data[k] for k in ("checks", "valid", "extensions", "wide", "limit_us", "dips",
                                                        "stop", "peak", "goal", "cpu_zero", "cpu_restore", "exchange_pages", "joined_us",
                                                        "paired", "singles", "missed", "guard", "retained", "contended",
                                                        "waiters", "demand", "cohort", "reserved",
                                                        "walk_first", "walk_last", "queries", "rebound", "handoff")
                                  if k in data})
                if tag in ("page_tail", "split refused"):
                    entry.update({k: data[k] for k in ("races", "reprobes", "shrinks", "stale",
                                                       "budget_us", "elapsed_us", "batched", "misses") if k in data})
                if tag == "split refused":
                    entry.update({k: data[k] for k in ("stage", "last_align", "last_extent", "last_request", "last_skip")
                                  if k in data})
                    # The old driver reported only the direct part. A flexible tail
                    # may already have completed the mapping before the reserve check.
                    entry["direct_gap"] = max(0, data["bytes"] - data["direct"])
                    if 0 <= data.get("flex", -1) <= entry["direct_gap"]:
                        entry["flex"] = data["flex"]
                        entry["shortfall"] = entry["direct_gap"] - data["flex"]
                    elif "flex" not in data:
                        entry["shortfall"] = entry["direct_gap"]
                        entry["upper_bound"] = True
                if tag == "page_tail":
                    entry.update({k: data[k] for k in ("first_align", "direct", "flex", "plan", "fit", "reserve_need")
                                  if k in data})
                dest.append(entry)
        if (tag == "allocation" and data.get("result") in (-2, -1)) or (
                tag in ("descriptor", "memory kind=") and data.get("status") in (0x8007000e, -2147024882)):
            failed.append(dict(seq=n, t=round(tick / NS, 6), **{k: data[k] for k in (
                "bytes", "type", "heap", "flags", "internal", "driver", "extent", "result", "status") if k in data}))
            first_failure = first_failure or tick
    pending_hw = {}
    latest_hw = max(hw, default=0)
    for stamp, pair in hw.items():
        if len(pair) == 2 and pair["hwq"]["completed"] <= pair["hwq"]["submitted"]:
            for tag, row in pair.items():
                counters[tag].append((stamp, row))
        elif stamp == latest_hw and len(pair) == 1:
            pending_hw[stamp] = pair
    report.update(first_seq=new[0], last_seq=new[-1], gaps=gaps, missing=misses,
                  first_t=round(first_tick / NS, 6), last_t=round(last_tick / NS, 6),
                  oom_text=oom, failed_reports=len(failed), wait_timeouts=waits)
    if failed:
        report.update(failures=failed[-6:])
    if memory_events:
        report.update(memory_events=memory_events[-16:])
    if exhaustion:
        report.update(pthread_warnings=exhaustion[-6:])
    if blocked:
        report.update(blocked=blocked[-6:])
    if vm_status:
        report.update(vm_status=vm_status[-12:])
    if commits:
        report["commit_events"] = commits[-16:]
    if notices:
        report.update(notices=notices[-12:])
    if display_events:
        report.update(display_events=display_events[-12:])
    if dialogs:
        report.update(dialogs=dialogs[-6:])
    if sparse:
        report.update(sparse_events=sparse[-12:])
    if device_loss:
        report.update(first_device_loss=device_loss, device_loss_reports=loss_reports)
    if faults:
        report.update(page_failures=faults[-8:])
    if terminating:
        report.update(terminating=terminating[-4:])
    if first_failure is not None:
        report.update(post_failure_frames=post_frames, post_failure_s=round(post_ns / NS, 3))
    if descriptors:
        report.update(descriptor_reports=len(descriptors), descriptors=descriptors[-4:])
    if windows:
        report.update(window_reports=len(windows), window_success=sum(w["stage"] == "success" for w in windows),
                      windows=windows[-6:])
        if any("groups" in w for w in windows):
            report.update(window_sampled_groups=sum(w.get("groups", 0) for w in windows),
                          window_sampled_mapped=sum(w.get("mapped", 0) for w in windows),
                          window_sampled_held=sum(w.get("held", 0) for w in windows))
        if any("page_level" in w for w in windows):
            report.update(window_native_success=sum(w["stage"] == "success" and w.get("page_level") == 1
                                                    for w in windows),
                          window_skipped_queries=sum(w.get("skipped", 0) for w in windows))
    if probes:
        report.update(probe_reports=len(probes), max_query_us=max(p["query_us"] for p in probes),
                      max_probe_us=max(p["total_us"] for p in probes), probes=probes[-4:])
    if skips:
        report.update(skip_counts=skip_counts, skip_events=skips[-8:])
    if recovery:
        report.update(recovery_count=len(recovery), recovery=recovery[-4:],
                      max_recovery_us=max(r["us"] for r in recovery))
        joined = [r for r in recovery if r.get("joined_us", 0) > 0]
        if joined:
            report.update(max_joined_us=max(r["joined_us"] for r in joined),
                          admitted_after_join=sum(r["retry"] == 1 for r in joined))
        # Capture per-attempt observations before truncating the displayed
        # history. Counters are in pages and may describe the same offset.
        # Never count a CPU offset as additional free driver memory.
        fields = ("paired", "singles", "missed", "guard", "retained", "contended")
        complete = [r for r in recovery if all(k in r for k in fields)]
        if complete:
            report["recovery_sharing"] = dict(samples=len(complete),
                                              **{k: sum(r[k] for r in complete) for k in fields})
    if retries:
        report.update(retries=len(retries), retry_success=sum(r["result"] == 0 for r in retries),
                      retry_results=retries[-4:])
    if tails:
        report.update(page_tail_count=len(tails), page_tails=tails[-4:],
                      skipped_queries=sum(t["skipped"] for t in tails))
    if refused:
        report.update(split_refusals=len(refused), refused=refused[-4:])
    display_means(display)
    report.update(display)
    if mode and "lsfg" in display:
        report["last_lsfg_resolve"] = mode
    if elapsed:
        report.update(hud=samples, missing_hud=hud_gaps, presented=frames, elapsed_s=round(elapsed / NS, 6),
                      fps=round(frames * NS / elapsed, 3), zero_reports=zero,
                      longest_zero_s=round(longest / NS, 3), trailing_zero_s=round(streak / NS, 3))
        if frames:
            report["frame_ms"] = round(elapsed / frames / 1e6, 3)
        if gpu_ns:
            report["gpu_percent"] = round(gpu / gpu_ns, 2)
        if cpu_ns:
            report["hud_cpu_percent"] = round(cpu / cpu_ns, 2)
    report_flips(report, pacing, records, new[-1], until)
    # Both size rows partition one VkDeviceMemory sample. A duplicate
    # mapping, an imported pointer or a different timestamp is not additive.
    live = last.get("vk_live", {})
    sizes = [last.get("vk_sizes_" + str(i), {}) for i in range(2)]
    if (live.get("balanced") == 1 and live.get("ns", 0) > 0 and
            all(row.get("ns") == live["ns"] for row in sizes)):
        amounts = [sum(row[k] for k in GAUGES["vk_sizes"][2:]) for row in sizes]
        if min(amounts) >= 0 and sum(amounts) == live.get("bytes"):
            report["vk_backing"] = dict(ns=live["ns"], ordinary=amounts[0], sparse_capable=amounts[1])
    if vm_burst:
        report["largest_dmem_rise"] = vm_burst
    report["last"] = last
    report["deltas"] = {k: delta(k, v) for k, v in counters.items() if len(v) >= 2}
    state = {k: v[-1] for k, v in counters.items() if v}
    state.update(lsfg_mode=mode, debug_stamp=debug_stamp, vm_pending=vm_pending, vm_previous=vm_previous,
                 last_tick=last_tick, last_hud=last_hud, first_failure=first_failure,
                 pending_hw=pending_hw, pacing=pacing, streak=streak, park=park, objects=objects,
                 device_loss=device_loss)
    return report, state


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=ipaddress.IPv4Address, default="10.0.1.93")
    parser.add_argument("--port", type=int, default=2121)
    parser.add_argument("--local", type=Path)
    parser.add_argument("--archive", help="Имя ZIP-отчёта PC5 в logs на консоли или в каталоге --local")
    parser.add_argument("--samples", type=int, default=1)
    parser.add_argument("--vm-layout", action="store_true",
                        help="Снять распределение размеров отображений PC5 через ps5debug-NG. Только один текущий снимок")
    parser.add_argument("--klog", action="store_true",
                        help="Дополнительно читать 5 секунд журнала ps5debug-NG. Только сводные счётчики")
    parser.add_argument("--archive-klog", action="store_true",
                        help="С --archive считать маркеры во всех частях системного журнала ZIP без опроса потока")
    parser.add_argument("--interval", type=float, default=5.0)
    parser.add_argument("--since-t", type=float, help="Начало по времени t, с. Включать только полные интервалы HUD")
    parser.add_argument("--until-t", type=float, help="Конец по времени t, с")
    args = parser.parse_args(argv)
    if args.vm_layout and (args.local or args.archive or args.samples != 1 or args.since_t is not None or args.until_t is not None):
        parser.error("--vm-layout требует один текущий снимок PC5")
    if args.klog and (args.archive or args.local):
        parser.error("--klog читает текущий поток на консоли. Для архива укажите --archive-klog")
    if args.archive_klog and not args.archive:
        parser.error("Для --archive-klog требуется --archive")
    if args.archive and (not ARCHIVE.fullmatch(args.archive) or args.samples != 1
                         or (args.local and not args.local.is_dir())):
        parser.error("Для архива укажите одно имя отчёта PC5 и один снимок")
    if any(v is not None and not (0 <= v < 1e12) for v in (args.since_t, args.until_t)):
        parser.error("Недопустимая граница времени")
    since = None if args.since_t is None else round(args.since_t * NS)
    until = None if args.until_t is None else round(args.until_t * NS)
    if since is not None and until is not None and since >= until:
        parser.error("Начало интервала должно предшествовать концу")
    if not 0 < args.port < 65536 or not 1 <= args.samples <= 3600 or not math.isfinite(args.interval) or not 0 <= args.interval <= 3600:
        parser.error("Некорректные параметры опроса")
    generation, after, baseline = None, 0, {}
    for i in range(args.samples):
        if i:
            time.sleep(args.interval)
        kernel_archive = {} if args.archive_klog else None
        slot, identity, records = snapshot(args, kernel_archive)
        changed = (slot, identity) != generation
        if changed:
            generation, after, baseline = (slot, identity), 0, {}
        if records and max(records) < after:
            raise ValueError("Уменьшение seq внутри одного поколения")
        summary, baseline = summarize(slot, identity, records, after, baseline, since, until)
        summary["scope"] = "session" if changed else "new"
        if args.vm_layout:
            summary["vm_layout"] = read_pc5_layout(args.host, summary["pid"])
        if args.klog:
            summary["kernel"] = read_kernel_sample(args.host, summary["pid"])
        if kernel_archive is not None:
            summary["kernel_archive"] = kernel_archive
        print(json.dumps(summary, ensure_ascii=False, sort_keys=True), flush=True)
        after = max(records, default=after)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.TimeoutExpired) as exc:
        sys.exit(str(exc) if isinstance(exc, ValueError) else "Сбой чтения или тайм-аут")
