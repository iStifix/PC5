#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Measure exclusive backing classes in the real Wine adapter and private store."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    ps5 = Path(sys.argv[1]) / "wine/ps5"
    flags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
    fixture = Path(__file__).with_name("test_wine_spill_commit.c").read_text()
    kernel = fixture[:fixture.index("static void cycle(")]
    with tempfile.TemporaryDirectory(prefix="pc5-residency-") as tmp:
        work = Path(tmp)
        (work / "kernel.inc").write_text(kernel)
        exe = work / "residency"
        subprocess.run([os.getenv("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
                        "-pthread", "-I", work, "-I", ps5, Path(__file__).with_suffix(".c"),
                        ps5 / "pw_wine_dmem.c", "-o", exe], check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=15)


if __name__ == "__main__":
    main()
