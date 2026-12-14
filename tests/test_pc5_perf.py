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


class PerfTests(unittest.TestCase):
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
