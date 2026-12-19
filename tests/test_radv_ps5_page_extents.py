#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise private layout admission and R88/R89 fragmentation in the PS5 allocator."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    ps5 = Path(sys.argv[1]) / "src/amd/vulkan/winsys/ps5"
    source = (ps5 / "radv_ps5_platform.c").read_text()
    bo = (ps5 / "radv_ps5_bo.c").read_text()
    flags = (ps5.parent.parent / "radv_radeon_winsys.h").read_text()
    start = source.index("#define RADV_PS5_MAX_BLOCKS")
    end = source.index("bool\nradv_ps5_memory_alloc(", start)
    assert "radv_ps5_page_headroom" in source[start:end]
    gate = bo.index("static bool\nradv_ps5_private_page_layout(")
    assert "ordinary && radv_ps5_private_page_layout(flags)" in bo
    enum = flags.index("enum radeon_bo_flag {")
    with tempfile.TemporaryDirectory(prefix="pc5-page-extents-") as tmp:
        folder = Path(tmp)
        (folder / "page_extents.inc").write_text(
            flags[enum:flags.index("\n};", enum) + 3] + "\n" +
            bo[gate:bo.index("\n}", gate) + 2] + "\n" + source[start:end])
        flags = shlex.split(os.environ.get("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", *flags,
                        "-UNDEBUG", "-I", ps5, "-I", folder, Path(__file__).with_suffix(".c"), "-o", folder / "test"],
                       check=True, timeout=30)
        subprocess.run([folder / "test"], check=True, timeout=15)


if __name__ == "__main__":
    main()
