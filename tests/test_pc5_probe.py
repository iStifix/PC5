#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check PC5 session selection, incremental samples and raw-free output."""
import argparse
import json
from pathlib import Path
import runpy
import struct
import subprocess
import time
import sys
import tempfile
import unittest
import zipfile
from unittest.mock import patch

TOOL = Path(__file__).resolve().parents[1] / "tools" / "pc5-probe.py"
PROBE = runpy.run_path(str(TOOL))
ID = b"PW_REPORT/1 build=abc profile=PrivateMarker cycle=1 pid=8 time=100\n"
HUD = "WINESERVER pw_pc5_hud: second hud={} presented={} elapsed_ns={} flip_count={} flip_lost={}"
FLIP = "WINESERVER pw_pc5_hud: flips hud=1 first=0 us=10000,20000,40000"
QUEUE = "radv/ps5: hwq ns={} submitted={} completed={} busy_ticks={} gap_ticks={} stamps={} bad=0 gap1=2 gap5=1"
CPU = "radv/ps5: hwcpu ns={} jobs={} words={} parts={} ready_ns={} lock_ns=0 build_ns=100 agc_ns=100"


def rec(n, text):
    return f"REC seq={n} t={n}.125 {text}\n".encode()


def summarize(*messages):
    ident, records = PROBE["merge"]([ID + b"".join(rec(i, m) for i, m in enumerate(messages, 1))])
    return PROBE["summarize"](6, ident, records)[0]


class Probe(unittest.TestCase):
    def test_vm_status_and_restore_pump(self):
        sample = "wine-ps5: vm_status op={} status=0x{} bytes={} enomem={}"
        r = summarize(sample.format("dispatch", "c0000017", 0, 0),
                      sample.format("allocate", "c000012d", 16777216, 0),
                      sample.format("protect", "c0000022", 16384, 1),
                      sample.format("inpage", "c0000017", 0, 0),
                      sample.format("protect", "c0000022", 8192, 0),
                      sample.format("allocate", "c0000022", 8192, 1),
                      sample.format("dispatch", "c0000017", 4096, 0),
                      "wine-ps5: deferred_write pages=100 fault_posts=4 fault_polls=9")
        self.assertEqual([item["op"] for item in r["vm_status"]], ["dispatch", "allocate", "protect", "inpage"])
        self.assertEqual(r["vm_status"][2]["status"], 0xc0000022)
        self.assertEqual(r["last"]["deferred_write"]["fault_posts"], 4)
        self.assertEqual(r["last"]["deferred_write"]["fault_polls"], 9)

    def test_live_title_layout(self):
        class Stream:
            def __init__(self, reply):
                self.data = reply
                self.sent = []

            def sendall(self, command):
                magic, cmd, size, pid = struct.unpack("<IIII", command)
                self.assertion = (magic, size, pid)
                self.sent.append(cmd)

            def settimeout(self, seconds):
                assert 0 < seconds <= 5

            def recv(self, size):
                n = min(71, size)
                block, self.data = self.data[:n], self.data[n:]
                return block
        ok = struct.pack("<I", 0x80000000)

        def info(pid=8, title=b"PPSA11018"):
            return ok + struct.pack("<I104x16s64x", pid, title)

        def vm(start, size, prot):
            return struct.pack("<32sQQQH", b"PrivateMarker", start, start + size, 12, prot)

        def profile(data):
            source = Stream(data)
            result = PROBE["process_layout"](source, 8, time.monotonic() + 6)
            self.assertEqual(source.assertion, (0xFFAABBCC, 4, 8))
            self.assertNotIn("PrivateMarker", json.dumps(result))
            return result, source.sent

        header = info() + ok + struct.pack("<I", 4)
        rows = vm(1024, 16384, 3) + vm(2048, 65536, 3) + vm(70000, 16384, 0) + vm(90000, 2 << 20, 5)
        result, commands = profile(header + rows + info())
        self.assertEqual(commands, [0xBDAA000A, 0xBDAA0004, 0xBDAA000A])
        self.assertEqual(result["rw_le64_kib"], 2)
        self.assertEqual(result["unordered_or_overlap"], 1)
        self.assertEqual(sum(result["sizes_kib"].values()), result["entries"])
        self.assertEqual(profile(info(9))[1], [0xBDAA000A])
        self.assertEqual(profile(info(8, b"Other"))[1], [0xBDAA000A])
        self.assertEqual(profile(header + rows + info(9))[0], {"status": "changed"})
        self.assertEqual(profile(info() + ok + struct.pack("<I", 1048577))[0], {"status": "invalid"})
        with self.assertRaises(EOFError):
            profile(header + rows[:-1])
        with self.assertRaises(TimeoutError):
            PROBE["process_layout"](Stream(info()), 8, time.monotonic() - 1)

    def test_spans_and_dialog_labels(self):
        r = summarize("WINE wine-ps5: notice phase=attach bits=64",
                      "WINE wine-ps5: notice phase=static kind=memory",
                      "WINE wine-ps5: notice phase=static kind=memory PrivateMarker",
                      "WINE wine-ps5: notice phase=attach bits=77",
                      "wine-ps5: swap_io spans=2 span_pages=6 span_declined=1",
                      "wine-ps5: swap_io spans=7 span_pages=43 span_declined=8",
                      "radv/ps5: heap_relief peer=2 early=1",
                      "wine-ps5: pressure_burst cpu_pages=2 extra_kib=512",
                      "PC5 api_failure method=dxgi_vk_swap_chain_ResizeBuffers stage=resize hr=0x8007000e")
        self.assertEqual(r["notices"], [dict(seq=1, t=1.125, phase="attach", bits=64),
                                        dict(seq=2, t=2.125, phase="static", kind="memory")])
        self.assertNotIn("PrivateMarker", json.dumps(r))
        self.assertEqual(r["last"]["heap_relief"]["early"], 1)
        self.assertEqual(r["last"]["pressure_burst"]["extra_kib"], 512)
        self.assertEqual(r["deltas"]["spill_spans"]["span_pages"], 37)
        self.assertEqual(r["memory_events"][-1]["method"], "dxgi_vk_swap_chain_ResizeBuffers")

    def test_private_notice_and_display(self):
        r = summarize("WINESERVER wine-ps5: notice phase=open kind=memory buttons=0",
                      "wine-ps5: notice phase=return button=11",
                      "wine-ps5: notice phase=open kind=PrivateMarker buttons=0",
                      "wine-ps5: notice phase=open kind=device buttons=1 PrivateMarker",
                      "PW_WINE64 vulkan frames show failed=-2",
                      "PW_WINE64 gdi pending seq=42 status=-2 attempts=4 delay_ms=256",
                      "wsi/videoout: desktop stage=allocate bytes=20971520 rc=0x8002000c",
                      "wsi/videoout: desktop stage=register set=1 buffers=2 rc=0xffffffff",
                      "wsi/videoout: desktop stage=registered set=1 buffers=2 bytes=20971520",
                      "PW_WINE64 gdi retry seq=42 status=0 attempts=5")
        self.assertEqual(r["notices"], [dict(seq=1, t=1.125, phase="open", kind="memory", buttons=0),
                                         dict(seq=2, t=2.125, phase="return", button=11)])
        self.assertNotIn("PrivateMarker", json.dumps(r))
        e = r["display_events"]
        self.assertEqual([x["stage"] for x in e], ["show", "pending", "allocate", "register", "registered", "retry"])
        self.assertEqual((e[1]["frame_seq"], e[1]["seq"], e[2]["rc"]), (42, 6, 0x8002000c))
        self.assertEqual(len(summarize(*["PW_WINE64 vulkan frames show failed=-2"] * 30)["display_events"]), 12)

    def test_dmem_burst_across_reads(self):
        def sample(n, t, what):
            return f"REC seq={n} t={t} WINESERVER wine-ps5: {what}".encode()
        a = {1: sample(1, "10.001", "residency direct_kib=4244576"),
             2: sample(2, "10.002", "first_touch filled_kib=5004592"),
             3: sample(3, "15.165", "residency direct_kib=6229808")}
        b = {4: sample(4, "15.166", "first_touch filled_kib=5185808")}
        run = PROBE["summarize"]
        _, base = run(6, ID.strip(), a)
        r, _ = run(6, ID.strip(), b, 3, base)
        self.assertEqual(r["largest_dmem_rise"],
                         dict(first_seq=1, last_seq=3, elapsed_ms=5164.0, growth_kib=1985232,
                              first_touch_kib=181216, excess_kib=1804016))
        for c in ({5: sample(5, "15.166", "first_touch filled_kib=5185808")},
                  {4: sample(4, "15.466", "first_touch filled_kib=5185808")},
                  {4: sample(4, "15.166", "first_touch filled_kib=512")}):
            self.assertNotIn("largest_dmem_rise", run(6, ID.strip(), c, 3, base)[0])

    def test_api_origin_and_recording_heap(self):
        r = summarize("wine-ps5: pthread attempts=80 active=7 attr_bad=0 create_bad=0 joins=73 "
                      "join_bad=1 join_rc=16 aborts=1 abort_status=0xc0000001",
                      "radv/ps5: host_heap mapped_kib=2304 peak_kib=3500 segments=32 fallbacks=2 "
                      "extent=32768 pressure=1 trims=4 retries=8",
                      "radv/ps5: cs_failure words=65536 required=65536",
                      "PC5 vk_failure vr=-1",
                      "PC5 api_failure method=d3d12_device_CreateHeap1 stage=create hr=0x8007000e size=32768 type=1")
        self.assertEqual(r["last"]["pthread"]["abort_status"], 0xc0000001)
        self.assertEqual(r["last"]["host_heap"]["trims"], 4)
        a, b, c = r["memory_events"]
        self.assertEqual((a["required"], b["vr"], c["hr"]), (65536, -1, 0x8007000e))
        self.assertEqual((c["method"], c["stage"]), ("d3d12_device_CreateHeap1", "create"))

    def test_driver_growth_and_heap_failures(self):
        r = summarize("radv/ps5: bo_failure stage=window bytes=131072 flags=0x143 priority=30 result=-2",
                      "radv/ps5: upload growth=131072 requested=16388 retry=32768 result=0",
                      "radv/ps5: budget extent=65536 measured=1048576 calls=19 us=27",
                      "wine-ps5: UMA demand small_kib=40123 burst_kib=12345 clean_kib=256 checks=4",
                      "wine-ps5: vk_memory_failure bytes=16 result=-2 imported=0",
                      "WINE: PC5 memory_failure bytes=64 align=32 mask=0x252 pooled=1 status=0x8007000e")
        a, b, c, d = r["memory_events"]
        self.assertEqual((a["flags"], a["stage"], a["priority"]), (0x143, "window", 30))
        self.assertEqual((b["growth"], b["retry"], b["result"]), (131072, 32768, 0))
        self.assertEqual((c["kind"], d["status"]), ("vk_memory_failure", 0x8007000e))
        self.assertEqual(r["last"]["budget"]["measured"], 1048576)
        self.assertEqual(r["last"]["UMA demand"]["checks"], 4)
        self.assertNotIn("device_loss_reports", r)

    def test_fault_replacement(self):
        result = summarize("wine-ps5: fault_bank reserve_kib=1024 drawn_zero=0 drawn_load=0 empty=0 flex_zero=0",
                           "wine-ps5: fault_bank reserve_kib=48 drawn_zero=65 drawn_load=1 empty=2 flex_zero=7",
                           "wine-ps5: exchange zero=1 restore=1 failed=0 saved=5")
        self.assertEqual(result["last"]["fault_bank"]["reserve_kib"], 48)
        self.assertEqual(result["last"]["fault_bank"]["empty"], 2)
        self.assertEqual(result["last"]["exchange"], dict(zero=1, restore=1, failed=0, saved=5))

    def test_submit_samples(self):
        agc = ("radv/ps5: agc_sample batches={} parts={} words=500 flush_ns={} "
               "submit_ns=301000 suspend_ns=201000 invalid={}")
        a = agc.format(1, 3, 100, 1)
        b = agc.format(3, 6, 8100, 2)
        s = summarize(a, "radv/ps5: agc_sample batches=90", b)["deltas"]["agc_sample"]
        self.assertEqual((s["batches"], s["parts"], s["invalid"]), (2, 3, 1))
        self.assertEqual((s["flush_us_per_batch"], s["suspend_us_per_batch"]), (4, 0))
        self.assertNotIn("submit_us_per_batch", summarize(a, a)["deltas"]["agc_sample"])
        self.assertTrue(summarize(b, a)["deltas"]["agc_sample"]["reset"])

    def test_device_loss_and_fragmented_binds(self):
        bind = "radv/ps5: sparse bind of 65536 bytes at 41b8c00000 failed"
        lost = "WINE 0020:0094:err:vkd3d-proton:queue: Failed to perform sparse binding, vr -4."
        result = summarize("radv/ps5: sparse split mapped bytes=65536 offset=65536 blocks=12 pieces=4",
                           "radv/ps5: sparse source block=2 flexible=1 offset=65536 bytes=65536",
                           "radv/ps5: map fixed at=0x41b8c00000 bytes=40960 rc=0x8002000c misplaced=0 cleanup=0",
                           "radv/ps5: sparse partial mapped=16384 block=2 cleanup=0",
                           bind + " dst=6 src=25 offset=4096 source_bytes=655360 blocks=3 direct=0",
                           lost, "WINE err:vkd3d-proton:queue: Failed to submit semaphore waits, vr -4.")
        self.assertEqual(result["first_device_loss"], {"seq": 6, "t": 6.125, "sparse": True})
        self.assertEqual(result["device_loss_reports"], 2)
        self.assertEqual(result["failed_reports"], 0)
        self.assertEqual(result["oom_text"], 0)
        mapped, source, failed, partial, refused = result["sparse_events"]
        self.assertEqual([mapped["pieces"], source["flexible"], failed["rc"], partial["mapped"]],
                         [4, 1, 0x8002000c, 16384])
        self.assertEqual([refused[k] for k in ("op", "bytes", "src", "blocks")], ["bind", 65536, 25, 3])
        self.assertNotIn("41b8c00000", json.dumps(result))
        self.assertNotIn("first_device_loss", summarize(bind, lost.replace("-4.", "-40.")))
        _, state = PROBE["summarize"](3, ID.strip(), {1: rec(1, lost).strip()})
        later, _ = PROBE["summarize"](3, ID.strip(), {2: rec(2, "tick").strip()}, 1, state)
        self.assertEqual(later["first_device_loss"]["seq"], 1)
        self.assertEqual(later["device_loss_reports"], 0)

    def test_archive_with_system_messages(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            stem = "issue-2026-12-20_21-08_sample-kernel"
            args = argparse.Namespace(local=folder, archive=stem + ".zip")
            with zipfile.ZipFile(folder / args.archive, "w") as archive:
                for i, suffix in enumerate(("-start", "-crash", "-earlier", ""), 1):
                    archive.writestr(stem + suffix + ".log", ID + rec(i, "tick"))
                archive.writestr(stem + "-kernel.log", "unrelated system data\n")
                archive.writestr(stem + "-kernel-earlier.log", "other messages\n")
            slot, identity, records = PROBE["snapshot"](args)
            self.assertIsNone(slot)
            self.assertEqual(identity, ID.strip())
            self.assertEqual(sorted(records), [1, 2, 3, 4])

    def test_server_objects_and_klog(self):
        lock = "wait timed out in thread 00c0, blocked by 00d4, retrying"
        sample = "wine-ps5: objects tid4=" + "." * 52
        report = summarize("wine-ps5: flexible_gap mapped=2 total_kib=4096 failed=1",
                           "wine-ps5: dialog tid=00d4 width=308 height=191 desktop=2560x1440",
                           sample + "Q", lock, sample + "i", lock, sample + "?", lock)
        self.assertEqual(report["dialogs"][0]["tid"], "00d4")
        self.assertEqual(report["last"]["flexible_gap"]["failed"], 1)
        q, io, unknown = report["blocked"]
        self.assertEqual((q["owner_object"], q["timed"]), ("message", False))
        self.assertEqual((io["owner_object"], io["timed"]), ("completion", True))
        self.assertNotIn("owner_object", unknown)
        raw = (b"pid=4610 other fault\nPPSA11018\npid=461 allocation failed PrivateMarker\n"
               b"terminating pid=461\npid=461 GPU fault\npid=461 exception")
        with patch("subprocess.run", return_value=subprocess.CompletedProcess([], 28, stdout=raw)) as run:
            k = PROBE["read_kernel_sample"]("127.0.0.1", 461)
            self.assertEqual(run.call_args.kwargs["timeout"], 6)
            self.assertEqual(run.call_args.args[0][-1], "telnet://127.0.0.1:3232")
        self.assertEqual([k[key] for key in ("pid_lines", "pid_exit", "pid_gpu", "pid_memory", "pid_fault")],
                         [3, 1, 1, 1, 1])
        self.assertEqual(k["status"], "sample")
        self.assertNotIn("PrivateMarker", json.dumps(k))
        with patch("subprocess.run", side_effect=subprocess.TimeoutExpired("curl", 6)):
            self.assertEqual(PROBE["read_kernel_sample"]("127.0.0.1", 461)["status"], "unavailable")

    def test_klog_appswap_pid(self):
        raw = (b"AppSwap AppSwap [PID: 461] PrivateMarker\r\n"
               b"(pid 461) SceAppSwap failed\npid=461 appswap\n"
               b"pid=4610 AppSwap\npid=72 AppSwap pid=461\nPPSA11018 AppSwap\n"
               b"ppid=461 AppSwap\nAppSwap pid=461.5\nAppSwap pid=461child\n"
               b"pid=461 pwrite swap_aio PC5 private disk_out=12\n"
               b"pid=461 fakeAppSwap AppSwapper my_appswap AppSwap2\n"
               b"pid=461\rpid=72 AppSwap\npid=461\0AppSwap\npid=461 AppSwap")
        with patch("subprocess.run", return_value=subprocess.CompletedProcess([], 28, stdout=raw)):
            result = PROBE["read_kernel_sample"]("127.0.0.1", 461)
        self.assertEqual((result["appswap_lines"], result["pid_appswap"], result["pid_lines"]), (9, 3, 5))
        self.assertNotIn("PrivateMarker", json.dumps(result))
        self.assertEqual(PROBE["kernel_summary"](b"pid=0 AppSwap\n", 0)["pid_appswap"], 0)
        oversized = b"pid=461 AppSwap " + b"x" * 65536 + b"\n"
        self.assertEqual(PROBE["kernel_summary"](oversized, 461)["appswap_lines"], 0)
        workers = (b"SceAppswapIo pid=461\nSceAppswapComp7 pid=15\nappswap_swap pid=461\n"
                   b"swap_aio pid=461\nswap_ssd_write pid=461\nSceAppswapCompany pid=461\n")
        totals = PROBE["kernel_summary"](workers, 461)
        self.assertEqual((totals["appswap_lines"], totals["pid_appswap"]), (3, 2))

    def test_archive_klog_opt_in(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            stem = "issue-2026-12-20_21-08_sample-kernel"
            name = stem + ".zip"
            earlier = b"PrivateMarker AppSwap pid=8\nAppSwap pid=80\npid=8 "
            current = b"AppSwap\npid=8 swap_aio pwrite\nAppSwap pid=8 pid=80\n"
            with zipfile.ZipFile(folder / name, "w", zipfile.ZIP_DEFLATED) as archive:
                archive.writestr(stem + ".log", ID + rec(1, "AppSwap pid=8"))
                archive.writestr(stem + "-kernel-earlier.log", earlier)
                archive.writestr(stem + "-kernel.log", current)
                archive.writestr("attachments/" + stem + "-kernel.log", "AppSwap pid=8\n")
                archive.writestr("about.txt", "AppSwap pid=8\n")
            cmd = [sys.executable, "-B", TOOL, "--local", folder, "--archive", name]
            default = json.loads(subprocess.check_output(cmd, timeout=10))
            self.assertNotIn("kernel_archive", default)
            out = subprocess.check_output(cmd + ["--archive-klog"], timeout=10)
            self.assertNotIn(b"PrivateMarker", out)
            report = json.loads(out)
            kernel = report.pop("kernel_archive")
            self.assertEqual(report, default)
            self.assertTrue(all(type(v) is int for v in kernel.values()))
            self.assertEqual((kernel["parts"], kernel["bytes"]), (2, len(earlier) + len(current)))
            self.assertEqual((kernel["appswap_lines"], kernel["pid_appswap"], kernel["pid_lines"]), (4, 1, 2))
            self.assertEqual(list(folder.iterdir()), [folder / name])
            response = subprocess.CompletedProcess([], 0, stdout=(folder / name).read_bytes())
            with patch("subprocess.run", return_value=response) as run, patch("builtins.print") as output:
                PROBE["main"](["--archive", name, "--archive-klog"])
            self.assertEqual(run.call_count, 1)
            self.assertTrue(run.call_args.args[0][-1].endswith("/logs/" + name))
            self.assertEqual(json.loads(output.call_args.args[0])["kernel_archive"], kernel)

    def test_archive_klog_bounds(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            stem = "log-2026-12-20_03-20_sample"
            args = argparse.Namespace(local=folder, archive=stem + ".zip")
            with zipfile.ZipFile(folder / args.archive, "w") as archive:
                archive.writestr(stem + ".log", ID + rec(1, "tick"))
            kernel = {}
            PROBE["snapshot"](args, kernel)
            self.assertEqual((kernel["parts"], kernel["appswap_lines"]), (0, 0))
            with zipfile.ZipFile(folder / args.archive, "w", zipfile.ZIP_DEFLATED) as archive:
                archive.writestr(stem + ".log", ID + rec(1, "tick"))
                archive.writestr(stem + "-kernel.log", b"x" * (PROBE["KERNEL_MAX"] + 1))
            self.assertEqual(PROBE["snapshot"](args)[1], ID.strip())
            with self.assertRaisesRegex(ValueError, "системных журналов"):
                PROBE["snapshot"](args, {})
            with zipfile.ZipFile(folder / args.archive, "w") as archive:
                archive.writestr(stem + ".log", ID + rec(1, "tick"))
                archive.writestr(stem + "-kernel.log", "AppSwap pid=8\n")
                with self.assertWarns(UserWarning):
                    archive.writestr(stem + "-kernel.log", "AppSwap pid=8\n")
            with self.assertRaisesRegex(ValueError, "системных журналов"):
                PROBE["snapshot"](args, {})

    def test_native_faults_and_owner_samples(self):
        lock = "WINE 0134:err:sync: wait timed out in thread 0134, blocked by 0028, retrying"
        parked = "wine-ps5: parked tid4=.........R"
        result = summarize("wine-ps5: pool reserve_kib=1008 drawn_zero=0 drawn_load=1 empty=0 flex_zero=67",
                           "wine-ps5: page_failure tid=00af page=0x123456 pc=0xabcdef restore=1",
                           "wine-ps5: terminate tid=0028 code=0xc0000006 final=0", parked, lock)
        self.assertEqual(result["last"]["pool"]["drawn_load"], 1)
        self.assertEqual(result["last"]["pool"]["flex_zero"], 67)
        self.assertEqual(result["page_failures"][0]["tid"], "00af")
        self.assertEqual(result["terminating"][0]["code"], 0xc0000006)
        self.assertNotIn("page", result["page_failures"][0])
        self.assertNotIn("pc", result["page_failures"][0])
        self.assertTrue(result["blocked"][0]["same_generation"])
        self.assertEqual(result["blocked"][0]["owner_park"], "server")
        self.assertNotIn("owner_park", summarize(parked, *(["tick"] * 6), lock)["blocked"][0])
        self.assertNotIn("owner_park", summarize(parked, parked + "?", lock)["blocked"][0])
        _, state = PROBE["summarize"](6, ID.strip(), {1: rec(1, parked[:-1] + "a")})
        result, _ = PROBE["summarize"](6, ID.strip(), {2: rec(2, lock)}, 1, state)
        self.assertEqual(result["blocked"][0]["owner_park"], "alert")
        self.assertFalse(result["blocked"][0]["same_generation"])
        result, _ = PROBE["summarize"](6, ID.strip(), {3: rec(3, lock)}, 1, state)
        self.assertNotIn("owner_park", result["blocked"][0])

    def test_rotated_report(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            name = "log-2026-12-20_03-20_sample.zip"
            args = argparse.Namespace(local=folder, archive=name)
            with zipfile.ZipFile(folder / name, "w") as archive:
                archive.writestr("sample.log", ID + rec(2, "last"))
                archive.writestr("sample.start.log", ID + rec(1, "first") + rec(2, "last"))
                archive.writestr("about.txt", "private")
                archive.writestr("attachments/other.log", "unrelated")
            slot, identity, records = PROBE["snapshot"](args)
            self.assertIsNone(slot)
            self.assertEqual(identity, ID.strip())
            self.assertEqual(sorted(records), [1, 2])
            args.archive = "../" + name
            with self.assertRaises(ValueError):
                PROBE["snapshot"](args)

    def test_order_and_generation(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            (folder / "next.txt").write_bytes(b"0\n")
            (folder / "session-7.start.log").write_bytes(ID + rec(1, "PrivateMarker"))
            (folder / "session-7.previous.log").write_bytes(ID + rec(1, "PrivateMarker") + rec(3, "gap"))
            (folder / "session-7.log").write_bytes(ID + rec(4, HUD.format(1, 0, 1000000000, 0, 0)) +
                                                   rec(5, "unfinished")[:-1])
            output = subprocess.check_output([sys.executable, "-B", TOOL, "--local", folder,
                                              "--samples", "2", "--interval", "0"], timeout=10)
            self.assertNotIn(b"PrivateMarker", output)
            first, second = map(json.loads, output.splitlines())
            self.assertEqual((first["slot"], first["records"], first["missing"]), (7, 3, 1))
            self.assertEqual(second["records"], 0)
            for field in (b"pid=8", b"cycle=1", b"time=100", b"profile=PrivateMarker", b"build=abc"):
                with self.assertRaises(ValueError):
                    PROBE["merge"]([ID, ID.replace(field, field + b"9")])
            with self.assertRaises(ValueError):
                PROBE["merge"]([ID + rec(1, "one"), ID + rec(1, "different")])

    def test_pacing_and_errors(self):
        hud = HUD.format(1, 3, 1000000000, 3, 0)
        error = "radv/ps5: allocation bytes=16777344 type=6 flags=0x342 result=-2"
        desc = "PC5 descriptor class=0 flags=0x1 count=262144 padded=262145 sets=2 stride=64 " \
               "offset=64 bytes=16777344 stage=allocate status=0x8007000e init_us=0 live_bytes=134217728"
        result = summarize(hud, FLIP, error, desc, HUD.format(2, 0, 2000000000, 0, 0),
                           HUD.format(3, 0, 1000000000, 0, 0))
        self.assertEqual((result["fps"], result["presented"], result["trailing_zero_s"]), (.75, 3, 3))
        self.assertEqual((result["flip_samples"], result["flip_p50_us"], result["flip_low1_fps"]), (3, 20000, 25))
        self.assertEqual((result["failed_reports"], result["post_failure_frames"]), (2, 0))
        self.assertEqual(result["descriptors"][0]["stage"], "allocate")
        self.assertEqual(result["descriptors"][0]["live_bytes"], 134217728)
        for bad in ([hud], [hud, FLIP, FLIP], [hud, FLIP.replace("first=0", "first=2")],
                    [hud.replace("flip_lost=0", "flip_lost=1"), FLIP], [hud.replace("presented=3", "presented=4"), FLIP]):
            self.assertNotIn("flip_samples", summarize(*bad))
        prior, state = PROBE["summarize"](6, ID.strip(), {1: rec(1, hud)})
        self.assertNotIn("flip_samples", prior)
        current, _ = PROBE["summarize"](6, ID.strip(), {2: rec(2, FLIP)}, 1, state)
        self.assertEqual(current["flip_samples"], 3)

    def test_debug_intervals_and_generated_frames(self):
        debug = "WINESERVER pw_pc5_hud: second fps=3 frame_us=333333 hud=1 flip_count=3 flip_lost=0"
        mode = "WINESERVER pc5_lsfg: resolve transfer=PQ10 format=64 in_place=1"
        first = "WINESERVER pc5_lsfg: real=30 generated=29 shown=59 elapsed_us=1000000 factor=2"
        second = "WINESERVER pc5_lsfg: real=20 generated=20 shown=40 elapsed_us=1500000 factor=2"
        r = summarize(debug, FLIP, mode, first, second)
        self.assertNotIn("fps", r)
        self.assertEqual(r["flip_samples"], 3)
        self.assertEqual(r["last_lsfg_resolve"]["transfer"], "PQ10")
        self.assertEqual(r["lsfg"]["real_fps"], 20)
        self.assertEqual(r["lsfg"]["shown_fps"], 39.6)
        self.assertEqual(r["lsfg"]["generated_fps"], 19.6)
        self.assertNotIn("lsfg", summarize(first.replace("shown=59", "shown=58")))
        self.assertNotIn("lsfg", summarize(first.replace("1000000", "0")))
        seen, state = PROBE["summarize"](6, ID.strip(), {1: rec(1, mode), 2: rec(2, first)})
        self.assertIn("last_lsfg_resolve", seen)
        seen, _ = PROBE["summarize"](6, ID.strip(), {5: rec(5, second)}, 2, state)
        self.assertNotIn("last_lsfg_resolve", seen)
        self.assertEqual(seen["lsfg"]["real"], 20)
        limited, _ = PROBE["summarize"](6, ID.strip(), {2: rec(2, first), 3: rec(3, second)},
                                         since=1500000000)
        self.assertEqual(limited["lsfg"]["shown"], 40)

    def test_scanout_and_cpu_totals(self):
        scan = ("WINESERVER PC5 scanout submitted=128 confirmed=127 delayed=121 stale=0 errors=0 "
                "software_peak=2 native_peak=1 declined=3 queue_us=2560 max_queue_us=45 "
                "observed_us=12700 max_observed_us=120 wait_us=128 max_wait_us=24")
        cpu = ("WINESERVER pc5_lsfg: cpu samples=30 misses=2 reuse_us=180 submit_us=360 "
               "extra_us=900 real_us=60 max_reuse_us=12 max_submit_us=50")
        result = summarize(scan, cpu, scan, cpu, cpu[:-4])
        self.assertEqual(result["scanout"]["submitted"], 256)
        self.assertEqual(result["scanout"]["mean_observed_us"], 100)
        self.assertEqual(result["scanout"]["native_peak"], 1)
        self.assertEqual(result["lsfg_host"]["samples"], 60)
        self.assertEqual(result["lsfg_host"]["max_reuse_us"], 12)
        self.assertEqual(result["lsfg_host"]["mean_extra_us"], 30)
        self.assertNotIn("lsfg_host", summarize(cpu.replace("misses=2", "misses=35")))
        self.assertNotIn("scanout", summarize(scan.replace("errors=0", "errors=-1")))

    def test_gap_after_complete_flips(self):
        logs = {1: rec(1, HUD.format(1, 3, 1000000000, 3, 0)), 2: rec(2, FLIP),
                4: rec(4, HUD.format(2, 1, 1000000000, 1, 0)),
                5: rec(5, "WINESERVER pw_pc5_hud: flips hud=2 first=0 us=15000")}
        report, _ = PROBE["summarize"](6, ID.strip(), logs)
        self.assertEqual((report["missing"], report["missing_hud"]), (1, 0))
        self.assertEqual((report["presented"], report["flip_samples"], report["flip_p99_us"]), (4, 4, 40000))

    def test_gap_inside_flips(self):
        logs = {1: rec(1, HUD.format(1, 11, 1000000000, 11, 0)),
                2: rec(2, "WINESERVER pw_pc5_hud: flips hud=1 first=0 us=1,2,3,4,5,6,7,8,9,10"),
                4: rec(4, "WINESERVER pw_pc5_hud: flips hud=1 first=10 us=11")}
        for until in (None, 2125000000):
            with self.subTest(until=until):
                report, _ = PROBE["summarize"](6, ID.strip(), logs, until=until)
                self.assertEqual(report["presented"], 11)
                self.assertNotIn("flip_samples", report)

    def test_until_finishes_only_selected_hud(self):
        logs = {1: rec(1, HUD.format(1, 3, 1000000000, 3, 0)),
                2: rec(2, "radv/ps5: allocation bytes=128 type=6 flags=0x342 result=-2"),
                3: rec(3, FLIP), 4: rec(4, HUD.format(2, 3, 1000000000, 3, 0)),
                5: rec(5, FLIP.replace("hud=1", "hud=2"))}
        report, state = PROBE["summarize"](6, ID.strip(), logs, since=125000000, until=1125000000)
        self.assertEqual((report["records"], report["last_seq"], report["last_t"]), (1, 1, 1.125))
        self.assertEqual((report["hud"], report["presented"], report["failed_reports"]), (1, 3, 0))
        self.assertEqual((report["flip_samples"], report["flip_p99_us"]), (3, 40000))
        self.assertEqual((state["last_hud"], state["last_tick"]), (1, 1125000000))
        self.assertIsNone(state["first_failure"])

    def test_until_keeps_partial_flips_across_reads(self):
        logs = {1: rec(1, HUD.format(1, 11, 1000000000, 11, 0))}
        run = PROBE["summarize"]
        prior, state = run(6, ID.strip(), logs, until=1125000000)
        self.assertNotIn("flip_samples", prior)
        logs[2] = rec(2, "WINESERVER pw_pc5_hud: flips hud=1 first=0 us=1,2,3,4,5,6,7,8,9,10")
        partial, state = run(6, ID.strip(), logs, 1, state, until=1125000000)
        self.assertNotIn("flip_samples", partial)
        logs[3] = rec(3, "WINESERVER pw_pc5_hud: flips hud=1 first=10 us=11")
        final, state = run(6, ID.strip(), logs, 2, state, until=1125000000)
        self.assertEqual((final["records"], final["flip_samples"], final["flip_p99_us"]), (0, 11, 11))
        self.assertNotIn("presented", final)
        repeat, _ = run(6, ID.strip(), logs, 3, state, until=1125000000)
        self.assertNotIn("flip_samples", repeat)

    def test_until_stops_at_next_hud(self):
        logs = {1: rec(1, HUD.format(1, 3, 1000000000, 3, 0)),
                2: rec(2, HUD.format(2, 3, 1000000000, 3, 0)), 3: rec(3, FLIP)}
        report, state = PROBE["summarize"](6, ID.strip(), logs, until=1125000000)
        self.assertEqual(report["hud"], 1)
        self.assertNotIn("flip_samples", report)
        self.assertIsNone(state["pacing"].header)

    def test_interval_and_live_stall(self):
        logs = {i: rec(i, HUD.format(i, 0, 1000000000, 0, 0)) for i in range(1, 6)}
        report, _ = PROBE["summarize"](6, ID.strip(), logs, since=1500000000, until=4200000000)
        self.assertEqual((report["hud"], report["longest_zero_s"]), (2, 2))
        _, state = PROBE["summarize"](6, ID.strip(), {1: logs[1]})
        report, state = PROBE["summarize"](6, ID.strip(), {2: logs[2]}, 1, state)
        self.assertEqual(report["trailing_zero_s"], 2)
        report, _ = PROBE["summarize"](6, ID.strip(), {4: logs[4]}, 2, state)
        self.assertEqual((report["trailing_zero_s"], report["missing"]), (1, 1))

    def test_hardware_and_pager(self):
        first = QUEUE.format(10, 12, 11, 10000, 1500, 7)
        second = QUEUE.format(1000000010, 20, 18, 4010000, 101500, 14)
        io = "wine-ps5: swap_io pread_calls={} pread_bytes=100 pread_us=10 pread_max_us=5 pread_bad=0 " \
             "pwrite_calls=4 pwrite_bytes=500 pwrite_us=50 pwrite_max_us=24 pwrite_bad=0 window_hits=1 clock_bad=0"
        result = summarize(first, CPU.format(10, 4, 100, 7, 125), io.format(2), second,
                           CPU.format(1000000010, 8, 500, 9, 525), io.format(5),
                           "wine-ps5: pool direct_kib=12000 largest_kib=444 flex_kib=12 dmem_kib=100 file_kib=200")
        self.assertEqual(result["deltas"]["hwq"]["busy_ms"], 40)
        self.assertEqual(result["deltas"]["hwq"]["gap_ms"], 1)
        self.assertEqual(result["deltas"]["hwcpu"]["ready_ns"], 400)
        self.assertEqual(result["deltas"]["swap_io"]["pread_calls"], 3)
        self.assertEqual(result["last"]["pool"]["largest_kib"], 444)
        self.assertNotIn("hwq", summarize(first, second)["deltas"])
        self.assertTrue(summarize(io.format(3), io.format(2))["deltas"]["swap_io"]["reset"])
        self.assertNotIn("swap_batches", result["deltas"])
        cost = (" batch_count={} batch_us={} batch_pwrite_us={} batch_max_us=84000 batch_max_write_us=72000"
                " batch_max_calls=2 batch_max_pages=4 batch_last_us=2000 batch_last_write_us=0"
                " unlocked_runs=20 unlocked_pages=349 unlocked_retired=11 batch_split=12 disk_high=2097152 disk_holes=4589")
        first = io.format(3) + cost.format(10, 3000, 1000)
        second = io.format(4) + cost.format(12, 89000, 73000)
        result = summarize(first, second)
        self.assertEqual(result["last"]["swap_io"]["batch_max_write_us"], 72000)
        self.assertEqual(result["last"]["swap_io"]["batch_last_write_us"], 0)
        self.assertEqual(result["last"]["swap_io"]["unlocked_retired"], 11)
        self.assertEqual(result["last"]["swap_io"]["batch_split"], 12)
        self.assertEqual(result["last"]["swap_io"]["disk_high"], 2097152)
        self.assertEqual(result["last"]["swap_io"]["disk_holes"], 4589)
        self.assertEqual(result["deltas"]["swap_batches"]["other_us"], 14000)
        self.assertEqual(result["deltas"]["swap_batches"]["mean_us"], 43000)
        self.assertTrue(summarize(second, first)["deltas"]["swap_batches"]["reset"])

    def test_system_pool(self):
        report = summarize("radv/ps5: timeline created=2467 freed=27 errors=0",
                           "wine-ps5: pthread attempts=14 active=12 attr_bad=0 create_bad=1",
                           "wine-ps5: pthread_failure stage=3 rc=11 active=12",
                           "STDOUT [ScePthread/System] Internal Memory is running out.")
        self.assertEqual(report["last"]["pthread_failure"]["rc"], 11)
        self.assertEqual(report["last"]["timeline"]["created"], 2467)
        self.assertEqual(report["last"]["pthread"]["active"], 12)
        self.assertEqual(report["pthread_warnings"], [dict(seq=4, t=4.125)])

    def test_recovery(self):
        fit = summarize("wine-ps5: UMA recover bytes=46661632 before=10600448 clean=0 private=38371328 hot=0 "
                        "after=48971776 largest=180224 scanned=14893 retry=1 us=580000 handoff=1")
        self.assertEqual(fit["recovery"][0]["handoff"], 1)
        sample = summarize("PC5 scratch growth=53084160 available=51380224 returned=2097152 count=2")
        self.assertEqual(sample["last"]["scratch"]["returned"], 2097152)
        report = summarize(
            "wine-ps5: UMA pace commit_kib=20 closed_kib=0 service_us=1200 skipped=1",
            "wine-ps5: UMA pace commit_kib=40 closed_kib=16 service_us=3400 skipped=3 slices=7",
            "wine-ps5: private small_kib=64 issued_mib=5 filled_mib=2",
            "radv/ps5: split refused bytes=33554432 direct=20643840 blocks=988 map_failed=0 "
            "align=2097152 first=32768 rc=0x8002000c metadata=0 small=20643840 timeout=0 capacity=2048",
            "radv/ps5: page_tail bytes=33554432 blocks=1776 page_level=1 skipped=1457 reserve_failed=0 failed=0 rc=0 us=55040 first_align=16384",
            "wine-ps5: UMA recover bytes=33554432 before=20643840 clean=16777216 private=0 hot=0 "
            "after=37421056 largest=524288 scanned=0 retry=1 us=4391",
            "wine-ps5: UMA retry bytes=33554432 type=0 result=0",
            "wine-ps5: UMA retry bytes=33554432 type=2 result=-2")
        self.assertEqual(report["last"]["small_commit"]["small_kib"], 64)
        self.assertEqual(report["refused"][0]["shortfall"], 12910592)
        self.assertTrue(report["refused"][0]["upper_bound"])
        self.assertEqual(report["skipped_queries"], 1457)
        self.assertEqual(report["page_tails"][0]["first_align"], 16384)
        self.assertEqual(report["deltas"]["pace"]["service_us"], 2200)
        self.assertEqual(report["last"]["pace"]["slices"], 7)
        self.assertEqual(report["max_recovery_us"], 4391)
        self.assertEqual((report["retries"], report["retry_success"]), (2, 1))
        report = summarize(
            "wine-ps5: UMA skip bytes=4194304 reason=1",
            "wine-ps5: UMA recover bytes=2097152 before=0 clean=0 private=3145728 hot=0 "
            "after=2359296 largest=65536 scanned=753982 retry=1 us=6792 checks=2 valid=1 "
            "extensions=0 wide=1 limit_us=192000")
        self.assertEqual(report["last"]["UMA skip"], {"bytes": 4194304, "reason": 1})
        self.assertEqual((report["recovery"][0]["valid"], report["recovery"][0]["checks"]), (1, 2))
        self.assertEqual(report["recovery"][0]["limit_us"], 192000)

    def test_shared_recovery(self):
        base = ("wine-ps5: UMA recover bytes=2621440 before=0 clean=0 private=5242880 hot=0 "
                "after=4718592 largest=65536 scanned=609 retry=1 us=57512")
        loan = base + " paired=256 singles=0 missed=0 guard=1 retained=288 contended=1"
        routes = "wine-ps5: vm_routes fresh_kib=3072 mixed_kib=1536 kept_kib=512"
        report = summarize(base, *([loan] * 5), base + " paired=5 singles=2", routes)
        self.assertEqual(report["recovery_count"], 7)
        self.assertEqual(len(report["recovery"]), 4)
        self.assertEqual(report["recovery"][-1]["singles"], 2)
        self.assertEqual(report["recovery_sharing"], dict(samples=5, paired=1280, singles=0,
                                                         missed=0, guard=5, retained=1440, contended=5))
        self.assertEqual(report["last"]["vm_routes"], dict(fresh_kib=3072, mixed_kib=1536, kept_kib=512))
        self.assertNotIn("recovery_sharing", summarize(base))

    def test_vulkan_ownership(self):
        live = "PC5 vk_live ns=500 bytes=134217728 balanced=1 chunks=4096 slices=4000 mirror=1024"
        sizes = "PC5 vk_sizes ns=500 sparse={} small=0 s2=0 s8=0 s16=0 s32=0 s48=0 s64=67108864 mid=0 big=0"
        a, b = sizes.format(0), sizes.format(1)
        r = summarize(live, a, b, "wine-ps5: vm_routes tiny_kib=65200 pins=400 new_kib=99999",
                      "radv/ps5: upload_reserve pages=64 used=3 hits=7", "PC5 pso_cache queued=9 peak=20 dropped=0")
        self.assertEqual(r["vk_backing"], {"ns": 500, "ordinary": 67108864, "sparse_capable": 67108864})
        self.assertEqual(r["last"]["vm_routes"]["pins"], 400)
        self.assertEqual(r["last"]["upload_reserve"]["hits"], 7)
        self.assertEqual(r["last"]["pso_cache"]["peak"], 20)
        for bad in ((live, a, a), (live, a, b.replace("500", "501")),
                    (live.replace("balanced=1", "balanced=0"), a, b), (live, a, b.replace("big=0", "big=1"))):
            self.assertNotIn("vk_backing", summarize(*bad))

    def test_resident_ram(self):
        entry = ("wine-ps5: resident_ram pages=32 raw=1 gross_kib=512 charged_kib=621 net_kib=-109 "
                 "used_kib=100 samples={} accepted=52 declined=7 changed=1 hits=20 errors=0 zero_total=1 "
                 "encoded_kib=151 bins=14/4/20/14 windows=21 stalled=2 mode=1 restored=20 batch=5")
        report = summarize(entry.format(60), entry.format(62), "wine-ps5: residency net_kib=18880")
        row = report["last"]["resident_ram"]
        self.assertEqual((row["net_kib"], row["gross_kib"], row["charged_kib"]), (-109, 512, 621))
        self.assertEqual((row["le256"], row["le1024"], row["le4096"], row["larger"]), (14, 4, 20, 14))
        self.assertEqual((row["restored"], row["batch"], row["windows"]), (20, 5, 21))
        self.assertIn("resident_ram", report["deltas"])
        self.assertEqual(report["last"]["residency"]["net_kib"], 18880)

    def test_residency(self):
        r = summarize(
            "wine-ps5: residency direct_kib=1024 heap_kib=256 owned_kib=1280 saved_pages=256 "
            "disk_pages=128 zero_pages=120 packed_pages=8 net_kib=-9120 runs=131073 peak_runs=138512 run_limit=1048576 table_full=0",
            "radv/ps5: bo_usage ns=45252 driver=4294967296 direct=4294967296 flex=0 live_direct_only=2147483648 "
            "live_window=268435456 live_other=1879048192 retained=0",
            "wine-ps5: first_touch single=130 stream=42 demand_kib=12000 filled_kib=40000 issued_kib=160000")
        self.assertEqual(r["last"]["residency"]["net_kib"], -9120)
        self.assertEqual(r["last"]["residency"]["runs"], 131073)
        self.assertEqual(r["last"]["residency"]["run_limit"], 1048576)
        self.assertEqual(r["last"]["bo_usage"]["driver"], 1 << 32)
        self.assertEqual(r["last"]["first_touch"]["stream"], 42)

    def test_async_swap(self):
        entry = ("wine-ps5: swap_aio enabled={} pending=0 rc={} submitted=2 completed=1 bytes=65536 "
                 "fallbacks=1 errors={} from_bank=8 retired=1 max_observed_us=19000")
        report = summarize(entry.format(1, 0, 0), entry.format(0, -2, 1))
        last = report["last"]["swap_aio"]
        self.assertEqual((last["rc"], last["errors"], last["retired"]), (-2, 1, 1))
        self.assertEqual(last["max_observed_us"], 19000)
        self.assertIn("swap_aio", report["deltas"])
        self.assertNotIn("swap_io", report["deltas"])

    def test_aio_health_draining_ramp_and_failure(self):
        swap = ("wine-ps5: swap_aio enabled=1 pending=7 rc=0 submitted=10 completed=3 bytes=65536 "
                "fallbacks=0 errors=0 from_bank=0 retired=0 max_observed_us=9000 depth=8")
        old = summarize(swap, swap)
        self.assertNotIn("aio_health", old["last"])
        self.assertNotIn("aio_health", old["deltas"])
        entry = "wine-ps5: aio_health limit={} ramp={} draining={} stalls={} resumes={} late={} faults={}"
        drain = entry.format(1, 0, 1, 4, 3, 10, 0)
        r = summarize(swap, drain)
        self.assertEqual(r["last"]["swap_aio"]["pending"], 7)
        self.assertEqual(r["aio_sample"]["seq"], 1)
        self.assertEqual(r["last"]["aio_health"]["draining"], 1)
        self.assertNotIn("aio_health", r["deltas"])
        ramp = [entry.format(n, n, 0, 4, 4, 11, 0) for n in (1, 2, 4)]
        for n, event in zip((1, 2, 4), ramp):
            self.assertEqual(summarize(event)["last"]["aio_health"]["ramp"], n)
        normal = entry.format(8, 0, 0, 4, 4, 11, 0)
        failed = entry.format(1, 0, 0, 5, 4, 14, 1)
        r = summarize(drain, *ramp, normal, failed)
        self.assertEqual(r["last"]["aio_health"], dict(limit=1, ramp=0, draining=0, stalls=5,
                                                       resumes=4, late=14, faults=1))
        self.assertEqual(r["deltas"]["aio_health"], dict(stalls=1, resumes=1, late=4, faults=1, elapsed_s=5))
        self.assertEqual(summarize(failed, normal)["deltas"]["aio_health"], {"reset": True})
        self.assertNotIn("swap_aio", r["last"])
        later = entry.format(1, 0, 1, 6, 4, 15, 1)
        self.assertEqual(summarize(failed, later)["last"]["aio_health"]["draining"], 1)
        ramp = summarize(failed, later, entry.format(2, 2, 0, 6, 5, 15, 1))
        self.assertEqual(ramp["last"]["aio_health"]["ramp"], 2)
        self.assertEqual(ramp["deltas"]["aio_health"], dict(stalls=1, resumes=1, late=1, faults=0, elapsed_s=2))

    def test_aio_health_invalid_snapshot_does_not_replace_baseline(self):
        entry = "wine-ps5: aio_health limit={} ramp={} draining={} stalls={} resumes={} late={} faults={}"
        good = entry.format(8, 0, 0, 1, 1, 3, 0)
        bad = [entry.format(n, 0, 0, 1, 1, 3, 0) for n in (0, 3, 16)]
        bad.extend((entry.format(8, 8, 0, 1, 1, 3, 0), entry.format(4, 2, 0, 1, 1, 3, 0),
                    entry.format(1, 0, 2, 2, 1, 4, 0), entry.format(8, 0, 0, 1, 2, 3, 0),
                    entry.format(8, 0, 0, 1, 1, -1, 0), entry.format(8, 0, 0, 1, 1, 1 << 64, 0),
                    good.rsplit(" ", 1)[0], good.replace("aio_health", "aio_health_extra")))
        for line in bad:
            with self.subTest(line=line):
                self.assertNotIn("aio_health", summarize(line)["last"])
        end = entry.format(2, 2, 0, 2, 2, 6, 0)
        ident, records = PROBE["merge"]([ID + rec(1, good) + rec(2, bad[0]) + rec(3, end)])
        _, state = PROBE["summarize"](6, ident, records, until=2 * PROBE["NS"])
        partial, state = PROBE["summarize"](6, ident, records, after=1, baseline=state, until=3 * PROBE["NS"])
        self.assertNotIn("aio_health", partial["deltas"])
        r, _ = PROBE["summarize"](6, ident, records, after=2, baseline=state)
        self.assertEqual(r["deltas"]["aio_health"], dict(stalls=1, resumes=1, late=3, faults=0, elapsed_s=2))

    def test_paired_writes_and_positioned_scratch_verification(self):
        prefix = "wine-ps5: pager_io mode=native direct_read=1 direct_write=1 readback=1 verified_bytes=32768 aio_rc=0"
        self.assertNotIn("positioned_bytes", summarize(prefix)["last"]["pager_io"])
        self.assertEqual(summarize(prefix + " positioned_bytes=0")["last"]["pager_io"]["positioned_bytes"], 0)
        entry = "wine-ps5: aio_pairs enabled={} rc={} polls={} deletes={} fallbacks={} held={}"
        scalar = summarize(entry.format(0, -7, 0, 0, 0, 1))
        self.assertEqual(scalar["last"]["aio_pairs"]["held"], 1)
        r = summarize(prefix + " positioned_bytes=16384", prefix + " positioned_bytes=42",
                      entry.format(1, 0, 5, 2, 0, 0), entry.format(0, -3, 9, 3, 0, 1),
                      entry.format(1, 0, 10, 3, 0, 1), entry.format(1, 0, 9, 10, 0, 0),
                      entry.format(0, -1, 10, 4, 0, 3), entry.format(1, 0, 11, 3, -1, 0),
                      "wine-ps5: aio_pairs enabled=1 rc=0 polls=22")
        self.assertEqual(r["last"]["pager_io"]["positioned_bytes"], 16384)
        self.assertEqual(r["last"]["aio_pairs"]["rc"], -3)
        self.assertEqual(r["deltas"]["aio_pairs"]["held"], 1)
        self.assertEqual(r["deltas"]["aio_pairs"]["polls"], 4)
        self.assertEqual(r["deltas"]["aio_pairs"]["deletes"], 1)

    def test_wide_aio_snapshots(self):
        swap = ("wine-ps5: swap_aio enabled=1 pending={} rc=0 submitted=20 completed=12 bytes=65536 "
                "fallbacks=0 errors=0 from_bank=8 retired=1 max_observed_us=19000")
        pairs = "wine-ps5: aio_pairs enabled=1 rc=0 polls=5 deletes=2 fallbacks=0 held=0"
        old = summarize(swap.format(2), pairs, swap.format(3))
        self.assertEqual(old["last"]["aio_pairs"]["depth"], 2)
        self.assertEqual(old["last"]["swap_aio"]["depth"], 2)
        self.assertEqual(old["aio_sample"]["seq"], 1)
        wide = pairs + " depth=8 verified=8 peak=5 polled_ids=18 deleted_ids=7"
        held = ("wine-ps5: aio_pairs enabled=0 rc=-9 polls=8 deletes=4 fallbacks=0 held=5 "
                "depth=8 verified=8 peak=8 polled_ids=37 deleted_ids=18")
        r = summarize(swap.format(8) + " depth=8", wide, held, swap.format(9) + " depth=8",
                      swap.format(2) + " depth=bad", swap.format(1) + " depth=17")
        self.assertEqual(r["aio_sample"]["seq"], 1)
        self.assertEqual(r["last"]["swap_aio"]["pending"], 8)
        self.assertEqual(r["last"]["aio_pairs"]["held"], 5)
        self.assertEqual(r["last"]["aio_pairs"]["verified"], 8)
        self.assertEqual(r["last"]["aio_pairs"]["peak"], 8)
        self.assertEqual(r["deltas"]["aio_pairs"]["polled_ids"], 19)
        self.assertEqual(r["deltas"]["aio_pairs"]["deleted_ids"], 11)
        self.assertNotIn("peak", r["deltas"]["aio_pairs"])
        self.assertNotIn("polled_ids", summarize(pairs, wide)["deltas"]["aio_pairs"])
        scalar = ("wine-ps5: aio_pairs enabled=0 rc=-7 polls=0 deletes=0 fallbacks=0 held=0 "
                  "depth=8 verified=0 peak=1 polled_ids=0 deleted_ids=0")
        self.assertEqual(summarize(scalar)["last"]["aio_pairs"]["verified"], 0)
        for invalid in (wide.rsplit(" ", 1)[0], wide.replace("depth=8 ", ""), wide.replace("peak=5", "peak=9"),
                        wide.replace("verified=8", "verified=0"), wide.replace("verified=8", "verified=7"),
                        wide.replace("polled_ids=18", "polled_ids=9"), wide.replace("polled_ids=18", "polled_ids=41"),
                        wide.replace("deleted_ids=7", "deleted_ids=3"), held.replace("held=5", "held=9"),
                        held.replace("deleted_ids=18", "deleted_ids=33")):
            with self.subTest(invalid=invalid):
                self.assertNotIn("aio_pairs", summarize(invalid)["last"])

    def test_aio_queue_cumulative_and_partial(self):
        first = ("wine-ps5: aio_queue queued=1 high=1 sealed=5 posted=4 discarded=0 waits=3 resumed=3 "
                 "timeout=1 wait_us=150 worst_us=90 sync_full=1 wait_rc=0")
        final = ("wine-ps5: aio_queue queued=0 high=2 sealed=9 posted=8 discarded=1 waits=5 resumed=5 "
                 "timeout=3 wait_us=401 worst_us=200 sync_full=3 wait_rc=-9")
        ident, records = PROBE["merge"]([ID + rec(1, first) + rec(2, final)])
        _, baseline = PROBE["summarize"](6, ident, records, until=2 * PROBE["NS"])
        r, _ = PROBE["summarize"](6, ident, records, after=1, baseline=baseline)
        self.assertEqual(r["last"]["aio_queue"]["wait_rc"], -9)
        self.assertEqual(r["last"]["aio_queue"]["worst_us"], 200)
        self.assertEqual(r["deltas"]["aio_queue"], dict(sealed=4, posted=4, discarded=1, waits=2,
                         resumed=2, timeout=2, wait_us=251, sync_full=2, elapsed_s=1.0, mean_wait_us=125.5))
        self.assertEqual(summarize(final, first)["deltas"]["aio_queue"], {"reset": True})
        self.assertNotIn("mean_wait_us", summarize(first, first)["deltas"]["aio_queue"])
        for bad in (final.rsplit(" ", 1)[0], final.replace("queued=0", "queued=3"), final.replace("high=2", "high=3"),
                    final.replace("discarded=1", "discarded=2"), final.replace("resumed=5", "resumed=6"),
                    final.replace("timeout=3", "timeout=6"), final.replace("sync_full=3", "sync_full=-1"),
                    final.replace("wait_us=401", "wait_us=18446744073709551616")):
            with self.subTest(bad=bad):
                r = summarize(first, bad)
                self.assertEqual(r["last"]["aio_queue"]["queued"], 1)
                self.assertNotIn("aio_queue", r["deltas"])

    def test_commit_edges_recovery_and_loan_counters(self):
        edge = "wine-ps5: commit_edges code=14 reason=shared bytes=18374656 offset=0 vprot=3 shared=1"
        outcome = ("wine-ps5: commit_recovery bytes=18374656 fresh=18374656 runs=1 offset=0 protect=4 "
                   "phase=0 restored=1 retry=1 status=0xc000012d")
        report = summarize(edge, outcome, edge.replace("offset=0", "offset=16384"),
                           outcome.replace("phase=0", "phase=3"), outcome.replace("status=0xc000012d", ""),
                           "wine-ps5: deferred_write pages=384 loans=4 loan_posts=3")
        self.assertEqual([v["op"] for v in report["commit_events"]], ["edges", "recovery"])
        self.assertEqual(report["commit_events"][1]["status"], 0xc000012d)
        self.assertEqual(report["last"]["deferred_write"]["loan_posts"], 3)

    def test_multiple_submit_is_independent_of_vector_poll(self):
        record = "wine-ps5: aio_multi enabled={} rc={} calls={} errors={} live={}"
        r = summarize(record.format(1, 0, 2, 0, 2), record.format(1, 0, 6, 0, 1),
                      record.format(0, -41, 7, 1, 2), record.format(1, -1, 7, 1, 0),
                      record.format(1, 0, 8, 0, 3), record.format(0, -31, 0, 1, 0))
        self.assertEqual(r["last"]["aio_multi"]["rc"], -41)
        self.assertEqual(r["deltas"]["aio_multi"]["calls"], 5)
        self.assertEqual(r["deltas"]["aio_multi"]["errors"], 1)
        self.assertNotIn("aio_pairs", r["last"])
        self.assertEqual(summarize(record.format(0, -31, 0, 0, 0))["last"]["aio_multi"]["enabled"], 0)

    def test_mixed_reserve(self):
        report = summarize(
            "radv/ps5: host_heap mapped_kib=524288 upload_retired_kib=1024 gs_retired_kib=65536 "
            "arenas=8 cmd_drop=77 cmd_trim=22 shader_fit=7 shader_fit_kib=64 shader_grow=8",
            "radv/ps5: page_tail bytes=8388608 blocks=2 page_level=0 skipped=0 reserve_failed=1 failed=1 "
            "rc=0x8002000c us=1364 first_align=65536 plan=2 fit=7372800 direct=1015808 flex=7372800 reserve_need=524288 "
            "races=9 reprobes=8 shrinks=3 stale=2 budget_us=450000 batched=7919 misses=1",
            "radv/ps5: split refused bytes=8388608 direct=1015808 blocks=2 map_failed=0 align=2097152 "
            "first=360448 rc=0x8002000c metadata=0 small=1015808 timeout=0 capacity=32 require_direct=0 flex=7372800 "
            "stage=6 last_align=16384 last_extent=65536 last_request=65536 last_skip=1 races=9 reprobes=8 shrinks=3 stale=2 "
            "budget_us=250000 elapsed_us=250022 batched=128 misses=2",
            "wine-ps5: UMA placement bytes=8388608 direct=1540096 type=3",
            "wine-ps5: UMA recover bytes=1540096 before=1409024 clean=0 private=2097152 hot=0 "
            "after=2473984 largest=753664 scanned=1679 retry=1 us=43384 checks=2 valid=1 dips=1 "
            "stop=0 peak=2473984 goal=3637248 cpu_zero=212992 cpu_restore=81 exchange_pages=80 joined_us=122000 "
            "waiters=4 demand=83886080 cohort=19 reserved=1540096 walk_first=1 walk_last=0 queries=23380")
        self.assertEqual(report["max_joined_us"], 122000)
        self.assertEqual(report["admitted_after_join"], 1)
        self.assertEqual(report["recovery"][0]["queries"], 23380)
        self.assertEqual(report["recovery"][0]["walk_first"], 1)
        self.assertEqual(report["recovery"][0]["walk_last"], 0)
        self.assertEqual(report["page_tails"][0]["batched"], 7919)
        self.assertEqual(report["refused"][0]["elapsed_us"], 250022)
        self.assertEqual(report["refused"][0]["misses"], 2)
        self.assertEqual(report["recovery"][0]["joined_us"], 122000)
        self.assertEqual(report["recovery"][0]["waiters"], 4)
        self.assertEqual(report["recovery"][0]["demand"], 83886080)
        self.assertEqual(report["recovery"][0]["cohort"], 19)
        self.assertEqual(report["recovery"][0]["reserved"], 1540096)
        self.assertEqual(report["page_tails"][0]["reserve_need"], 524288)
        self.assertEqual(report["page_tails"][0]["reprobes"], 8)
        self.assertEqual(report["refused"][0]["stage"], 6)
        self.assertEqual(report["refused"][0]["last_request"], 65536)
        self.assertEqual(report["refused"][0]["shrinks"], 3)
        self.assertEqual(report["refused"][0]["shortfall"], 0)
        self.assertEqual(report["refused"][0]["direct_gap"], 7372800)
        self.assertEqual(report["last"]["UMA placement"]["direct"], 1540096)
        self.assertEqual(report["recovery"][0]["dips"], 1)
        self.assertEqual(report["recovery"][0]["exchange_pages"], 80)
        self.assertEqual(report["last"]["host_heap"]["gs_retired_kib"], 65536)
        self.assertEqual(report["last"]["host_heap"]["arenas"], 8)
        self.assertEqual(report["last"]["host_heap"]["shader_fit_kib"], 64)
        self.assertEqual(report["last"]["host_heap"]["cmd_drop"], 77)

    def test_vulkan_heap_pressure(self):
        report = summarize(
            "radv/ps5: heap_relief peer=11 exact=4 split=2 parts=6 aborted=0 lost=0",
            "radv/ps5: host_heap mapped_kib=323584 peak_kib=323584 segments=79 fallbacks=784 "
            "extent=114688 pressure=1 trims=14739 retries=747 arenas=8 cs_create_fail=0 cs_grow_fail=1 "
            "cs_backoff=27 cs_limited=11 cs_reused=2 cs_shrink=9000",
            "radv/ps5: cs_failure words=20480 required=20480 growth=1 requested=40960",
            "PC5 vk_failure vr=-1",
            "PC5 api_failure method=d3d12_command_list_Close stage=end hr=0x8007000e size=0 vr=-1",
            "radv/ps5: heap_relief peer=16 exact=7 split=4 parts=12 aborted=1 lost=0")
        self.assertEqual(report["last"]["host_heap"]["cs_backoff"], 27)
        self.assertEqual(report["last"]["heap_relief"]["lost"], 0)
        delta = report["deltas"]["heap_relief"]
        self.assertEqual((delta["peer"], delta["exact"], delta["split"], delta["aborted"]), (5, 3, 2, 1))
        cs, vk, api = report["memory_events"]
        self.assertEqual((cs["growth"], cs["requested"], cs["required"]), (1, 40960, 20480))
        self.assertEqual((vk["vr"], api["method"], api["stage"]), (-1, "d3d12_command_list_Close", "end"))

    def test_concurrent_restore_and_refault_window(self):
        first = "wine-ps5: fault_read issued=50 joined=8 busy=2 stale=1 invalid=0 peak=4 concurrent=27 "
        report = summarize(
            first + "read_us=3000 relock_us=300 during_write=17 slow=0 max_us=990 prefetched=7",
            "wine-ps5: refault_guard sample_in=120 sample_out=350 active=1 ceiling_kib=24576 idle=61 commit=7 budget=4",
            "wine-ps5: fault_read issued=68 joined=9 busy=2 stale=2 invalid=0 peak=5 concurrent=37 "
            "read_us=5000 relock_us=510 during_write=19 slow=0 max_us=1000 prefetched=18",
            "wine-ps5: refault_guard sample_in=3 sample_out=130 active=0 ceiling_kib=0 idle=63 commit=8 budget=4")
        self.assertEqual(report["last"]["fault_read"]["peak"], 5)
        self.assertEqual(report["last"]["refault_guard"]["sample_in"], 3)
        self.assertEqual(report["deltas"]["refault_guard"]["idle"], 2)
        self.assertEqual(report["deltas"]["fault_read"]["issued"], 18)
        self.assertEqual(report["deltas"]["fault_read"]["concurrent"], 10)
        self.assertEqual(report["deltas"]["fault_read"]["relock_us"], 210)
        self.assertNotIn("swap_io", report["deltas"])

    def test_native_paths_are_optional_and_unmap_samples_are_not_lifetime_totals(self):
        r = summarize(
            "wine-ps5: pager_io tested=1 direct_read=1 direct_write=0 read_ns=65 native_read_ns=42 "
            "write_ns=88 native_write_ns=94",
            "wine-ps5: pager_io tested=0 direct_read=1 direct_write=0 read_ns=1 native_read_ns=2 "
            "write_ns=3 native_write_ns=4",
            "wine-ps5: fault_read exchanged=25 borrowed=19",
            "radv/ps5: direct_unmap blocks=512 runs=30 calls=62 total_us=998 clean=1",
            "radv/ps5: direct_unmap blocks=512 runs=33 calls=64 total_us=789 clean=1",
            "radv/ps5: direct unmap uncertain bytes=262144 retained=16",
            "radv/ps5: direct_unmap blocks=1024 runs=40 calls=201 total_us=3010 clean=0",
            "wine-ps5: fault_read exchanged=47 borrowed=34")
        self.assertEqual(r["last"]["pager_io"]["native_read_ns"], 42)
        self.assertEqual(r["last"]["fault_read"]["exchanged"], 47)
        self.assertEqual(r["deltas"]["fault_banks"]["borrowed"], 15)
        self.assertEqual(r["deltas"]["fault_banks"]["exchanged"], 22)
        self.assertEqual((r["unmap_samples"], r["sampled_unmap_runs"], r["sampled_unmap_calls"]), (2, 70, 263))
        self.assertEqual(r["sampled_unmap_blocks"], 1536)
        self.assertEqual(r["sampled_unmap_total_us"], 4008)
        self.assertEqual(r["last"]["direct_unmap"]["clean"], 0)
        self.assertEqual(r["last"]["uncertain_unmap"]["retained"], 16)
        self.assertEqual(r["unmap_quarantines"], 1)

    def test_separate_io_budgets_and_emergency_file_pages(self):
        prefix = ("wine-ps5: pager_io tested=1 direct_read=1 direct_write=0 read_ns=50000 native_read_ns=35000 "
                  "write_ns=1500000 native_write_ns=1800000 ")
        r = summarize(
            prefix + "read_tested=1 write_tested=0 read_pairs=8 write_pairs=3 "
                     "read_wins=8 write_wins=1 read_stop=0 write_stop=1",
            prefix + "read_tested=0 write_tested=1 read_pairs=0 write_pairs=4 "
                     "read_wins=0 write_wins=2 read_stop=3 write_stop=5",
            prefix + "read_pairs=8",
            "wine-ps5: file_frames count=32 held=0 fills=9 recycled=0 failed=0 denied=0 maps=0 missed=0",
            "wine-ps5: file_frames count=32 held=0 fills=81 recycled=49 failed=1 denied=0 maps=1 missed=0")
        self.assertEqual(r["last"]["pager_io"]["read_pairs"], 8)
        self.assertEqual(r["last"]["pager_io"]["write_stop"], 1)
        self.assertEqual(r["last"]["file_frames"]["count"], 32)
        self.assertEqual(r["deltas"]["file_frames"]["fills"], 72)
        self.assertEqual(r["deltas"]["file_frames"]["recycled"], 49)
        self.assertEqual(r["deltas"]["file_frames"]["maps"], 1)

    def test_native_only_io_and_file_readers(self):
        r = summarize(
            "wine-ps5: pager_io mode=native direct_read=1 direct_write=1 readback=1 verified_bytes=32768 aio_rc=0",
            "wine-ps5: pager_io mode=native direct_read=1 direct_write=1 readback=1 verified_bytes=1 aio_rc=-6",
            "wine-ps5: file_frames count=32 held=0 fills=90 recycled=58 failed=0 denied=0 maps=0 missed=0 parallel=77 joined=3",
            "wine-ps5: file_frames count=32 held=0 fills=188 recycled=156 failed=0 denied=0 maps=0 missed=0 parallel=165 joined=16")
        self.assertEqual(r["last"]["pager_io"]["mode"], "native")
        self.assertNotIn("read_pairs", r["last"]["pager_io"])
        self.assertEqual(r["last"]["pager_io"]["verified_bytes"], 32768)
        self.assertEqual(r["deltas"]["frame_readers"]["parallel"], 88)
        self.assertEqual(r["deltas"]["frame_readers"]["joined"], 13)
        self.assertEqual(r["deltas"]["file_frames"]["fills"], 98)
        self.assertEqual(r["last"]["file_frames"]["parallel"], 165)
        failed = summarize("wine-ps5: pager_io mode=native direct_read=1 direct_write=1 readback=0 verified_bytes=0 aio_rc=-6")
        self.assertEqual(failed["last"]["pager_io"]["aio_rc"], -6)

    def test_pressure_counters_are_optional(self):
        r = summarize(
            "wine-ps5: deferred_write wide=1 capped=2",
            "wine-ps5: file_frames bypassed=60 probes=4",
            "wine-ps5: fault_read interleaved=8 short_span=1 second_hits=3 sibling=4 sibling_retry=0",
            "wine-ps5: deferred_write wide=6 capped=9",
            "wine-ps5: file_frames bypassed=79 probes=6",
            "wine-ps5: fault_read interleaved=22 short_span=3 second_hits=14 sibling=12 sibling_retry=2",
            "wine-ps5: UMA probe bytes=67108864 available=80 largest=16 query_us=81 total_us=199 "
            "saved_kib=2048 hot_out=0 cpu_kib=16 queries=1300 walk_flags=1")
        self.assertEqual(r["deltas"]["writeback_extents"]["capped"], 7)
        self.assertEqual(r["deltas"]["frame_pressure"]["bypassed"], 19)
        self.assertEqual(r["deltas"]["restore_streams"]["second_hits"], 11)
        self.assertEqual(r["last"]["fault_read"]["sibling_retry"], 2)
        self.assertEqual(r["probes"][-1]["queries"], 1300)
        self.assertEqual(r["probes"][-1]["walk_flags"], 1)

    def test_deferred_write_and_batch_map(self):
        report = summarize(
            "wine-ps5: batch_map ok=1 count=2 size=65536 scalar_ns=3150 batch_ns=2320 processed=2 stage=0 rc=0 held_kib=0 cleanup=0",
            "wine-ps5: pressure_burst cpu_pages=100 gpu_kib=65536 low_kib=81920 high_kib=90112 pulses=64 saved_kib=32256 wide=41",
            "wine-ps5: deferred_write pages=900 submitted=21 posted=675 flushes=3 flushed=192 blocked_us=4531 worst_us=1922 singles=0 cancelled=2 failed=0 blocked=0 breaks=0",
            "wine-ps5: pressure_burst cpu_pages=0 gpu_kib=0 low_kib=0 high_kib=0 pulses=68 saved_kib=36352 wide=42",
            "wine-ps5: deferred_write pages=910 submitted=22 posted=710 flushes=3 flushed=192 blocked_us=4531 worst_us=1922 singles=0 cancelled=4 failed=0 blocked=0 breaks=0")
        self.assertEqual(report["last"]["batch_map"]["processed"], 2)
        self.assertEqual(report["last"]["deferred_write"]["worst_us"], 1922)
        self.assertEqual(report["deltas"]["pressure_burst"]["saved_kib"], 4096)
        self.assertEqual(report["deltas"]["deferred_write"]["pages"], 10)
        self.assertEqual(report["deltas"]["deferred_write"]["posted"], 35)
        self.assertNotIn("swap_aio", report["deltas"])
        fail = summarize("wine-ps5: batch_map ok=0 count=2 size=65536 scalar_ns=3101 batch_ns=0 processed=-1 stage=8 rc=-12 held_kib=128 cleanup=2")
        self.assertEqual(fail["last"]["batch_map"]["rc"], -12)
        self.assertEqual(fail["last"]["batch_map"]["held_kib"], 128)

    def test_separate_batch_probe_sizes_and_observed_calls(self):
        r = summarize("radv/ps5: batch_probe unit=16384 count=16 processed=16 rc=0 stage=0 held=0 enabled=1",
                      "radv/ps5: batch_probe unit=65536 count=16 processed=1 rc=-3 stage=3 held=0 enabled=0",
                      "radv/ps5: batch_tail bytes=33554432 calls=5 mapped=75 fallback=1 misplaced=1 held=0 ns=341 blocks=130",
                      "radv/ps5: batch_tail bytes=134217728 calls=6 mapped=81 fallback=0 misplaced=0 held=0 ns=412 blocks=97",
                      "radv/ps5: batch_tail bytes=16384 calls=1 mapped=17 fallback=0 misplaced=0 held=0 ns=4 blocks=20",
                      "radv/ps5: heap_relief peer=29 exact=5 split=2 parts=5 aborted=0 lost=0 batch_calls=2 "
                      "batch_ok=1 batch_parts=2 batch_refused=1 batch_quarantine=0")
        self.assertEqual(r["last"]["batch_probe_16384"]["enabled"], 1)
        self.assertEqual(r["last"]["batch_probe_65536"]["rc"], -3)
        self.assertNotIn("batch_probe_32768", r["last"])
        self.assertEqual((r["batch_samples"], r["sampled_batch_calls"], r["sampled_batch_mapped"]), (2, 11, 156))
        self.assertEqual(r["last"]["heap_relief"]["batch_parts"], 2)
        self.assertEqual(r["last"]["batch_tail"]["bytes"], 134217728)

    def test_paging_pressure_samples(self):
        report = summarize(
            "wine-ps5: UMA skip bytes=8912896 reason=4",
            "wine-ps5: swap_aio enabled=1 pending=2 rc=0 submitted=10 completed=8 bytes=262144 "
            "fallbacks=2 errors=0 from_bank=4 retired=3 max_observed_us=7000",
            "wine-ps5: UMA skip bytes=8912896 reason=4",
            "wine-ps5: UMA skip bytes=1024 reason=5",
            "wine-ps5: swap_aio enabled=0 pending=0 rc=-2",
            "wine-ps5: exchange zero=3 restore=8 failed=0 saved=16 groups=1 extra=7")
        self.assertEqual(report["skip_counts"], {"4": 2, "5": 1})
        self.assertEqual([r["seq"] for r in report["skip_events"]], [1, 3, 4])
        self.assertEqual(report["aio_sample"], {"seq": 2, "t": 2.125})
        self.assertEqual(report["last"]["swap_aio"]["pending"], 2)
        self.assertEqual(report["last"]["exchange"]["extra"], 7)

    def test_window(self):
        line = "radv/ps5: window32=1 stage={} bytes=16793600 direct={} blocks=5 align=2097152 " \
               "phys_align=16384 pool=12884901888 first=4833280 last=16384 rc=0 unmap=0 us=302"
        probe = "wine-ps5: UMA probe bytes=16777344 available=31234567 largest=4833280 " \
                "query_us=231 total_us=350 saved_kib=1024 hot_out=0"
        result = summarize(probe, line.format("allocate", 4096), line.format("success", 16793600),
                           line.format("PrivateMarker", 16793600), line.format("success", 16793601))
        self.assertEqual((result["window_reports"], result["window_success"]), (2, 1))
        self.assertEqual((result["max_query_us"], result["max_probe_us"]), (231, 350))
        self.assertEqual(result["windows"][1]["first"], 4833280)
        self.assertNotIn("PrivateMarker", json.dumps(result))
        result = summarize(line.format("success", 16793600) + " page_level=1 skipped=608",
                           line.format("headroom", 16793600) + " page_level=1 skipped=992")
        self.assertEqual(result["window_reports"], 2)
        self.assertEqual(result["window_native_success"], 1)
        self.assertEqual(result["window_skipped_queries"], 1600)
        result = summarize(line.format("batch", 524288) + " groups=3 mapped=32 held=0 reprobes=1 budget_us=125000",
                           line.format("changed", 0) + " groups=1 mapped=0 held=16 reprobes=0 budget_us=125000",
                           line.format("success", 16793600).replace("blocks=5", "blocks=1025") +
                           " groups=64 mapped=1024 held=0 reprobes=0 budget_us=175000")
        self.assertEqual(result["window_sampled_groups"], 68)
        self.assertEqual(result["window_sampled_mapped"], 1056)
        self.assertEqual(result["window_sampled_held"], 16)
        self.assertEqual(result["windows"][-1]["budget_us"], 175000)

    def test_remote_scope(self):
        calls = []

        def fake(cmd, **kwargs):
            calls.append(cmd)
            self.assertEqual(kwargs["timeout"], 6)
            self.assertIn("--noproxy", cmd)
            self.assertEqual(cmd[cmd.index("--connect-timeout") + 1], "5")
            self.assertEqual(cmd[cmd.index("--max-time") + 1], "6")
            self.assertTrue(cmd[-1].startswith("ftp://10.0.1.93:2121/data/prospero-win/logs/"))
            if cmd[-1].endswith("next.txt"):
                return subprocess.CompletedProcess(cmd, 0, b"7\n")
            if cmd[-1].endswith("session-6.log"):
                return subprocess.CompletedProcess(cmd, 0, ID + rec(1, "raw"))
            return subprocess.CompletedProcess(cmd, 78)

        args = argparse.Namespace(host="10.0.1.93", port=2121, local=None)
        with patch.object(subprocess, "run", side_effect=fake):
            self.assertEqual(PROBE["snapshot"](args)[0], 6)
            with self.assertRaises(ValueError):
                PROBE["read_file"](args, "../other")
        self.assertEqual(len(calls), 5)


if __name__ == "__main__":
    unittest.main()
