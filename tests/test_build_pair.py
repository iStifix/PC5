#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
import hashlib
import importlib.util
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import zipfile

spec = importlib.util.spec_from_file_location("pair", Path(__file__).resolve().parents[1] / "tools/build-pair.py")
pair = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pair)


class BuildPair(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.out = Path(folder.name)
        self.stage = self.out / "staging"
        self.stage.mkdir()
        for mode in pair.MODES:
            self.package(mode)
            for suffix in (".zip", ".zip.sha256"):
                (self.out / f"{pair.TITLE}-{mode}{suffix}").write_bytes(b"previous")
        self.legacy = self.out / "PPSA11018-r17.zip"
        self.legacy.write_bytes(b"previous")
        self.personal = self.out / "PPSA11018-my-copy.zip"
        self.personal.write_bytes(b"keep")

    def package(self, mode, trace=None, bad=False, hud=True):
        trace = (mode == "Debug") if trace is None else trace
        with zipfile.ZipFile(self.stage / f"{pair.TITLE}-{mode}.zip", "w") as z:
            manifest = ""
            for name, markers in pair.MARKERS.items():
                data = b" ".join(markers) if trace else b"optimized"
                if name == pair.DRIVER and hud:
                    data += b" pw_pc5_hud_tick"
                info = zipfile.ZipInfo(f"{pair.TITLE}/{name}")
                info.external_attr = 0o100755 << 16
                z.writestr(info, data)
                sha = "0" * 64 if bad else hashlib.sha256(data).hexdigest()
                manifest += f"{name}\t{len(data)}\t{sha}\n"
            z.writestr(f"{pair.TITLE}/{pair.MANIFEST}", manifest)

    def unchanged(self):
        self.assertTrue(self.legacy.exists())
        for mode in pair.MODES:
            for suffix in (".zip", ".zip.sha256"):
                self.assertEqual((self.out / f"{pair.TITLE}-{mode}{suffix}").read_bytes(), b"previous")

    def test_hud_required_even_without_traces(self):
        self.package("Release", hud=False)
        with self.assertRaisesRegex(ValueError, "FPS overlay"):
            pair.publish(self.out, self.stage)
        self.unchanged()

    def test_modes(self):
        for mode in pair.MODES:
            self.package(mode, trace=mode != "Debug")
            with self.assertRaisesRegex(ValueError, "trace mismatch"):
                pair.publish(self.out, self.stage)
            self.unchanged()
            self.package(mode)

    def test_damaged_debug(self):
        self.package("Debug", bad=True)
        with self.assertRaisesRegex(ValueError, "Bad digest"):
            pair.publish(self.out, self.stage)
        self.unchanged()

    def test_second_zip_error(self):
        replace = Path.replace
        def fail(path, dest):
            if path.parent == self.stage and path.name.endswith("-Debug.zip"):
                raise OSError("simulated replacement failure")
            return replace(path, dest)
        with patch.object(Path, "replace", fail), self.assertRaises(OSError):
            pair.publish(self.out, self.stage)
        self.unchanged()

    def test_success(self):
        pair.publish(self.out, self.stage)
        self.assertFalse(self.legacy.exists())
        self.assertEqual(self.personal.read_bytes(), b"keep")
        for mode in pair.MODES:
            path = self.out / f"{pair.TITLE}-{mode}.zip"
            self.assertEqual(path.with_suffix(".zip.sha256").read_text().strip(),
                             f"{pair.verify(path, mode)}  {path.name}")


if __name__ == "__main__":
    unittest.main()
