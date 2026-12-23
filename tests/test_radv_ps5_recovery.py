#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the PS5 private allocation retry target against real RADV and Vulkan types."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def section(src, start, stop):
    offset = src.index(start)
    return src[offset:src.index(stop, offset)]


def main():
    tree = Path(sys.argv[1])
    vk = tree / "src/amd/vulkan"
    ps5 = vk / "winsys/ps5"
    flags = (vk / "radv_radeon_winsys.h").read_text()
    memory = (vk / "radv_device_memory.c").read_text()
    table = (vk / "radv_physical_device.c").read_text()
    types = section(table, "   unsigned type_count = 0;", "   if (radv_tmz_enabled(pdev))")
    sparse = section(table, "static unsigned\nradv_ps5_sparse_types(", "\n}") + "\n}\n"
    assert "flags |= pdev->memory_flags[pAllocateInfo->memoryTypeIndex];" in memory
    assert "flags |= RADEON_FLAG_NO_INTERPROCESS_SHARING | RADEON_FLAG_PREFER_LOCAL_BO;" in memory
    platform = (ps5 / "radv_ps5_platform.c").read_text()
    quota = section(platform, "#define RADV_PS5_FLEX_RESERVE", "static bool\nradv_ps5_flex_tail(")
    target = section(memory, "uint64_t\nradv_ps5_recovery_target(", "\n}") + "\n}\n"
    assert "radv_ps5_flex_capacity()" in target
    with tempfile.TemporaryDirectory(prefix="pc5-target-") as tmp:
        out = Path(tmp)
        (out / "quota.inc").write_text(section(flags, "enum radeon_bo_domain {", "enum radeon_ctx_priority {") + quota)
        (out / "recovery.inc").write_text(sparse + target)
        (out / "types.inc").write_text(types)
        cflags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *cflags, "-UNDEBUG", "-I", tree / "include", "-I", ps5, "-I", out,
                        Path(__file__).with_suffix(".c"), "-o", out / "test"], check=True, timeout=30)
        subprocess.run([out / "test"], check=True, timeout=10)


if __name__ == "__main__":
    main()
