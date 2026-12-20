#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run RADV's PS5 sparse binding path with shared Linux mappings."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    ps5 = Path(sys.argv[1]) / "src/amd/vulkan/winsys/ps5"
    source = (ps5 / "radv_ps5_platform.c").read_text()
    fixed = source.index("static bool\nradv_ps5_map_fixed(")
    bind = source.index("/* PC5 sparse direct begin */")
    with tempfile.TemporaryDirectory(prefix="pc5-sparse-") as tmp:
        folder = Path(tmp)
        (folder / "sparse.inc").write_text(
            source[fixed:source.index("bool\nradv_ps5_vrange_unbind(", fixed)] +
            source[bind:source.index("/* PC5 sparse direct end */", bind)])
        flags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        exe = folder / "test"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", *flags,
                        "-UNDEBUG", "-I", ps5, "-I", folder, Path(__file__).with_suffix(".c"), "-o", exe],
                       check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=15)


if __name__ == "__main__":
    main()
