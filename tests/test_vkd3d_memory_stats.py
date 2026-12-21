#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check actual VKD3D memory counters with controlled allocations and parallel lifetimes."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def part(text, start, end):
    first = text.index(start)
    return text[first:text.index(end, first)]


def main():
    root = Path(sys.argv[1]) / "libs/vkd3d"
    mem = (root / "memory.c").read_text()
    hdr = (root / "vkd3d_private.h").read_text()
    res = (root / "resource.c").read_text()
    heap = (root / "heap.c").read_text()
    types = part(hdr, "struct vkd3d_device_memory_allocation\n", "#define VKD3D_PC5_LARGE_BYTES")
    types += part(hdr, "struct vkd3d_pc5_memory_stats\n", "struct vkd3d_memory_info\n")
    helpers = part(mem, "/* PC5 memory accounting begins.", "/* PC5 memory accounting ends.")
    helpers += part(res, "static void vkd3d_pc5_resource_use(", "\n}") + "\n}\n"
    allocation = part(mem, "static HRESULT vkd3d_try_allocate_device_memory(", "\n}")
    assert allocation.index("if (vr != VK_SUCCESS)") < allocation.index("vkd3d_pc5_charge(")
    release = part(mem, "void vkd3d_free_device_memory(", "\n}")
    assert release.index("vk_memory == VK_NULL_HANDLE") < release.index("vkFreeMemory(") < release.index("vkd3d_pc5_charge(")
    assert mem.count("vkd3d_pc5_charge(") == 3 and mem.count("memory_info.pc5.scratch,") == 2
    assert heap.count("memory_info.pc5.heaps,") == 2
    assert res.count("vkd3d_pc5_resource_use(object, true)") == 2
    assert res.count("vkd3d_pc5_resource_use(resource, false)") == 1
    with tempfile.TemporaryDirectory(prefix="pc5-vk-stats-") as tmp:
        folder = Path(tmp)
        (folder / "stats.inc").write_text(types)
        (folder / "account.inc").write_text(helpers)
        exe = folder / "test"
        flags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", *flags,
                        "-pthread", "-UNDEBUG", "-I", folder, Path(__file__).with_suffix(".c"),
                        "-o", exe], check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=15)


if __name__ == "__main__":
    main()
