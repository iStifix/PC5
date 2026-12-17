#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Black-box tests for the offline PC5 performance log analyzer."""
import csv
import io
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / "tools" / "pc5-perf.py"
PRIVATE = "PrivateMarker"
HUD = "WINESERVER pw_pc5_hud: second "
START = """REC seq=1 t=901.2 PW_WINE64 alive tick=1 cpu_ms=500
REC seq=2 t=901.3 PC5 file cache views=3 resident_kib=1024 reads=10 refaults=2 evictions=4 errors=1 fault_us=30 worst_us=300 slow=1
REC seq=3 t=901.4 WINESERVER pw_pc5_hud: second fps=60 frame_us=16600 gpu=85 cpu=-1 busiest_cpu=-1 p50_ms=16 p95_ms=20 p99_ms=29 max_us=34567 over25=2 over50=0
REC seq=4 t=901.5 PW_WINE64 memory flexible_free=2K dmem_failures=4
"""
END = """REC seq=5 t=902.2 PW_WINE64 alive tick=2 cpu_ms=3000
REC seq=6 t=902.3 PC5 file cache views=5 resident_kib=512 reads=18 refaults=5 evictions=9 errors=2 fault_us=11030 worst_us=9999 slow=3
REC seq=7 t=902.4 WINESERVER pw_pc5_hud: second fps=20 frame_us=50000 gpu=55 cpu=58 busiest_cpu=92 p50_ms=50 p95_ms=90 p99_ms=128 max_us=245678 over25=19 over50=5
REC seq=8 t=902.5 PW_WINE64 memory flexible_free=0K dmem_failures=5
REC seq=9 t=902.51 STDERR PC5 present queue_us=9000 fence_us=50000 result=0
REC seq=10 t=902.55 PC5 present queue_us=42000 fence_us=107000 result=-4
REC seq=11 t=902.6 radv/ps5: GPU stall wait_ms=1800 target=4242001
REC seq=12 t=902.7 WINESERVER radv/ps5: GPU lost wait_ms=5000
REC seq=13 t=902.8 STDOUT Could not allocate memory: System out of memory!
REC seq=14 t=902.9 STDERR VK_ERROR_OUT_OF_DEVICE_MEMORY
"""


def flip_report(hud, first_seq, intervals):
    rows = [f"REC seq={first_seq} t={hud} {HUD}fps=60 hud={hud} flip_count={len(intervals)} flip_lost=0\n"]
    for first in range(0, len(intervals), 10):
        values = ",".join(map(str, intervals[first:first + 10]))
        rows.append(f"REC seq={first_seq + len(rows)} t={hud}.1 WINESERVER pw_pc5_hud: flips "
                    f"hud={hud} first={first} us={values}\n")
    return rows


def gpu_report(clock, first_seq, scale):
    rows = []
    for size in range(3):
        n = (size + 1) * scale
        messages = (
            f"gpu_span size={size} retired={n} words={n*100} busy_us={n*90} gap_us={n*50} "
            f"barriers={n} submit_us={n*2} empty_gap_us={n*45} pre_submit_us={n*40}",
            f"gpu_feed size={size} before_ready_us={n*36} same_us={n*2} other_us={n} "
            f"cpu_min_us=0 cpu_max_us={n} unknown_us={n}",
            f"gpu_record size={size} before_begin_us={n*30} same_us={n*3} other_us={n*2} "
            f"cpu_min_us={n} cpu_max_us={n*3} unmarked_us={n}",
            f"gpu_prefix size={size} earlier_us={n*15} incomplete_us={n*3} "
            f"cpu_min_us={n*10} cpu_max_us={n*25} PrivateMarker ref=4242001",
        )
        for message in messages:
            rows.append(f"REC seq={first_seq + len(rows)} t={clock} WINESERVER radv/ps5: {message}\n")
    return rows


class PerfTests(unittest.TestCase):
    def test_device_commands_use_complete_samples_and_reset_on_restart(self):
        def device(n, scalar, single, dynamic, multi):
            return (f"REC seq={n} t={n} WINE PC5 Vulkan device scalar={scalar} single_set={single} "
                    f"dynamic_sets={dynamic} multi_sets={multi}\n")

        self.log.write_text(
            device(1, 5, 10, 4, 3) + device(2, 9, 16, 5, 5)
            + "REC seq=3 t=3 WINE PC5 Vulkan device scalar=999\n"
            + "REC seq=4 t=4 WINE PC5 Vulkan draw batch enabled capacity=96\n"
            + device(5, 30, 60, 20, 10) + device(6, 33, 63, 21, 12),
            encoding="utf-8")
        self.assertIn("scalar=7  single_set=9  dynamic_sets=2  multi_sets=4", self.run_cli(self.log).stdout)

    def test_copy_work_uses_matching_intervals(self):
        self.log.write_text(
            "REC seq=1 t=30.2 WINESERVER radv/ps5: copy_work offers=7 words=600000 assisted=3 "
            "shared_words=49152 wait_us=4 delayed=0\n"
            "REC seq=2 t=31.2 WINESERVER radv/ps5: copy_work offers=10 words=900000 assisted=5 "
            "shared_words=81920 wait_us=10 delayed=1\n"
            "REC seq=3 t=32.2 WINESERVER radv/ps5: copy_work offers=12 words=1200000 assisted=0 "
            "shared_words=163840 wait_us=12 delayed=1\n", encoding="utf-8")
        report = self.run_cli(self.log).stdout
        self.assertIn("offers=3  words=300000  assisted=2  shared_words=32768  wait_us=6  delayed=1", report)

    def test_pager_and_compilation_reset_independently(self):
        lines = []
        for i, (owner, calls) in enumerate(((10, 9), (14, 1), (2, 5))):
            lines.append(f"REC seq={2*i+1} t={10+i}.1 WINESERVER PC5 pager_locks parallel={owner} "
                         f"joined=1 locked=2 stale=0 wait_us={owner*5} relock_us={owner*20}\n")
            lines.append(f"REC seq={2*i+2} t={10+i}.2 WINESERVER radv/ps5: shader_compile calls={calls} "
                         f"wall_us={calls*70} cpu_us={calls*50} invalid=0\n")
        self.log.write_text("".join(lines), encoding="utf-8")
        target = self.folder / "resources.csv"
        self.run_cli(self.log, "--csv", target)
        rows = list(csv.DictReader(io.StringIO(target.read_text(encoding="utf-8"))))
        self.assertEqual([r["pager_locks_relock_us_delta"] for r in rows if r["pager_locks_relock_us_delta"]], ["80"])
        self.assertEqual([r["compile_cpu_us_delta"] for r in rows if r["compile_cpu_us_delta"]], ["200"])

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.folder = Path(self.temp.name)
        self.log = self.folder / (PRIVATE + " тест.log")

    def run_cli(self, *args, code=0):
        run = subprocess.run([sys.executable, "-B", str(TOOL), *map(str, args)], capture_output=True, text=True,
                             encoding="utf-8", errors="replace", timeout=10)
        for forbidden in (PRIVATE, "REC seq=", "4242001", "Traceback", str(self.folder), "pw_pc5_hud:"):
            self.assertNotIn(forbidden, run.stdout + run.stderr)
        self.assertEqual(run.returncode, code, run.stdout + run.stderr)
        return run

    def test_buffer_counts(self):
        self.log.write_text(
            "REC seq=1 t=11.1 " + HUD + "fps=60 bo_created=2 win_pages=1 win_maps=1 win_fallback=0 win_other=1 submits=4\n"
            "REC seq=2 t=12.2 " + HUD + "fps=0 bo_created=657 win_pages=653 win_maps=11 win_fallback=1 win_other=3 submits=4\n"
            "REC seq=3 t=13.2 " + HUD + "fps=54 bo_created=5 win_pages=3 win_maps=1 win_fallback=0 win_other=1 submits=2\n"
            "REC seq=4 t=14.2 " + HUD + "fps=60\n", encoding="utf-8")
        output = self.folder / "buffers.csv"
        self.run_cli(self.log, "--csv", output)
        initial, burst, reset, legacy = csv.DictReader(io.StringIO(output.read_text(encoding="utf-8")))
        for row in (initial, reset, legacy):
            self.assertEqual(row["bo_created_delta"], "")
        for name, expected in {"fps": 0, "buffers_interval_ms": 1100, "bo_created_delta": 655,
                               "win_pages_delta": 652, "win_maps_delta": 10, "win_fallback_delta": 1,
                               "win_other_delta": 2, "submits_delta": 0}.items():
            self.assertEqual(float(burst[name]), expected, name)

    def test_pager_and_submit_phases(self):
        self.log.write_text(
            "REC seq=1 t=1.1 PC5 pager open_us=1 read_us=5 calls=4 bytes=512 first=1 remaps=1 recycled=2\n"
            "REC seq=2 t=1.2 WINESERVER radv/ps5: phases deps_us=2 lock_us=1 parts=9 gap_us=500 trace_us=35\n"
            "REC seq=3 t=2.1 PC5 pager open_us=4 read_us=9 calls=6 bytes=2048 first=2 remaps=6 recycled=9\n"
            "REC seq=4 t=2.2 WINESERVER radv/ps5: phases deps_us=8 lock_us=1 parts=12 gap_us=120000 trace_us=77\n"
            "REC seq=5 t=3.1 PC5 pager open_us=0 read_us=0 calls=0 bytes=0 first=0\n"
            "REC seq=6 t=3.2 WINESERVER radv/ps5: phases deps_us=1 lock_us=0 parts=2 gap_us=350\n"
            "REC seq=7 t=4.2 " + HUD + "fps=52\n", encoding="utf-8")
        output = self.folder / "phases.csv"
        report = self.run_cli(self.log, "--csv", output).stdout
        self.assertIn("Longest gap between submissions  120 ms", report)
        initial, sample, reset, legacy = csv.DictReader(io.StringIO(output.read_text(encoding="utf-8")))
        for row in (initial, reset, legacy):
            self.assertEqual(row["pager_read_us_delta"], "")
            self.assertEqual(row["submit_parts_delta"], "")
        for key, value in {"pager_bytes_delta": 1536, "pager_read_us_delta": 4, "pager_calls_delta": 2,
                           "pager_remaps_delta": 5, "pager_recycled_delta": 7, "submit_trace_us_delta": 42,
                           "submit_deps_us_delta": 6, "submit_lock_us_delta": 0, "submit_parts_delta": 3,
                           "pager_interval_ms": 1000, "submit_interval_ms": 1000, "submit_gap_us": 120000}.items():
            self.assertEqual(float(sample[key]), value)
        self.assertEqual(sample["submit_agc_us_delta"], "")
        self.assertEqual(reset["submit_gap_us"], "350")

    def test_split_buffers_and_device_memory(self):
        self.log.write_text(
            "REC seq=1 t=100.1 WINESERVER radv/ps5: 671088640 bytes of device memory taken in 4 blocks flex_bytes=94371840\n"
            "REC seq=2 t=100.3 radv/ps5: 67108864 bytes of device memory taken in 2 blocks flex_bytes=0\n"
            "REC seq=3 t=100.4 radv/ps5: 42 bytes of device memory taken in 2 blocks flex_bytes=43\n"
            "REC seq=4 t=101.0 radv/ps5: split refused bytes=671088640 direct=576716800 blocks=3 map_failed=1\n"
            "REC seq=5 t=101.1 WINE 107.1:0020:010c:err:vkd3d-proton:vkd3d_allocate_device_memory: "
            "Failed to allocate device memory (size 671088640, type_flags 0x1, type_mask 0x7ad).\n"
            "REC seq=6 t=101.2 STDOUT with error E_OUTOFMEMORY\n"
            "REC seq=7 t=144.1 PW_WINE64 direct memory free=599 MiB of 12288 MiB, largest free block 506 MiB\n"
            "REC seq=8 t=145.1 PW_WINE64 direct memory free=20 MiB of 12288 MiB, largest free block 506 MiB\n"
            "REC seq=9 t=146.1 radv/ps5: 67108864 bytes of device memory taken in 2 blocks\n",
            encoding="ascii")
        run = self.run_cli(self.log, "--csv", "-")
        first, failure, memory, legacy = csv.DictReader(io.StringIO(run.stdout))
        self.assertEqual((first["split_buffers"], first["split_flex_bytes"]), ("2", "94371840"))
        self.assertEqual((failure["split_refusals"], failure["split_map_failures"]), ("1", "1"))
        self.assertEqual(failure["device_failure_max_bytes"], "671088640")
        self.assertEqual((memory["second"], memory["direct_free_mib"], memory["largest_free_mib"]), ("44", "599", "506"))
        self.assertEqual(legacy["split_flex_bytes"], "")
        self.assertIn("Largest failed VKD3D request  640 MiB at second 1", run.stderr)
        self.assertIn("oom_reports=1", run.stderr)
        self.assertIn("gpu_stalls=0", run.stderr)

    def test_vulkan_wait_deltas(self):
        self.log.write_text(
            "REC seq=1 t=1.0 WINESERVER radv/ps5: latency acquire_us=9 sync_us=100 present_calls=3 idle_submits=4\n"
            "REC seq=2 t=2.1 WINESERVER radv/ps5: latency acquire_us=11 sync_us=120 present_calls=6 idle_submits=10\n"
            "REC seq=3 t=2.9 WINESERVER radv/ps5: latency acquire_us=19 sync_us=0 present_calls=11 idle_submits=15\n"
            "REC seq=4 t=3.1 WINESERVER radv/ps5: latency acquire_us=0 sync_us=77 present_calls=1 idle_submits=0\n",
            encoding="ascii")
        result = self.run_cli(self.log, "--csv", "-")
        sample, reset = csv.DictReader(io.StringIO(result.stdout))
        self.assertEqual(sample["latency_present_calls_delta"], "8")
        self.assertEqual(sample["latency_acquire_us_delta"], "10")
        self.assertEqual(sample["latency_sync_us_delta"], "20")
        self.assertEqual(sample["latency_idle_submits_delta"], "11")
        self.assertEqual(reset["latency_present_calls_delta"], "")
        self.assertEqual(reset["latency_sync_us_delta"], "77")
        self.assertIn("sync_us=97", result.stderr)
        self.assertIn("gpu_stalls=0", result.stderr)

    def test_vulkan_sampled_commands(self):
        def mix(seq, direct, indexed, sets):
            return (f"REC seq={seq} t={seq} WINE PC5 Vulkan mix direct={direct} indexed={indexed} "
                    f"indirect=0 dispatch=1 pipeline=8 sets={sets} vertex=0 index=0 push=4 viewport=0 scissor=0\n")

        def payload(seq, indices):
            return (f"REC seq={seq} t={seq} WINE PC5 Vulkan payload instances=2 vertices=3 indices={indices} "
                    "push_bytes=4 set_count=5 repeat_pipeline=0 repeat_index=1 ends=2 barriers=3 other=4\n")

        self.log.write_text(
            mix(1, 1, 5, 3) + payload(2, 12) + mix(3, 2, 8, 9) + payload(4, 2**33 + 12)
            + "REC seq=5 t=5 WINE PC5 Vulkan draw batch enabled capacity=48\n"
            + mix(6, 70, 80, 90) + payload(7, 2**35) + mix(8, 71, 80, 94)
            + mix(9, 72, 0, 96) + "REC seq=10 t=10 WINE PC5 Vulkan mix direct=900\n",
            encoding="ascii")
        result = self.run_cli(self.log, "--csv", "-")
        rows = list(csv.DictReader(io.StringIO(result.stdout)))
        self.assertEqual([r["mix_indexed_delta"] for r in rows if r["mix_interval_ms"]], ["3", "0"])
        self.assertEqual([r["payload_indices_delta"] for r in rows if r["payload_interval_ms"]], [str(2**33)])
        self.assertIn("records=15  draws=5  state_per_draw=2.000", result.stderr)

    def test_vulkan_draw_batches(self):
        self.log.write_text(
            "REC seq=1 t=1.0 WINE PC5 Vulkan draw batch enabled capacity=16\n"
            "REC seq=2 t=8.1 WINE PC5 Vulkan draw batch calls=10 records=120\n"
            "REC seq=3 t=9.1 WINE PC5 Vulkan draw batch calls=15\n"
            "REC seq=4 t=9.3 WINE PC5 Vulkan draw batch calls=-1 records=600\n"
            "REC seq=5 t=10.2 WINE PC5 Vulkan draw batch calls=30 records=360\n"
            "REC seq=6 t=10.7 WINE PC5 Vulkan draw batch calls=40 records=510\n"
            "REC seq=7 t=11.2 WINE PC5 Vulkan draw batch calls=39 records=520\n"
            "REC seq=8 t=11.4 WINE PC5 Vulkan draw batch calls=50 records=500\n"
            "REC seq=9 t=11.5 " + HUD + "fps=32\n"
            "REC seq=10 t=11.6 WINE PC5 Vulkan draw batch enabled capacity=16\n"
            "REC seq=11 t=12.1 WINE PC5 Vulkan draw batch calls=60 records=700\n"
            "REC seq=12 t=13.1 WINE PC5 Vulkan draw batch calls=70 records=800\n",
            encoding="ascii")
        result = self.run_cli(self.log, "--csv", "-")
        sample, reset, after = csv.DictReader(io.StringIO(result.stdout))
        self.assertEqual(sample["second"], "2")
        self.assertEqual(sample["batch_calls_delta"], "30")
        self.assertEqual(sample["batch_records_delta"], "390")
        self.assertEqual(float(sample["batch_interval_ms"]), 2600)
        for key in ("batch_calls_delta", "batch_records_delta", "batch_interval_ms"):
            self.assertEqual(reset[key], "")
        self.assertEqual(after["batch_calls_delta"], "10")
        self.assertEqual(after["batch_records_delta"], "100")
        self.assertEqual(float(after["batch_interval_ms"]), 1000)
        self.assertIn("calls=40  records=490  records_per_call=12.25", result.stderr)
        self.assertIn("gpu_stalls=0", result.stderr)

    def test_vulkan_sampled_replay(self):
        self.log.write_text(
            "REC seq=1 t=1 WINE PC5 Vulkan replay samples=10 ticks=100 frequency=10000000 commands=100 tails=2\n"
            "REC seq=2 t=2 WINE PC5 Vulkan replay samples=11 ticks=120 frequency=0 commands=110 tails=2\n"
            "REC seq=3 t=2.1 WINE PC5 Vulkan replay samples=12 ticks=120 frequency=10000000 commands=120 tails=3\n"
            "REC seq=4 t=2.5 WINE PC5 Vulkan replay samples=15 ticks=300 frequency=10000000 commands=160 tails=4\n"
            "REC seq=5 t=3 WINE PC5 Vulkan replay samples=16 ticks=10 frequency=10000000 commands=170 tails=4\n"
            "REC seq=6 t=4 WINE PC5 Vulkan replay samples=18 ticks=60 frequency=1000000 commands=190 tails=6\n"
            "REC seq=7 t=4.2 WINE PC5 Vulkan draw batch enabled capacity=48\n"
            "REC seq=8 t=5 WINE PC5 Vulkan replay samples=19 ticks=70 frequency=1000000 commands=200 tails=7\n"
            "REC seq=9 t=5.1 WINE PC5 Vulkan replay samples=20 ticks=74 frequency=1000000 tails=8\n"
            "REC seq=10 t=6 WINE PC5 Vulkan replay samples=22 ticks=76 frequency=1000000 commands=230 tails=8\n",
            encoding="ascii")
        result = self.run_cli(self.log, "--csv", "-")
        first, last = csv.DictReader(io.StringIO(result.stdout))
        self.assertEqual(first["replay_samples_delta"], "5")
        self.assertEqual(first["replay_commands_delta"], "60")
        self.assertEqual(first["replay_tails_delta"], "2")
        self.assertEqual(float(first["replay_us_delta"]), 20)
        self.assertEqual(float(first["replay_mean_us"]), 4)
        self.assertEqual(float(first["replay_tail_fraction"]), 0.4)
        self.assertEqual(float(first["replay_interval_ms"]), 1500)
        self.assertEqual(float(last["replay_mean_us"]), 2)
        self.assertEqual(float(last["replay_tail_fraction"]), 0.333333)
        self.assertIn("samples=8  commands=90  mean_us=3.250  tail_fraction=0.3750", result.stderr)
        self.assertIn("gpu_stalls=0", result.stderr)

    def test_wine_waits_by_kind(self):
        self.log.write_text(
            "REC seq=1 t=1.1 WINESERVER PC5 Wine waits kind=alert calls=100 samples=4 elapsed_us=80\n"
            "REC seq=2 t=1.2 WINESERVER PC5 Wine waits kind=wake calls=77 samples=3 elapsed_us=36\n"
            "REC seq=3 t=1.3 WINESERVER PC5 Wine waits kind=coalesced calls=9 samples=0 elapsed_us=0\n"
            "REC seq=4 t=2.0 WINESERVER PC5 Wine waits kind=PrivateMarker calls=10 samples=1 elapsed_us=4\n"
            "REC seq=5 t=2.1 WINESERVER PC5 Wine waits kind=alert calls=500 samples=-1 elapsed_us=20\n"
            "REC seq=6 t=2.2 WINESERVER PC5 Wine waits kind=wake calls=999 samples=50\n"
            "REC seq=7 t=2.3 WINESERVER PC5 Wine waits kind=alert calls=18446744073709551616 samples=9 elapsed_us=80\n"
            "REC seq=8 t=6.1 WINESERVER PC5 Wine waits kind=alert calls=180 samples=6 elapsed_us=110\n"
            "REC seq=9 t=6.2 WINESERVER PC5 Wine waits kind=wake calls=77 samples=4 elapsed_us=40\n"
            "REC seq=10 t=6.3 WINESERVER PC5 Wine waits kind=coalesced calls=10 samples=0 elapsed_us=0\n"
            "REC seq=11 t=6.6 WINESERVER PC5 Wine waits kind=alert calls=210 samples=7 elapsed_us=170\n"
            "REC seq=12 t=7.1 WINESERVER PC5 Wine waits kind=alert calls=220 samples=8 elapsed_us=180\n",
            encoding="ascii")
        result = self.run_cli(self.log, "--csv", "-")
        first, second = csv.DictReader(io.StringIO(result.stdout))
        self.assertEqual(first["wait_alert_calls_delta"], "110")
        self.assertEqual(first["wait_alert_samples_delta"], "3")
        self.assertEqual(first["wait_alert_elapsed_us_delta"], "90")
        self.assertEqual(float(first["wait_alert_interval_ms"]), 5500)
        self.assertEqual(float(first["wait_alert_mean_us"]), 30)
        self.assertEqual(float(first["wait_alert_calls_per_s"]), 20)
        self.assertEqual(float(first["wait_wake_mean_us"]), 4)
        self.assertEqual(first["wait_wake_calls_delta"], "0")
        self.assertEqual(first["wait_coalesced_calls_delta"], "1")
        self.assertEqual(first["wait_coalesced_mean_us"], "")
        self.assertEqual(second["wait_wake_mean_us"], "")
        self.assertIn("kind=alert  calls=120  calls_per_s=20.00  samples=4  mean_us=25.000", result.stderr)
        self.assertIn("kind=coalesced  calls=1  calls_per_s=0.20  samples=0  mean_us=n/a", result.stderr)
        self.assertIn("gpu_stalls=0", result.stderr)

    def test_wine_wait_resets(self):
        self.log.write_text(
            "REC seq=1 t=1 WINESERVER PC5 Wine waits kind=single calls=12 samples=2 elapsed_us=99\n"
            "REC seq=2 t=2 WINESERVER PC5 Wine waits kind=single calls=14 samples=3 elapsed_us=10\n"
            "REC seq=3 t=3 WINESERVER PC5 Wine waits kind=single calls=20 samples=1 elapsed_us=20\n"
            "REC seq=4 t=4 WINESERVER PC5 Wine waits kind=single calls=10 samples=2 elapsed_us=21\n"
            "REC seq=5 t=4 WINESERVER PC5 Wine waits kind=single calls=12 samples=3 elapsed_us=22\n"
            "REC seq=6 t=5 PC5 game direct_system_calls=0\n"
            "REC seq=7 t=6 WINESERVER PC5 Wine waits kind=single calls=99 samples=4 elapsed_us=33\n"
            "REC seq=8 t=7 WINESERVER PC5 Wine waits kind=single calls=100 samples=5 elapsed_us=35\n",
            encoding="ascii")
        result = self.run_cli(self.log, "--csv", "-")
        row, = csv.DictReader(io.StringIO(result.stdout))
        self.assertEqual(row["wait_single_calls_delta"], "1")
        self.assertEqual(float(row["wait_single_mean_us"]), 2)
        self.assertEqual(float(row["wait_single_interval_ms"]), 1000)

    def test_exact_flips_rotated_and_global_tail(self):
        first = flip_report(1, 10, [16666] * 51)
        second = flip_report(2, 20, [25000] * 44 + [33000, 33001, 40000, 50000, 60000, 100000])
        archive = self.folder / "game.zip"
        with zipfile.ZipFile(archive, "w") as z:
            z.writestr("session-1.start.log", "".join(first + second[:3]))
            z.writestr("session-1.log", "".join(second[2:]))
        run = self.run_cli(archive, "--csv", "-")
        a, b = csv.DictReader(io.StringIO(run.stdout))
        self.assertEqual(a["flip_samples"], "51")
        self.assertEqual(b["flip_samples"], "50")
        self.assertEqual(b["flip_p95_us"], "50000")
        self.assertEqual(b["flip_low1_fps"], "10.0")
        self.assertIn("samples=101  p50_us=16666  p95_us=33000  p99_us=60000", run.stderr)
        self.assertIn("1% low=12.5 FPS  over25=6  over33=5  over50=2", run.stderr)

    def test_exact_flips_reject_missing_duplicate_overflow_and_wrong_hud(self):
        reports = [flip_report(i, i * 20, [17000] * 21) for i in range(1, 9)]
        del reports[0][2]
        reports[1].append(reports[1][-1])
        reports[2][0] = reports[2][0].replace("flip_lost=0", "flip_lost=1")
        reports[3][2] = reports[3][2].replace("hud=4", "hud=99")
        reports[4][3] = reports[4][3].replace("17000", "18446744073709551616")
        reports[5][0] = reports[5][0].rstrip() + " over33=1\n"
        reports[6][2] = reports[6][2].replace("first=10", "first=11")
        self.log.write_text("".join(line for rows in reports for line in rows), encoding="ascii")
        run = self.run_cli(self.log, "--csv", "-")
        rows = list(csv.DictReader(io.StringIO(run.stdout)))
        self.assertEqual([r["flip_samples"] for r in rows], [""] * 7 + ["21"])
        self.assertEqual(rows[2]["flip_lost"], "1")
        self.assertIn("Complete flip intervals  samples=21", run.stderr)

    def test_dense_wait_chains_require_complete_window_and_matching_lifetime(self):
        version = ("radv/ps5: agc_sample batches=1 parts=1 words=40 flush_ns=200 "
                   "submit_ns=300 suspend_ns=100 invalid=0")

        def path(seq, thread, left, right, size=0):
            return (f"radv/ps5: cpu_path seq={seq} size={size} observed={left * 1000} begin={right * 1000} "
                    f"ready={right * 1000} entry={right * 1000} observer={thread} recorder={thread} "
                    f"finalizer=7 submitter=7 cpu0=100 cpu1=100100")

        def wait(first, last, signal, kind=2, thread=4242001, tid=40):
            return (f"PC5 Wine wait_path thread={thread} tid={tid} kind={kind} start={first} end={last} "
                    f"signal={signal} sender=1234567")

        a = path(1, 4242001, 10085000, 10090000)
        b = wait(10084000, 10087000, 10086990)
        lines = [a, a, b, b, wait(10086500, 10088500, 0, kind=3), wait(10087500, 10089500, 10089470),
                 wait(10088100, 10088200, 10088210), wait(10088200, 10089900, 10088100),
                 path(2, 4242001, 10084999, 10088000), path(3, 4242001, 10091000, 10100000),
                 path(4, 4242001, 9085000, 10087000), path(5, 4242001, 10092000, 10093000, size=1),
                 path(6, 77, 10094000, 10096000), wait(10094100, 10094400, 10094300, thread=77),
                 wait(10094410, 10094700, 10094600, thread=77, tid=44),
                 wait(10088000, 13000000, 10088100)]

        def analyze(events):
            self.log.write_text("".join(f"REC seq={i} t=11 WINESERVER {line}\n"
                                        for i, line in enumerate(events)), encoding="ascii")
            return self.run_cli(self.log).stdout

        self.assertNotIn("Dense waits", analyze(lines))
        report = analyze([version] + lines)
        self.assertEqual(report.count("Dense waits"), 2)
        self.assertIn("recorder=1 size=0 windows=1 prefix_ns=5000000 wait_union_ns=4900000 "
                      "multi_signal_windows=1 cpu_min_ns=100000 cpu_max_ns=100000 signals=2 "
                      "signal_to_return_median_us=20.0 signal_to_return_p95_us=30", report)
        self.assertIn("recorder=1 size=1 windows=1 prefix_ns=1000000 wait_union_ns=0", report)
        self.assertNotIn("1234567", report)

    def test_recorder_runtime_bounds_with_different_gpu_observer(self):
        from runpy import run_path
        summarize = run_path(str(TOOL))["path_summary"]
        window = dict(seq=1, size=0, observer=7, recorder=21, finalizer=21, submitter=21,
                      observed=1000000, begin=7000000, ready=7010000, entry=7020000,
                      cpu0=900000000, cpu1=10000000)
        wait = dict(thread=21, tid=44, kind=2, signal=0, sender=0, start=500, end=3000,
                    cpu0=8000000, cpu1=8100000)

        def bounds(*events, **update):
            records = [(8000000, b"radv/ps5: cpu_path", dict(window, **update))]
            records.extend((8000000, b"PC5 Wine wait_path", event) for event in events)
            rows, _, _ = summarize(records)
            return rows[0]["recorder_cpu_min"], rows[0]["recorder_cpu_max"]

        self.assertEqual(bounds(wait, wait), (1900000, 2000000))
        self.assertEqual(bounds(dict(wait, start=1500)), (2000000, 2500000))
        self.assertEqual(bounds(dict(wait, thread=7)), (0, 6000000))
        self.assertEqual(bounds(wait, dict(wait, tid=88)), (0, 6000000))
        self.assertEqual(bounds(dict(wait, cpu0=8300000)), (0, 6000000))
        self.assertEqual(bounds(dict(wait, cpu0=0, cpu1=0)), (0, 6000000))
        self.assertEqual(bounds(wait, cpu1=(1 << 64) - 1), (0, 6000000))
        self.assertEqual(bounds(wait, observer=21, cpu0=8100000), (1900000, 1900000))
        self.assertEqual(bounds(wait, observer=21, cpu0=11000000), (0, 6000000))
        self.assertEqual(bounds(dict(wait, start=1000, end=7000, cpu1=10000000)), (2000000, 2000000))
        self.assertEqual(bounds({k: v for k, v in wait.items() if not k.startswith("cpu")}), (0, 6000000))

    def test_path_union_native_identity_and_clock_domain(self):
        self.log.write_text(
            "REC seq=1 t=11 WINESERVER radv/ps5: cpu_path seq=9 size=0 observed=10000000000 "
            "begin=10006000000 ready=10006010000 entry=10006012000 observer=4242001 "
            "recorder=4242001 finalizer=20 submitter=30 cpu0=500 cpu1=1000500\n"
            "REC seq=2 t=11.1 WINESERVER radv/ps5: cpu_path seq=10 size=0 observed=10100000000 "
            "begin=10101000000 ready=10101010000 entry=10101012000 observer=9 "
            "recorder=4242001 finalizer=20 submitter=30 cpu0=500 cpu1=510\n"
            "REC seq=3 t=13 WINESERVER PC5 Wine wait_path thread=4242001 tid=4 kind=2 "
            "start=9999000 end=10003000 signal=10002000 sender=8\n"
            "REC seq=4 t=13 WINESERVER PC5 Wine wait_path thread=4242001 tid=4 kind=3 "
            "start=10002000 end=10005000 signal=0 sender=0 cpu1=600500\n"
            "REC seq=5 t=13 WINESERVER PC5 Wine wait_path thread=7 tid=260 kind=2 "
            "start=10000000 end=10006000 signal=10005000 sender=4\n"
            "REC seq=6 t=13 WINESERVER PC5 Wine path_lost count=2\n"
            "REC seq=7 t=13 WINESERVER PC5 Wine wait_path thread=4242001 tid=4 kind=3 "
            "start=99990000000 end=99990100000 signal=0 sender=0\n", encoding="utf-8")
        report = self.run_cli(self.log).stdout
        self.assertIn("Sampled paths 2 lost=2 rejected=1", report)
        self.assertIn("prefix_us=7000 cpu_samples=1 cpu_window_us=6000 cpu_us=1000", report)
        self.assertIn("Recorder runtime bounds  recorder=1 size=0 constrained=1/2 ", report)
        self.assertIn("recorder_off_cpu_min_ns=5000000 unresolved_ns=1000000", report)
        self.assertIn("sampled_wait_union_us=5000", report)
        self.assertIn("alert_us=3000 server_us=3000 signals=1", report)
        self.assertIn("return_samples=1 return_to_begin_us=1000 return_cpu_us=400 return_off_cpu_us=600", report)

    def test_recorder_deltas_use_path_ordinals_and_independent_shares(self):
        # The first cumulative report belongs to the second path recorder.
        self.log.write_text(
            "REC seq=1 t=10 radv/ps5: recorder thread=9876543 count=500 words=800 wall_us=90 cpu_us=30 invalid=1\n"
            "REC seq=2 t=10 WINESERVER radv/ps5: recorder thread=4242001 count=40 words=10 wall_us=6 cpu_us=1 invalid=0\n"
            "REC seq=3 t=11 radv/ps5: cpu_path seq=9 size=0 observed=10000000000 begin=10006000000 "
            "ready=10006010000 entry=10006012000 observer=9 recorder=4242001 finalizer=20 submitter=30 cpu0=1 cpu1=2\n"
            "REC seq=4 t=11 radv/ps5: recorder thread=9876543 count=501 words=860 wall_us=110 cpu_us=35 invalid=2\n"
            "REC seq=5 t=11 radv/ps5: recorder thread=4242001 count=43 words=50 wall_us=36 cpu_us=21 invalid=0\n",
            encoding="utf-8")
        result = self.run_cli(self.log, "--csv", "-")
        self.assertIn("recorder=1 size=0 samples=1 prefix_us=6000", result.stderr)
        self.assertIn("Vulkan recording threads=2 resets=0 rejected=0 count=4 words=100 wall_us=50 cpu_us=25 invalid=1",
                      result.stderr)
        self.assertIn("Vulkan recorder=1 count=3 words=40 wall_us=30 cpu_us=20 invalid=0 "
                      "count_share=75.00% words_share=40.00% wall_share=60.00% cpu_share=80.00%", result.stderr)
        self.assertIn("Vulkan recorder=2 count=1 words=60 wall_us=20 cpu_us=5 invalid=1", result.stderr)
        self.assertNotIn("9876543", result.stdout + result.stderr)

    def test_recorder_reasons_and_valid_rounding(self):
        self.log.write_text(
            "REC seq=1 t=10 radv/ps5: recorder thread=4242001 count=7 words=80 wall_us=50 cpu_us=9 "
            "invalid=4 moved=1 bad_wall=1 bad_cpu=1 overrun=1 rounded=2\n"
            "REC seq=2 t=11 radv/ps5: recorder thread=4242001 count=10 words=140 wall_us=80 cpu_us=39 "
            "invalid=14 moved=2 bad_wall=3 bad_cpu=4 overrun=5 rounded=5\n",
            encoding="utf-8")
        report = self.run_cli(self.log).stdout
        delta = "count=3 words=60 wall_us=30 cpu_us=30 invalid=10 moved=1 bad_wall=2 bad_cpu=3 overrun=4 rounded=3"
        self.assertIn("Vulkan recording threads=1 resets=0 rejected=0 " + delta, report)
        self.assertIn("Vulkan recorder=1 " + delta + " count_share=100.00%", report)

    def test_recorder_details_reset_partial_corruption_and_legacy_transition(self):
        tag = "radv/ps5: recorder thread=4242001 "
        samples = [
            "count=2 words=5 wall_us=5 cpu_us=2 invalid=1",
            "count=3 words=10 wall_us=8 cpu_us=3 invalid=3 moved=2 bad_wall=1 bad_cpu=0 overrun=0 rounded=1",
            "count=4 words=15 wall_us=12 cpu_us=5 invalid=3 moved=2 bad_wall=1 bad_cpu=0 overrun=0",
            "count=4 words=15 wall_us=12 cpu_us=5 invalid=3 moved=2 bad_wall=1 bad_cpu=0 overrun=1 rounded=2",
            "count=5 words=20 wall_us=15 cpu_us=7 invalid=4 moved=3 bad_wall=1 bad_cpu=0 overrun=0 rounded=3",
            # Only moved decreased. This establishes a new baseline for all fields.
            "count=8 words=27 wall_us=18 cpu_us=9 invalid=5 moved=1 bad_wall=2 bad_cpu=1 overrun=1 rounded=3",
            "count=9 words=32 wall_us=20 cpu_us=10 invalid=6 moved=1 bad_wall=2 bad_cpu=2 overrun=1 rounded=4",
        ]
        self.log.write_text("".join(f"REC seq={i} t={10+i} {tag}{line}\n" for i, line in enumerate(samples)),
                            encoding="utf-8")
        report = self.run_cli(self.log).stdout
        self.assertIn("threads=1 resets=1 rejected=2 count=4 words=20 wall_us=12 cpu_us=6 invalid=4 "
                      "moved=1 bad_wall=0 bad_cpu=1 overrun=0 rounded=3 detailed_count=3 detailed_invalid=2", report)

    def test_recorder_reset_duplicates_and_incomplete_snapshots(self):
        tag = "radv/ps5: recorder thread=4242001 "
        samples = [(10, "count=2 words=80 wall_us=50 cpu_us=0 invalid=1"),
                   (11, "count=4 words=90 wall_us=70 cpu_us=0 invalid=3"),
                   (11, "count=4 words=90 wall_us=70 cpu_us=0 invalid=3"),
                   (12, "count=4 words=90 wall_us=70 cpu_us=0 invalid=3"),
                   (13, "count=8 words=500 wall_us=600 cpu_us=0"),
                   (14, "count=5 words=10 wall_us=80 cpu_us=0 invalid=4"),
                   (15, "count=6 words=20 wall_us=90 cpu_us=0 invalid=5")]
        self.log.write_text("".join(f"REC seq={i} t={t} {tag}{line}\n" for i, (t, line) in enumerate(samples)),
                            encoding="utf-8")
        report = self.run_cli(self.log).stdout
        self.assertIn("Vulkan recording threads=1 resets=1 rejected=1 count=3 words=20 wall_us=30 cpu_us=0 invalid=3",
                      report)
        self.assertIn("cpu_share=n/a", report)
        self.assertNotIn("Sampled paths", report)

    def test_pager_path_overlap_and_privacy(self):
        cpu = ("WINESERVER radv/ps5: cpu_path seq=10 size=0 observed=10000000000 "
               "begin=10006000000 ready=10006010000 entry=10006012000 observer=9 "
               "recorder=4242001 finalizer=20 submitter=30 cpu0=500 cpu1=510")
        owner = ("PC5 pager_path thread=4242001 tid=1234567 request=9999000000 acquired=10001000000 "
                 "read_start=10001500000 read_end=10003500000 resume=10004000000 finish=10004300000 kind=1")
        locked = ("PC5 pager_path thread=4242001 tid=1234567 request=10002000000 acquired=10002200000 "
                  "read_start=10002500000 read_end=10004000000 resume=10004000000 finish=10004100000 kind=3")
        joined = ("PC5 pager_path thread=4242001 tid=1234567 request=10004300000 acquired=10004500000 "
                  "read_start=10004500000 read_end=10005500000 resume=10007000000 finish=10008000000 kind=2")
        hit = ("PC5 pager_path thread=4242001 tid=1234567 request=10004000000 acquired=10004200000 "
               "read_start=0 read_end=0 resume=0 finish=10004300000 kind=4")
        wait = ("PC5 Wine wait_path thread=4242001 tid=1234567 kind=2 start=10000500 end=10002000 "
                "signal=10001500 sender=8")
        lines = [cpu, owner, owner, locked, joined, hit, wait, owner.replace("4242001", "19"),
                 hit.replace("10004000000", "10006000000").replace("10004200000", "10006200000")
                 .replace("10004300000", "10006300000")]
        self.log.write_text("".join(f"REC seq={i} t=11 {line}\n" for i, line in enumerate(lines)), encoding="utf-8")
        result = self.run_cli(self.log, "--csv", "-")
        self.assertIn("pager_samples=4 pager_owner=1 pager_joined=1 pager_locked=1 pager_hit=1", result.stderr)
        self.assertIn("pager_vm_wait_us=1600 pager_read_us=2500 pager_join_us=1000 pager_reacquire_us=1000",
                      result.stderr)
        # Clipped union [0,1), [1.5,4.2), [4.3,6) ms. The Wine wait bridges the first gap.
        self.assertIn("pager_union_us=5400 pager_with_wait_union_us=5900", result.stderr)
        for token in ("1234567", "10001500000", "9999000000"):
            self.assertNotIn(token, result.stdout + result.stderr)

    def test_pager_path_invalid_and_reused_tid(self):
        cpu = ("radv/ps5: cpu_path seq=9 size=1 observed=10000000000 begin=10006000000 "
               "ready=10006010000 entry=10006012000 observer=9 recorder=42 finalizer=20 submitter=30 cpu0=1 cpu1=2")
        fault = ("PC5 pager_path thread=42 tid=4 request=10001000000 acquired=10002000000 "
                 "read_start=10002500000 read_end=10004000000 resume=10004500000 finish=10005000000 kind=1")
        wait = "PC5 Wine wait_path thread=42 tid=8 kind=2 start=10000500 end=10002000 signal=10001500 sender=4"
        lines = [cpu, fault, wait, fault.replace("read_start=10002500000", "read_start=0"),
                 fault.replace("read_end=10004000000", "read_end=10006000000"),
                 fault.replace("finish=10005000000", "finish=11005000000"),
                 fault.replace("kind=1", "kind=9"), fault.replace("resume=10004500000", ""),
                 fault.replace("request=10001000000", "request=1")]
        self.log.write_text("".join(f"REC seq={i} t=11 {line}\n" for i, line in enumerate(lines)), encoding="utf-8")
        report = self.run_cli(self.log).stdout
        self.assertIn("Sampled paths 1 lost=0 rejected=7", report)
        self.assertIn("pager_samples=0", report)
        self.assertIn("sampled_wait_union_us=0", report)

    def test_gpu_prefix_count_optional_and_partial_coverage(self):
        lines = []
        for n in range(1, 5):
            burst = gpu_report(n, 20 * n, n)
            if n > 1:
                for size in range(3):
                    if n == 4 and size == 1:
                        continue
                    index = 4 * size + 3
                    burst[index] = burst[index].rstrip() + f" prefix_count={n * (1 + size)}\n"
            lines.extend(burst)
        self.log.write_text("".join(lines), encoding="ascii")
        run = self.run_cli(self.log, "--csv", "-")
        legacy, valid, partial = csv.DictReader(io.StringIO(run.stdout))
        self.assertEqual([r["gpu_prefix_count_delta"] for r in (legacy, valid, partial)], ["", "6", ""])
        self.assertEqual(valid["gpu_prefix_2_count_delta"], "3")
        self.assertEqual(partial["gpu_record_before_begin_us_delta"], "180")
        self.assertNotIn("prefix_count=", run.stderr)
        self.log.write_text("".join(lines[12:36]), encoding="ascii")
        self.assertIn("prefix_count=6", self.run_cli(self.log).stdout)

    def test_gpu_report_rotation_and_overlapping_intervals(self):
        first = gpu_report("1.50", 10, 1)
        second = gpu_report("2.10", 30, 2)
        third = gpu_report("2.50", 50, 4)
        archive = self.folder / "game.zip"
        with zipfile.ZipFile(archive, "w") as z:
            z.writestr("session-2.log", "".join(second[7:] + third))
            z.writestr("session-2.start.log", "".join(first + second[:3]))
            z.writestr("session-2.previous.log", "".join(second[2:9]))
        run = self.run_cli(archive, "--csv", "-")
        row, = csv.DictReader(io.StringIO(run.stdout))
        self.assertEqual(row["gpu_intervals"], "2")
        self.assertEqual(float(row["gpu_interval_ms"]), 1000)
        self.assertEqual(row["gpu_span_busy_us_delta"], "1620")
        self.assertEqual(row["gpu_span_0_retired_delta"], "3")
        self.assertEqual(row["gpu_feed_1_unknown_us_delta"], "6")
        self.assertEqual(row["gpu_record_2_before_begin_us_delta"], "270")
        self.assertEqual(row["gpu_prefix_1_cpu_max_us_delta"], "150")
        self.assertIn("gpu_prefix size=all  earlier_us=270  incomplete_us=54  cpu_bounds_us=180..450", run.stderr)
        self.assertIn("gpu_record size=all  before_begin_us=540", run.stderr)

    def test_gpu_report_gaps_resets_and_restart(self):
        partial = gpu_report(2, 30, 2)
        del partial[5]
        reset = gpu_report(5, 90, 5)
        reset[8] = reset[8].replace("words=1500", "words=1")
        lines = (gpu_report(1, 10, 1) + partial + gpu_report(3, 50, 3) + gpu_report(4, 70, 4)
                 + reset + gpu_report(7, 110, 7) + gpu_report(8, 130, 8)
                 + ["REC seq=145 t=8.5 PC5 game direct_system_calls=1\n"] + gpu_report(9, 150, 9)
                 + gpu_report(10, 1, 10) + gpu_report(11, 21, 11))
        self.log.write_text("".join(lines), encoding="ascii")
        run = self.run_cli(self.log, "--csv", "-")
        rows = list(csv.DictReader(io.StringIO(run.stdout)))
        self.assertEqual([row["second"] for row in rows], ["3", "7", "10"])
        self.assertTrue(all(row["gpu_span_retired_delta"] == "6" for row in rows))
        self.assertIn("intervals=3  elapsed_ms=3000", run.stderr)

    def test_gpu_report_invalid_delta_between_valid_snapshots(self):
        changed = gpu_report(2, 30, 2)
        # Both endpoints have ordered bounds, yet the lower bound grew
        # by 10 us while the upper bound grew by only 2 us.
        changed[3] = changed[3].replace("cpu_max_us=50", "cpu_max_us=27")
        self.log.write_text("".join(gpu_report(1, 10, 1) + changed + gpu_report(3, 50, 3)
                                    + gpu_report(4, 70, 4)), encoding="ascii")
        run = self.run_cli(self.log, "--csv", "-")
        row, = csv.DictReader(io.StringIO(run.stdout))
        self.assertEqual(row["second"], "3")
        self.assertEqual(row["gpu_record_before_begin_us_delta"], "180")

    def test_gpu_report_corrupt_or_inconsistent_burst(self):
        for old, new in (("cpu_max_us=50", "cpu_max_us=61"), ("earlier_us=30", "earlier_us=58"),
                         ("cpu_min_us=20", "cpu_min_us=51"), ("before_ready_us=72", "before_ready_us=2"),
                         ("words=200", "words=-1"), ("barriers=2", "barriers=18446744073709551616"),
                         ("gpu_prefix size=1", "gpu_prefix size=3"), ("same_us=4 ", ""),
                         ("seq=40 t=2", "seq=40 t=2.7")):
            with self.subTest(new=new):
                bad = "".join(gpu_report(2, 30, 2)).replace(old, new, 1)
                self.log.write_text("".join(gpu_report(1, 10, 1)) + bad +
                                    "".join(gpu_report(3, 50, 3) + gpu_report(4, 70, 4)), encoding="ascii")
                run = self.run_cli(self.log, "--csv", "-")
                row, = csv.DictReader(io.StringIO(run.stdout))
                self.assertEqual(row["second"], "3")
                self.assertEqual(row["gpu_span_retired_delta"], "6")

    def test_agc_sample_complete_batches_and_reset(self):
        def sample(seq, clock, batches, parts, words, flush, submit, suspend, invalid):
            return (f"REC seq={seq} t={clock} WINESERVER radv/ps5: agc_sample batches={batches} "
                    f"parts={parts} words={words} flush_ns={flush} submit_ns={submit} "
                    f"suspend_ns={suspend} invalid={invalid}\n")

        self.log.write_text(
            sample(1, 1, 5, 9, 110, 100, 200, 50, 2)
            + sample(2, 2, 7, 12, 410, 300, 800, 100, 3)
            + sample(3, 2.5, 8, 15, 460, 400, 1100, 125, 3)
            + sample(4, 3, 9, 16, 470, 500, 1300, 1, 4)  # Only suspend_ns reset.
            + sample(5, 4, 9, 16, 470, 500, 1300, 1, 6), encoding="ascii")
        run = self.run_cli(self.log, "--csv", "-")
        active, invalid = csv.DictReader(io.StringIO(run.stdout))
        self.assertEqual([active["second"], invalid["second"]], ["1", "3"])
        for name, value in {"batches": 3, "parts": 6, "words": 350, "flush_ns": 300, "submit_ns": 900,
                            "suspend_ns": 75, "invalid": 1}.items():
            self.assertEqual(int(active[f"agc_sample_{name}_delta"]), value)
        self.assertEqual(float(active["agc_sample_interval_ms"]), 1500)
        self.assertEqual(float(invalid["agc_sample_interval_ms"]), 1000)
        self.assertEqual(invalid["agc_sample_batches_delta"], "0")
        self.assertEqual(invalid["agc_sample_invalid_delta"], "2")
        self.assertIn("RADV AGC sampled complete batches  report_interval_ms=2500", run.stderr)
        self.assertIn("suspend_ns=75  invalid=3", run.stderr)
        self.assertIn("flush_ns=100.000  submit_ns=300.000  suspend_ns=25.000", run.stderr)

    def test_agc_sample_invalid_only_and_legacy(self):
        self.log.write_text(START + END, encoding="ascii")
        legacy = self.run_cli(self.log, "--csv", "-")
        self.assertNotIn("AGC sampled", legacy.stderr)
        for row in csv.DictReader(io.StringIO(legacy.stdout)):
            self.assertEqual(row["agc_sample_interval_ms"], "")
            self.assertEqual(row["agc_sample_batches_delta"], "")
        fields = "radv/ps5: agc_sample batches=0 parts=0 words=0 flush_ns=0 submit_ns=0 suspend_ns=0"
        self.log.write_text(f"REC seq=1 t=1 {fields} invalid=2\n"
                            f"REC seq=2 t=2 {fields} invalid=4\n", encoding="ascii")
        run = self.run_cli(self.log, "--csv", "-")
        self.assertIn("invalid=2", run.stderr)
        self.assertNotIn("AGC sampled mean", run.stderr)

    def test_handoff_bounds_and_reset(self):
        def sample(clock, count, wall, low, high, unknown):
            return (f"REC seq={clock} t={clock} WINESERVER radv/ps5: handoff idle_count={count} "
                    f"idle_wall_us={wall} cpu_min_us={low} cpu_max_us={high} unknown={unknown} "
                    f"busy_count={count} busy_wall_us={wall // 10}\n")

        self.log.write_text(
            sample(1, 3, 100, 70, 80, 0) + sample(2, 5, 300, 120, 230, 1)
            + sample(3, 1, 40, 10, 20, 0) + sample(4, 2, 140, 35, 95, 0), encoding="ascii")
        result = self.run_cli(self.log, "--csv", "-")
        first, second = csv.DictReader(io.StringIO(result.stdout))
        self.assertEqual(first["handoff_cpu_min_us_delta"], "50")
        self.assertEqual(second["handoff_cpu_max_us_delta"], "75")
        self.assertIn("incoming_cpu_share=25.00..75.00%  unknown=1", result.stderr)
        self.assertIn("Changed submitter  queue=busy  count=3  wall_us=30", result.stderr)

    def test_submit_cpu_intervals(self):
        self.log.write_text(
            "REC seq=1 t=1 WINESERVER radv/ps5: submit_cpu idle_count=5 idle_wall_us=80 idle_cpu_us=20 "
            "busy_count=7 busy_wall_us=12 busy_cpu_us=10 switches=1 invalid=0\n"
            "REC seq=2 t=2 WINESERVER radv/ps5: submit_cpu idle_count=6 idle_wall_us=180 idle_cpu_us=40 "
            "busy_count=8 busy_wall_us=13 busy_cpu_us=11 switches=3 invalid=1\n"
            "REC seq=3 t=2.5 WINESERVER radv/ps5: submit_cpu idle_count=7 idle_wall_us=190 idle_cpu_us=45 "
            "busy_count=9 busy_wall_us=14 busy_cpu_us=11 switches=4 invalid=2\n"
            "REC seq=4 t=3 WINESERVER radv/ps5: submit_cpu idle_count=9 idle_wall_us=280 idle_cpu_us=70 "
            "busy_count=11 busy_wall_us=18 busy_cpu_us=13 switches=6 invalid=3\n", encoding="ascii")
        result = self.run_cli(self.log, "--csv", "-")
        first, second = csv.DictReader(io.StringIO(result.stdout))
        self.assertEqual(first["submit_cpu_idle_count_delta"], "2")
        self.assertEqual(first["submit_cpu_idle_wall_us_delta"], "110")
        self.assertEqual(first["submit_cpu_busy_cpu_us_delta"], "1")
        self.assertEqual(float(first["submit_cpu_interval_ms"]), 1500)
        self.assertEqual(float(second["submit_cpu_interval_ms"]), 500)
        self.assertIn("Submit interval exclusions  switches=5  invalid=3", result.stderr)
        self.assertIn("queue=idle  count=4  wall_us=200  cpu_us=50  cpu_share=25.00%", result.stderr)
        self.assertIn("queue=busy  count=4  wall_us=6  cpu_us=3  cpu_share=50.00%", result.stderr)
        self.assertIn("gpu_stalls=0", result.stderr)

    def test_submit_cpu_reset_and_missing_fields(self):
        def sample(seq, clock, count, invalid):
            return (f"REC seq={seq} t={clock} WINESERVER radv/ps5: submit_cpu idle_count={count} "
                    f"idle_wall_us={count} idle_cpu_us={count} busy_count=0 busy_wall_us=0 "
                    f"busy_cpu_us=0 switches=0 {invalid}\n")

        self.log.write_text(
            sample(1, 1, 1, "invalid=1") + sample(2, 2, 2, "invalid=0") + sample(3, 2, 3, "invalid=0")
            + "REC seq=4 t=3 PC5 game direct_system_calls=1\n"
            + sample(5, 4, 4, "invalid=0") + sample(6, 5, 5, "") + sample(7, 6, 6, "invalid=-1")
            + sample(8, 7, 7, "invalid=0"), encoding="ascii")
        result = self.run_cli(self.log, "--csv", "-")
        row, = csv.DictReader(io.StringIO(result.stdout))
        self.assertEqual(row["submit_cpu_idle_count_delta"], "3")
        self.assertEqual(float(row["submit_cpu_interval_ms"]), 3000)
        self.assertIn("queue=busy  count=0  wall_us=0  cpu_us=0  cpu_share=n/a", result.stderr)

    def test_wine_wake_histogram(self):
        self.log.write_text(
            "REC seq=1 t=1 WINESERVER PC5 Wine wake_hist us0_10=10 us11_25=7 us26_100=4 us101_1000=1 us_gt1000=1\n"
            "REC seq=2 t=2 WINESERVER PC5 Wine wake_hist us0_10=20 us11_25=9 us26_100=6 us101_1000=3\n"
            "REC seq=3 t=3 WINESERVER PC5 Wine wake_hist us0_10=12 us11_25=-1 us26_100=9 us101_1000=4 us_gt1000=2\n"
            "REC seq=4 t=6 WINESERVER PC5 Wine wake_hist us0_10=30 us11_25=9 us26_100=7 us101_1000=1 us_gt1000=2\n"
            "REC seq=5 t=6.5 WINESERVER PC5 Wine wake_hist us0_10=31 us11_25=9 us26_100=8 us101_1000=1 us_gt1000=2\n"
            "REC seq=6 t=7 WINESERVER PC5 Wine wake_hist us0_10=33 us11_25=9 us26_100=8 us101_1000=1 us_gt1000=3\n",
            encoding="ascii")
        result = self.run_cli(self.log, "--csv", "-")
        first, second = csv.DictReader(io.StringIO(result.stdout))
        self.assertEqual(first["wake_hist_us0_10_delta"], "21")
        self.assertEqual(first["wake_hist_us101_1000_delta"], "0")
        self.assertEqual(first["wake_hist_us_gt1000_delta"], "1")
        self.assertEqual(float(first["wake_hist_interval_ms"]), 5500)
        self.assertEqual(float(second["wake_hist_interval_ms"]), 500)
        self.assertIn("Wine wake histogram  samples=31  us0_10=23  us11_25=2  us26_100=4  us101_1000=0  us_gt1000=2",
                      result.stderr)
        self.assertIn("gpu_stalls=0", result.stderr)

    def test_wine_wake_histogram_reset(self):
        self.log.write_text(
            "REC seq=1 t=1 WINESERVER PC5 Wine wake_hist us0_10=10 us11_25=7 us26_100=4 us101_1000=1 us_gt1000=1\n"
            "REC seq=2 t=2 WINESERVER PC5 Wine wake_hist us0_10=15 us11_25=9 us26_100=5 us101_1000=2 us_gt1000=0\n"
            "REC seq=3 t=2 WINESERVER PC5 Wine wake_hist us0_10=20 us11_25=9 us26_100=5 us101_1000=2 us_gt1000=1\n"
            "REC seq=4 t=3 PC5 game direct_system_calls=1\n"
            "REC seq=5 t=4 WINESERVER PC5 Wine wake_hist us0_10=25 us11_25=9 us26_100=5 us101_1000=2 us_gt1000=1\n"
            "REC seq=6 t=9 WINESERVER PC5 Wine wake_hist us0_10=26 us11_25=9 us26_100=5 us101_1000=2 us_gt1000=1\n",
            encoding="ascii")
        result = self.run_cli(self.log, "--csv", "-")
        row, = csv.DictReader(io.StringIO(result.stdout))
        self.assertEqual(row["wake_hist_us0_10_delta"], "1")
        self.assertEqual(float(row["wake_hist_interval_ms"]), 5000)
        self.assertIn("Wine wake histogram  samples=1 ", result.stderr)

    def test_wait_spin_and_idle_counters(self):
        self.log.write_text(
            "REC seq=1 t=1 WINESERVER PC5 Wine waits kind=spin_hit calls=0 samples=0 elapsed_us=0\n"
            "REC seq=2 t=1 WINESERVER PC5 Wine waits kind=spin_miss calls=9 samples=0 elapsed_us=0\n"
            "REC seq=3 t=2 WINESERVER PC5 Wine waits kind=spin_hit calls=7 samples=8 elapsed_us=40\n"
            "REC seq=4 t=6 WINESERVER PC5 Wine waits kind=spin_hit calls=10 samples=1 elapsed_us=4\n"
            "REC seq=5 t=6 WINESERVER PC5 Wine waits kind=spin_miss calls=9 samples=0 elapsed_us=0\n",
            encoding="ascii")
        result = self.run_cli(self.log, "--csv", "-")
        row, = csv.DictReader(io.StringIO(result.stdout))
        self.assertEqual(float(row["wait_spin_hit_calls_per_s"]), 2)
        self.assertEqual(float(row["wait_spin_hit_mean_us"]), 4)
        self.assertEqual(float(row["wait_spin_miss_calls_per_s"]), 0)
        self.assertEqual(row["wait_spin_miss_mean_us"], "")

    def test_recorded_rt_commands(self):
        self.log.write_text(
            "REC seq=1 t=1.1 WINESERVER radv/ps5: rt_recorded builds=2 structures=7 direct=0 indirect=1 indirect2=2\n"
            "REC seq=2 t=2.2 WINESERVER radv/ps5: rt_recorded builds=3 structures=10 direct=4 indirect=1 indirect2=8\n"
            "REC seq=3 t=3.3 WINESERVER radv/ps5: rt_recorded builds=0 structures=0 direct=0 indirect=0 indirect2=0\n"
            "REC seq=4 t=3.4 WINESERVER pw_pc5_hud: second fps=50\n", encoding="ascii")
        result = self.run_cli(self.log, "--csv", "-")
        rows = list(csv.DictReader(io.StringIO(result.stdout)))
        self.assertEqual(rows[-1]["rt_builds_delta"], "")
        self.assertEqual(rows[0]["rt_structures_delta"], "3")
        self.assertIn("builds=1  structures=3  direct=4  indirect=0  indirect2=6", result.stderr)
        self.assertIn("gpu_stalls=0", result.stderr)

    def test_shader_cache(self):
        self.log.write_text(
            "REC seq=1 t=901.8 WINESERVER radv/ps5: shader cache hits=4 misses=5 writes=6 failed=0\n"
            "REC seq=2 t=902.8 WINESERVER radv/ps5: shader cache hits=7 misses=6 writes=8 failed=1\n"
            "REC seq=3 t=903.8 WINESERVER radv/ps5: shader cache hits=0 misses=0 writes=0 failed=0\n",
            encoding="utf-8")
        output = self.folder / "shader.csv"
        report = self.run_cli(self.log, "--csv", output).stdout
        self.assertIn("hits=3  misses=1  writes=2  rejected_or_duplicate=1  read_hit_rate=75.0%", report)
        self.assertIn("gpu_stalls=0", report)
        rows = list(csv.DictReader(io.StringIO(output.read_text(encoding="utf-8"))))
        self.assertEqual([r["shader_hits_delta"] for r in rows if r["shader_hits_delta"]], ["3"])
        self.assertTrue(all(not r["shader_duplicates_delta"] for r in rows))

    def test_shader_duplicates(self):
        self.log.write_text(
            "REC seq=1 t=901.8 WINESERVER radv/ps5: shader cache hits=4 misses=5 writes=6 failed=0 duplicates=6\n"
            "REC seq=2 t=902.8 WINESERVER radv/ps5: shader cache hits=7 misses=6 writes=8 failed=1 duplicates=13\n",
            encoding="utf-8")
        output = self.folder / "shader.csv"
        report = self.run_cli(self.log, "--csv", output).stdout
        self.assertIn("writes=2  failed=1  duplicates=7  read_hit_rate=75.0%", report)
        rows = list(csv.DictReader(io.StringIO(output.read_text(encoding="utf-8"))))
        self.assertEqual([r["shader_duplicates_delta"] for r in rows if r["shader_duplicates_delta"]], ["7"])

    def test_full_trace(self):
        self.log.write_text(START + END, encoding="utf-8-sig")
        output = self.folder / "seconds.csv"
        text = self.run_cli(self.log, "--csv", output).stdout
        for fragment in ("p01=20", "median=40", "p95=60", "gpu=70%", "cpu=58%", "busiest_cpu=92%",
                         "p95_ms=55", "p99_ms=78.5", "245.678 ms at second 1", "over25=21", "over50=5",
                         "2500 ms", "2500.0 ms/s", "reads=8", "refaults=3", "fault_us=11000", "slow=2",
                         "Hint", "max_fence_us=107000", "gpu_stalls=1", "gpu_lost=1", "oom_reports=2",
                         "dmem_failures_delta=1"):
            self.assertIn(fragment, text)
        data = output.read_text(encoding="utf-8")
        self.assertNotIn(PRIVATE, data)
        self.assertNotIn("4242001", data)
        a, b = csv.DictReader(io.StringIO(data))
        self.assertEqual((a["second"], b["second"]), ("0", "1"))
        for name in ("cpu", "busiest_cpu", "cpu_ms_delta", "cache_reads_delta"):
            self.assertEqual(a[name], "")
        for name, expected in {"fps": 20, "cpu_ms_delta": 2500, "cpu_interval_ms": 1000, "cache_reads_delta": 8,
                               "cache_worst_us": 9999, "cache_fault_us_delta": 11000, "resident_kib": 512,
                               "queue_us": 42000, "fence_us": 107000, "present_reports": 2, "present_errors": 1,
                               "gpu_wait_ms": 5000, "oom_reports": 2}.items():
            self.assertEqual(float(b[name]), expected, name)

    def test_zip_order_overlap_and_privacy(self):
        archive = self.folder / (PRIVATE + ".ZIP")
        with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as z:
            z.writestr(PRIVATE + ".log", END)
            z.writestr(PRIVATE + "-start.log", START + END.splitlines(True)[0])
            z.writestr("about.txt", "REC seq=15 t=903.0 " + HUD + "fps=5555")
            z.writestr("game/Player.log", "REC seq=16 t=903.0 " + HUD + "fps=5555")
        self.log.write_text(START + END, encoding="utf-8")
        run = self.run_cli(archive, self.log, "--csv", "-")
        rows = list(csv.DictReader(io.StringIO(run.stdout)))
        self.assertEqual([r["input"] for r in rows], ["1", "1", "2", "2"])
        self.assertEqual([r["fps"] for r in rows], ["60", "20", "60", "20"])
        self.assertEqual(run.stderr.count("median=40"), 2)
        self.assertEqual(run.stderr.count("2500 ms"), 2)

    def test_legacy_and_counter_reset(self):
        self.log.write_text(
            "REC seq=1 t=1.100 alive cpu_ms=2000\n"
            "REC seq=2 t=2.100 alive cpu_ms=200\n"
            "REC seq=3 t=4.600 alive cpu_ms=5200\n"
            "REC seq=4 t=4.650 alive cpu_ms=5300\n"
            "REC seq=5 t=4.700 " + HUD + "fps=0 frame_us=0 gpu=-1 cpu=-1 busiest_cpu=-1\n"
            "REC seq=6 t=8.200 PC5 file cache views=100 reads=80 refaults=20 errors=1\n"
            "REC seq=7 t=9.200 PC5 file cache views=4 reads=1 refaults=0 errors=0\n"
            "REC seq=8 t=14.200 PC5 file cache views=8 reads=6 refaults=4 errors=0\n",
            encoding="ascii")
        run = self.run_cli("--csv", "-", self.log)
        rows = list(csv.DictReader(io.StringIO(run.stdout)))
        self.assertIn("5100 ms", run.stderr)
        self.assertIn("median=2000.0 ms/s", run.stderr)
        self.assertIn("median=0 ", run.stderr)
        self.assertIn("reads=5", run.stderr)
        self.assertNotIn("Worst reported flip", run.stderr)
        self.assertNotIn("Median load", run.stderr)
        self.assertNotIn("Hint", run.stderr)
        self.assertEqual(rows[0]["cpu_ms_delta"], "5100")
        self.assertEqual(rows[0]["p99_ms"], "")
        self.assertEqual(float(rows[-1]["cache_interval_ms"]), 5000)

    def test_non_metrics_invalid_bytes_and_long_lines(self):
        self.log.write_bytes(b"PrivateMarker" * 8000 + b"REC seq=99 t=1.0 STDERR out of memory\n"
                             b"REC seq=1 t=100.1 STDOUT PrivateMarker fps=2222 user=4242001\n"
                             b"REC seq=2 t=100.2 memory PrivateMarker \xff\n"
                             b"REC seq=3 t=100.3 pw_pc5_hud: second fps=45 gpu=101 cpu=-1 user=4242001 \xff\n")
        run = self.run_cli(self.log, "--csv", "-")
        self.assertNotIn("2222", run.stdout + run.stderr)
        self.assertIn("oom_reports=0", run.stderr)
        row, = csv.DictReader(io.StringIO(run.stdout))
        self.assertEqual(row["fps"], "45")
        self.assertEqual(row["gpu"], "")
        self.assertTrue(all(not s or s.replace(".", "").isdecimal() for s in row.values()))

    def test_startup_only_and_frame_counters(self):
        request = "REC seq=1 t=11.0 PC5 game fps=1 direct_system_calls=1 steam_online=0\n"
        failure = "REC seq=2 t=12.0 WINE wine-ps5: kstuff SUD enable rc=53 caps=0 allow=PrivateMarker\n"
        self.log.write_text(request + failure, encoding="ascii")
        early = self.run_cli(self.log, "--csv", "-")
        self.assertIn("requested=on  SUD=unavailable  rc=53", early.stderr)
        self.assertIn("FPS  n/a", early.stderr)
        self.assertNotIn("vk_shown=", early.stderr)
        self.assertEqual(list(csv.DictReader(io.StringIO(early.stdout))), [])
        archive = self.folder / "report.zip"
        with zipfile.ZipFile(archive, "w") as z:
            z.writestr("run-start.log", request + failure)
            z.writestr("run.log", failure + "REC seq=3 t=20.2 PW_WINE64 alive shown=0 vk_shown=0 cpu_ms=105\n"
                       "REC seq=4 t=21.2 PW_WINE64 alive shown=0 vk_shown=60 cpu_ms=405\n")
            z.writestr("game/Player.log", failure.replace("rc=53", "rc=0"))
        played = self.run_cli(archive, "--csv", "-")
        self.assertIn("shown=0  vk_shown=60", played.stderr)
        self.assertEqual(played.stderr.count("SUD=unavailable"), 1)
        self.assertIn("gpu_stalls=0", played.stderr)
        row, = csv.DictReader(io.StringIO(played.stdout))
        self.assertEqual((row["second"], row["cpu_ms_delta"]), ("1", "300"))

    def test_dispatch_observations_do_not_leak_between_inputs(self):
        files = []
        for i, value in enumerate(("enable rc=0 caps=0", "off: disabled", "enable rc=-1 caps=0",
                                   "enable rc=0x", "enable rc=9223372036854775808", "enable rc=")):
            log = self.folder / f"{i}.log"
            log.write_text("REC seq=1 t=1 PC5 game direct_system_calls=1\n"
                           f"REC seq=2 t=1 WINE wine-ps5: kstuff SUD {value}\n"
                           "REC seq=3 t=1 STDOUT WINE wine-ps5: kstuff SUD enable rc=4242001\n"
                           "REC seq=4 t=2 PW_WINE64 alive shown=0 vk_shown=0 cpu_ms=100\n", encoding="ascii")
            files.append(log)
        summary = self.run_cli(*files).stdout
        self.assertEqual(summary.count("SUD=active  rc=0"), 1)
        self.assertEqual(summary.count("SUD=off"), 1)
        self.assertEqual(summary.count("SUD=unavailable  rc=-1"), 1)
        self.assertEqual(summary.count("SUD=unknown"), 3)
        self.assertEqual(summary.count("shown=0  vk_shown=0"), len(files))

    def test_no_hud_and_no_sensitive_diagnostics(self):
        self.log.write_text("REC seq=42 t=1.25 STDERR std::bad_alloc PrivateMarker\n", encoding="ascii")
        self.assertIn("oom_reports=1", self.run_cli(self.log).stdout)
        invalid = self.folder / (PRIVATE + ".zip")
        invalid.write_bytes(b"not a zip")
        other = self.folder / (PRIVATE + ".txt")
        other.write_text("PrivateMarker\n", encoding="ascii")
        run = self.run_cli(invalid, other, self.folder / (PRIVATE + ".missing"), self.log, code=1)
        self.assertIn("Input 4", run.stdout)
        self.assertIn("no recognized PC5 metrics", run.stderr)
        self.run_cli(self.log, "--csv", self.log, code=2)
        self.assertIn("bad_alloc", self.log.read_text(encoding="ascii"))
        self.run_cli(self.log, "--" + PRIVATE, code=2)

    def trace(self, parts):
        """Build synthetic telemetry without relying on a real console or local logs."""
        data = "".join(f"REC seq={n} t={when} STDERR radv/ps5: {body}\n" for n, when, body in parts)
        self.log.write_text(data, encoding="ascii")
        run = self.run_cli(self.log, "--csv", "-")
        rows = list(csv.DictReader(io.StringIO(run.stdout)))
        for row in rows:
            self.assertTrue(all(not v or v.replace(".", "").isdecimal() for v in row.values()))
        return run.stderr, rows

    def test_markers_out_of_order_and_private_fields(self):
        parts = [
            (5, "10.005", "stream seq=300 words=10000 parts=2 streams=7 waits=4"),
            (2, "10.002", "layout seq=300 base_dw=4242001 conditions=8 rejected=2 bad_dw=4242001"),
            (4, "10.004", "point seq=300 index=2 seen=0 stream=4 packet=5 op=60 kind=2 src=1 fn=3 ref=4242001 unit=6"),
            (1, "10.001", "checkpoints seq=300 points=12 seen=1 last=1 holes=0 internal_waits=2 skipped=4 stride=64"),
            (3, "10.003", "point seq=300 index=1 seen=1 stream=4 packet=5 op=60 kind=1 src=1 fn=3 ref=4242001 unit=6 PrivateMarker"),
        ]
        text, (row,) = self.trace(parts)
        for expected in ("Last observed marker  #1 before ME wait (equal, 32-bit release)",
                         "Next marker in trace order  #2 after ME wait", "stream 4, packet 5, unit 6",
                         "holes=0", "skipped=4", "rejected=2", "conditions=8", "before observed without after=1"):
            self.assertIn(expected, text)
        self.assertEqual(row["cp_last_fn"], "3")
        self.assertEqual(row["cp_wait_pairs"], "1")
        self.assertEqual(row["cp_wait_before_only"], "1")
        self.assertEqual(row["cp_incomplete"], "0")
        self.assertEqual(row["cp_internal_waits"], "2")
        self.assertNotIn("cp_ref", row)
        self.assertNotIn("cp_seq", row)
        self.assertNotIn("cp_base_dw", row)

    def test_parser_barrier_confirmation(self):
        for actual, released in ((4242000, 0), (4242001, 1)):
            with self.subTest(released=released):
                text, (row,) = self.trace([
                    (1, "2.001", "checkpoints seq=52 points=2 seen=1 last=1 holes=0"),
                    (2, "2.002", f"interlock seq=52 paired=1 actual={actual} expected=4242001 released={released}"),
                    (3, "2.003", "point seq=52 index=1 seen=1 stream=4 packet=6 op=147 kind=1 src=7 fn=3 ref=4242001"),
                    (4, "2.004", "point seq=52 index=2 seen=0 stream=4 packet=6 op=147 kind=2 src=7 fn=3 ref=4242001")])
                self.assertIn("parser barrier (equal, queue release)", text)
                self.assertIn("Queue fence matched" if released else "Queue fence did not match", text)
                self.assertEqual(row["cp_wait_pairs"], "1")
                self.assertEqual(row["cp_parser_pairs"], "1")
                self.assertEqual(row["cp_barrier_observed"], str(released))
                self.assertEqual(row["cp_incomplete"], "0")
                self.assertNotIn("cp_actual", row)
                self.assertNotIn("cp_expected", row)

    def test_unreliable_parser_snapshot(self):
        for line in ("paired=1 actual=13 expected=13 released=0", "paired=1 actual=12 expected=12 released=1",
                     "paired=1 expected=13 released=1", "paired=0 actual=12 expected=0 released=0"):
            with self.subTest(line=line):
                text, (row,) = self.trace([
                    (1, "2.001", "checkpoints seq=52 points=2 seen=1 last=1 holes=0"),
                    (2, "2.002", "interlock seq=52 " + line),
                    (3, "2.003", "point seq=52 index=1 seen=1 stream=4 packet=6 op=147 kind=1 src=7 fn=3 ref=13"),
                    (4, "2.004", "point seq=52 index=2 seen=0 stream=4 packet=6 op=147 kind=2 src=7 fn=3 ref=13")])
                self.assertEqual(row["cp_incomplete"], "1")
                self.assertEqual(row["cp_barrier_observed"], "")
                self.assertNotIn("Queue fence", text)

    def test_same_reference_different_wait(self):
        before = "point seq=9 index=1 seen=1 stream=3 packet=6 op=60 kind=1 src=2 fn=4 ref=4242001 unit=3"
        after = before.replace("index=1 seen=1", "index=2 seen=0").replace("kind=1", "kind=2")
        for old, new in (("packet=6", "packet=16"), ("stream=3", "stream=2"), ("unit=3", "unit=2"),
                         ("src=2", "src=5"), ("fn=4", "fn=3"), ("seq=9", "seq=73"),
                         ("ref=4242001", "ref=1"), ("seq=9", "seq=4294967305")):
            with self.subTest(old=old, new=new):
                text, (row,) = self.trace([
                    (1, "1.2", "checkpoints seq=9 points=3 seen=1 last=1 holes=0"),
                    (2, "1.201", before), (3, "1.202", after.replace(old, new))])
                self.assertNotIn("Paired ME waits=1", text)
                self.assertIn("Incomplete", text)
                self.assertNotEqual(row["cp_wait_pairs"], "1")

    def test_duplicate_and_later_snapshot(self):
        parts = [(1, "1.01", "checkpoints seq=4 points=2 seen=1 last=1 holes=0 skipped=3"),
                 (2, "1.02", "point seq=4 index=1 seen=1 stream=0 packet=5 op=60 kind=1 src=2 fn=4 ref=4242001"),
                 (3, "1.03", "point seq=4 index=2 seen=0 stream=0 packet=5 op=60 kind=2 src=2 fn=4 ref=4242001")]
        later = [(number + 10, clock.replace("1.", "10."), body) for number, clock, body in parts]
        text, rows = self.trace(parts + list(reversed(parts)) + later)
        self.assertEqual(text.count("CP snapshot"), 2)
        self.assertEqual(text.count("before ME wait (not equal, timestamp release)"), 2)
        self.assertEqual([row["cp_wait_pairs"] for row in rows], ["1", "1"])
        self.assertEqual([row["second"] for row in rows], ["0", "9"])
        self.assertEqual([row["cp_reports"] for row in rows], ["1", "1"])

    def test_unobserved_wait_and_missing_point(self):
        text, (row,) = self.trace([
            (1, "10.01", "checkpoints seq=4 points=4 seen=1 last=1 holes=0 skipped=4"),
            (2, "10.02", "point seq=4 index=1 seen=1 stream=0 packet=1 op=0 kind=4"),
            (3, "10.03", "point seq=4 index=2 seen=0 stream=5 packet=12 op=60 kind=1 src=1 fn=3 ref=99"),
            (4, "10.04", "point seq=4 index=3 seen=0 stream=5 packet=12 op=60 kind=2 src=1 fn=3 ref=99"),
            (5, "10.05", "point seq=4 index=4 seen=0 stream=5 packet=13 op=60 kind=1 src=1 fn=3 ref=99"),
        ])
        self.assertIn("neither observed=1", text)
        self.assertEqual(row["cp_wait_before_only"], "0")
        self.assertEqual(row["cp_wait_neither_seen"], "1")
        self.assertEqual(row["cp_wait_pairs"], "1")

    def test_two_distinct_reports_in_same_second(self):
        header = "checkpoints seq=6 points=2 seen=1 last=1 holes=0"
        text, (row,) = self.trace([
            (1, "10.101", header),
            (2, "10.102", "point seq=6 index=1 seen=1 stream=1 packet=5 op=60 kind=1 src=2 fn=4 ref=6"),
            (3, "10.201", header),
            (4, "10.202", "point seq=6 index=2 seen=0 stream=1 packet=5 op=60 kind=2 src=2 fn=4 ref=6"),
        ])
        self.assertEqual(text.count("CP snapshot"), 2)
        self.assertNotIn("Paired ME waits", text)
        self.assertEqual(row["cp_reports"], "2")
        self.assertEqual(row["cp_last_index"], "")
        self.assertEqual(row["cp_next_index"], "2")

    def test_holes_wrap_and_stale(self):
        text, (first, second, third) = self.trace([
            (10, "6.0", "checkpoints seq=18446744073709551615 points=5 seen=2 last=3 holes=1 skipped=2"),
            (11, "6.1", "point seq=18446744073709551615 index=3 seen=1 stream=2 packet=6 op=0 kind=6"),
            (12, "6.2", "point seq=18446744073709551615 index=4 seen=0 stream=2 packet=7 op=34 kind=5"),
            (13, "7.0", "checkpoints seq=0 points=4 seen=0 last=0 holes=0"),
            (14, "7.1", "point seq=0 index=1 seen=0 stream=0 packet=1 op=60 kind=1 src=4 fn=5 ref=5"),
            (15, "9.0", "point seq=0 index=2 seen=0 stream=0 packet=1 op=60 kind=2 src=4 fn=5 ref=5"),
        ])
        self.assertIn("Marker order is ambiguous", text)
        self.assertIn("unit entry", text)
        self.assertIn("condition", text)
        self.assertIn("greater than or equal, query bit", text)
        self.assertNotIn("18446744073709551615", text)
        self.assertNotIn("Paired ME waits", text)
        self.assertEqual(first["cp_holes"], "1")
        self.assertEqual(second["cp_next_index"], "1")
        self.assertEqual(third["cp_incomplete"], "1")

    def test_zip_overlap_and_conflicting_points(self):
        rec = "REC seq=1 t=10.3 radv/ps5: checkpoints seq=17 points=2 seen=1 last=1 holes=0\n"
        point = "REC seq=2 t=10.4 radv/ps5: point seq=17 index=1 seen=1 stream=1 packet=2 op=0 kind=4\n"
        archive = self.folder / (PRIVATE + ".zip")
        with zipfile.ZipFile(archive, "w") as z:
            z.writestr("start.log", rec + point)
            z.writestr("end.log", rec + point + point.replace("seq=2 ", "seq=3 ").replace("packet=2", "packet=8"))
        run = self.run_cli(archive, "--csv", "-")
        row, = csv.DictReader(io.StringIO(run.stdout))
        self.assertEqual(row["cp_reports"], "1")
        self.assertEqual(row["cp_last_index"], "")
        self.assertEqual(row["cp_incomplete"], "1")
        self.assertEqual(run.stderr.count("CP snapshot"), 1)

    def test_missing_points_and_old_log(self):
        text, rows = self.trace([
            (1, "2.1", "checkpoints seq=38 points=12 seen=4 last=4 holes=0"),
            (2, "2.2", "point seq=38 index=5 seen=0 stream=1 packet=7 op=0 kind=4"),
            (3, "3.1", "checkpoints seq=39 points=1 seen=3 last=3 holes=0"),
        ])
        self.assertIn("Last observed marker  unavailable", text)
        self.assertIn("unit boundary", text)
        self.assertTrue(all(r["cp_incomplete"] == "1" for r in rows))
        self.log.write_text(START + END, encoding="ascii")
        baseline = self.run_cli(self.log, "--csv", "-")
        self.log.write_text("REC seq=0 t=800.0 STDERR radv/ps5: checkpoints enabled stride=1 slots=64 points=1024\n"
                            + START + END, encoding="ascii")
        old = self.run_cli(self.log, "--csv", "-")
        self.assertEqual(old.stdout, baseline.stdout)
        self.assertEqual(old.stderr, baseline.stderr)
        self.assertNotIn("CP snapshot", old.stderr)


if __name__ == "__main__":
    unittest.main()
