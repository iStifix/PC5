#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the actual coherent 32-bit window fallback with host aliases."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def section(source, start, end):
    i = source.index(start)
    return source[i:source.index(end, i)]


def main():
    vk = Path(sys.argv[1]) / "src/amd/vulkan"
    ps5 = vk / "winsys/ps5"
    platform = (ps5 / "radv_ps5_platform.c").read_text()
    bo = (ps5 / "radv_ps5_bo.c").read_text()
    flags = (vk / "radv_radeon_winsys.h").read_text()
    with tempfile.TemporaryDirectory(prefix="pc5-window-") as tmp:
        out = Path(tmp)
        mask = ("RADEON_FLAG_CPU_ACCESS", "RADEON_FLAG_NO_INTERPROCESS_SHARING",
                "RADEON_FLAG_32BIT", "RADEON_FLAG_PREFER_LOCAL_BO", "RADEON_FLAG_ZERO_VRAM")
        (out / "window.inc").write_text(
            "enum {\n" + "\n".join(line for line in flags.splitlines()
                                    if any(key + " =" in line for key in mask)) + "\n};\n" +
            section(platform, "static bool\nradv_ps5_window_contains(", "\n}") + "\n}\n" +
            section(platform, "static bool\nradv_ps5_blocks_give(", "\n}") + "\n}\n" +
            section(platform, "static inline bool\nradv_ps5_extent_shortage(", "\n#endif") + "\n" +
            section(platform, "bool\nradv_ps5_memory_alloc_window_blocks(", "\n}") + "\n}\n")
        (out / "gate.inc").write_text(section(bo, "   /* Only coherent private CPU uploads", "#endif"))
        exe = out / "window"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", "-I", out, "-I", ps5,
                        Path(__file__).with_suffix(".c"), "-o", exe], check=True)
        subprocess.run([exe], timeout=15, check=True)


if __name__ == "__main__":
    main()
