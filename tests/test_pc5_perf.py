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


if __name__ == "__main__":
    unittest.main()
