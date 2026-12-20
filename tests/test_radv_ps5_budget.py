#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the PS5 budget query, live domains and the actual APU heap split."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def section(src, begin, end):
    at = src.index(begin)
    return src[at:src.index(end, at)]


def main():
    tree = Path(sys.argv[1])
    vk = tree / "src/amd/vulkan"
    ps5 = vk / "winsys/ps5"
    platform = (ps5 / "radv_ps5_platform.c").read_text()
    ws = (ps5 / "radv_ps5_winsys.c").read_text()
    physical = (vk / "radv_physical_device.c").read_text()
    destroy = section(ws, "static void\nradv_ps5_winsys_destroy(", "\n}")
    create = section(ws, "VkResult\nradv_ps5_winsys_create(", "\n}")
    assert destroy.index("radv_ps5_budget_unregister(") < destroy.index("free(rws)")
    assert create.index("radv_ps5_budget_register(ws)") < create.index("*winsys = &ws->base")
    code = [
        section(platform, "uint64_t\nradv_ps5_memory_budget_bytes(", "\n}") + "\n}",
        section(ws, "static simple_mtx_t radv_ps5_budget_lock", "VkResult\nradv_ps5_winsys_query_info("),
        section(physical, "struct radeon_winsys_heap_info {", "\n#else\nstatic void\nradv_create_drm_device_locked("),
        section(physical, "static void\nradv_get_memory_budget_properties(", "\n}") + "\n}",
    ]
    with tempfile.TemporaryDirectory(prefix="pc5-budget-") as tmp:
        folder = Path(tmp)
        (folder / "budget.inc").write_text("\n".join(code))
        flags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        exe = folder / "test"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", *flags,
                        "-UNDEBUG", "-pthread", "-I", folder, "-I", tree / "include", "-I", ps5,
                        Path(__file__).with_suffix(".c"), "-o", exe], check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=15)


if __name__ == "__main__":
    main()
