#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the release Wine, RADV and VKD3D pressure decisions with a finite pool."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def section(source, begin, end):
    i = source.index(begin)
    return source[i:source.index(end, i)]


def function(source, begin):
    return section(source, begin, "\n}") + "\n}\n"


def run_snapshot(folder, system, dmem):
    report = section(system, "ULONGLONG ps5_total_memory(void)", "\n#endif")
    assert "pthread_mutex" not in report and "NtQuerySystemTime" not in report
    assert "__wine_ps5_memory_snapshot( pool )" in report
    (folder / "snapshot.inc").write_text(
        section(dmem, "static inline int pc5_valid_extent", "static size_t free_bytes_until(") +
        function(dmem, "static uint64_t native_split_clock(void)\n{") + report + "\n")
    exe = folder / "snapshot"
    subprocess.run([os.getenv("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                    *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", "-pthread", "-I", folder,
                    Path(__file__).with_name("test_native_memory_snapshot.c"), "-o", exe],
                   check=True, timeout=30)
    subprocess.run([exe], check=True, timeout=10)


def main(cache):
    system = (cache / "prospero-win/.deps/wine-ps5/source/dlls/ntdll/unix/system.c").read_text()
    radv = cache / "PS5_Vulkan/.deps/work/radv-src/src/amd/vulkan"
    platform = (radv / "winsys/ps5/radv_ps5_platform.c").read_text()
    physical = (radv / "radv_physical_device.c").read_text()
    memory = (cache / "vkd3d-proton-source/libs/vkd3d/memory.c").read_text()
    attempt = function(memory, "static HRESULT vkd3d_try_allocate_device_memory(")
    assert "vkDeviceWaitIdle" not in attempt and attempt.count("VK_CALL(vkAllocateMemory(") == 1
    assert "return DXGI_ERROR_DEVICE_REMOVED;" in attempt
    assert "hr == E_OUTOFMEMORY && (required_mask & ~optional_mask)" in memory

    with tempfile.TemporaryDirectory(prefix="pc5-uma-") as tmp:
        folder = Path(tmp)
        run_snapshot(folder, system, (cache / "prospero-win/wine/ps5/pw_wine_dmem_ps5.c").read_text())
        (folder / "budget.inc").write_text(
            function(system, "ULONGLONG ps5_total_memory(void)") +
            function(system, "static size_t ps5_direct_capacity(void)") +
            function(physical, "static uint64_t\nradv_ps5_budget_usage("))
        (folder / "chunk.inc").write_text(
            section(memory, "    hr = vkd3d_memory_chunk_create(device, allocator, &alloc_info, &object);",
                    "    allocator->chunks[allocator->chunks_count++]"))
        (folder / "split.inc").write_text(
            section(platform, "#define RADV_PS5_MAX_BLOCKS", "static bool radv_ps5_map_fixed(")
            .split("\nbool\nradv_ps5_memory_alloc(")[0])
        exe = folder / "uma"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", "-I", folder,
                        "-I", radv / "winsys/ps5", Path(__file__).with_suffix(".c"), "-o", exe],
                       check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=10)


if __name__ == "__main__":
    main(Path(sys.argv[1]))
