#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compile the real template fill, telemetry and descriptor buffer setup."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    source = (Path(sys.argv[1]) / "libs/vkd3d/resource.c").read_text()
    start = source.index("static void vkd3d_pc5_fill_descriptors(")
    end = source.index("static HRESULT d3d12_descriptor_heap_create_descriptor_pool(", start)
    with tempfile.TemporaryDirectory(prefix="pc5-descriptor-") as tmp:
        work = Path(tmp)
        (work / "descriptor.inc").write_text(source[start:end])
        flags = shlex.split(os.environ.get("CFLAGS", "-O3"))
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", work, Path(__file__).with_suffix(".c"),
                        "-o", work / "test"], check=True, timeout=30)
        subprocess.run([work / "test"], check=True, timeout=15)


if __name__ == "__main__":
    main()
