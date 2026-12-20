#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise console buffer placement, fallback and rollback with a simulated kernel."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    ps5 = Path(sys.argv[1]) / "src/amd/vulkan/winsys/ps5"
    src = (ps5 / "radv_ps5_platform.c").read_text()

    def section(start, stop):
        i = src.index(start)
        return src[i:src.index(stop, i)]

    with tempfile.TemporaryDirectory(prefix="pc5-blocks-") as folder:
        out = Path(folder)
        (out / "granules.inc").write_text(
            section("struct radv_ps5_granules {", "/* The same from the top down:") +
            section("static void\nradv_ps5_granules_give(", "static once_flag radv_ps5_once") +
            section("#define RADV_PS5_DIRECT_TYPE", "static int32_t radv_ps5_agc_result"))
        (out / "blocks.inc").write_text(
            section("static bool\nradv_ps5_window_contains(", "#if defined(__PROSPERO__)") +
            section("#define RADV_PS5_MAX_BLOCKS", "static bool radv_ps5_map_fixed(") +
            section("void\nradv_ps5_memory_free(", "int\nradv_ps5_submit(") +
            section("bool\nradv_ps5_memory_grant_gpu(", "void\nradv_ps5_memory_unmap_at("))
        exe = out / "test"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", "-I", ps5, "-I", out,
                        Path(__file__).with_suffix(".c"), "-o", exe], check=True)
        subprocess.run([exe], check=True, timeout=10)


if __name__ == "__main__":
    main()
