#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the PS5 split allocator and failure reporter against a fragmented pool."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def section(src, start, stop):
    i = src.index(start)
    return src[i:src.index(stop, i)]


def main():
    vk = Path(sys.argv[1]) / "src/amd/vulkan"
    ps5 = vk / "winsys/ps5"
    platform = (ps5 / "radv_ps5_platform.c").read_text()
    device = (vk / "radv_device_memory.c").read_text()
    allocator = section(platform, "#define RADV_PS5_MAX_BLOCKS", "bool\nradv_ps5_memory_alloc(")
    batch = (ps5 / "radv_ps5_batch.h").read_text()
    shape = section(batch, "enum { RADV_PS5_GROUP", "static bool\nradv_ps5_map_items")
    failure = section(device, "fail:\n   radv_free_memory(device, pAllocator, mem);", "\n}")
    assert "radv_ps5_log_allocation" in failure
    # Sparse aliases of direct pieces are exercised by test_radv_ps5_sparse.
    # A placed CPU map still requires a single direct allocation.
    assert "if (memory->physical < 0" in section(platform, "radv_ps5_memory_map_at(", "\n}")
    with tempfile.TemporaryDirectory(prefix="pc5-tail-") as folder:
        out = Path(folder)
        (out / "allocator.inc").write_text("#define PC5_TEST_VA_DROP\n" + shape + allocator)
        (out / "failure.inc").write_text(failure)
        exe = out / "tail"
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", ps5, "-I", out, Path(__file__).with_suffix(".c"),
                        "-o", exe], check=True)
        subprocess.run([exe], check=True, timeout=10)


if __name__ == "__main__":
    main()
