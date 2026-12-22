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
        compiler = [os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                    *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", "-I", ps5, "-I", out,
                    Path(__file__).with_suffix(".c"), "-o", exe]
        subprocess.run(compiler, check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=10)
        subprocess.run([*compiler, "-DPC5_TEST_PAGE_EXTENTS", "-DPC5_TEST_ALLOC_CLOCK"], check=True, timeout=30)
        result = subprocess.run([exe], stderr=subprocess.PIPE, text=True, timeout=10)
        if result.returncode:
            sys.exit(result.stderr or f"large split test exited with {result.returncode}")
        lines = result.stderr.splitlines()
        refused = [line for line in lines if "split refused" in line]
        assert any("8208 blocks flex_bytes=0" in line and "budget_us=450000 elapsed_us=427611" in line
                   and "misses=1" in line for line in lines)
        assert any("8207 blocks flex_bytes=0" in line and "require_direct=1 budget_us=450000" in line
                   for line in lines)
        assert any("direct=991739904 blocks=4800" in line and "small=918339584 timeout=1" in line
                   and "stage=5 " in line and "budget_us=300000 elapsed_us=300000" in line for line in refused)
        assert any("blocks=4816 " in line and "stage=5 " in line and "budget_us=300000" in line for line in refused)
        assert any("blocks=8208 " in line and "stage=6 " in line for line in refused)
        assert any("stage=5 " in line and "elapsed_us=750000" in line for line in refused)
        assert any("blocks=4800 " in line and "stage=2 " in line and "rc=0x80020016" in line for line in refused)
        assert any("blocks=5002 map_failed=1" in line and "stage=3 " in line for line in refused)
        assert any("bytes=268435456 " in line and "stage=5 " in line and "budget_us=250000" in line
                   and "batched=0" in line for line in refused)
        # Both R111 checkpoints must clear the first deadline. The second
        # mixed replay separately charges 46 us per query and 30 per mapping.
        direct = [line for line in lines if "536870912 bytes of device memory taken" in line
                  and "flex_bytes=0" in line and "require_direct=1" in line]
        assert any("7929 blocks" in line and "budget_us=550000 elapsed_us=549441" in line
                   and "batched=7088 misses=22" in line for line in direct)
        assert any("7929 blocks" in line and "budget_us=300000 elapsed_us=277614" in line for line in direct)
        assert any("8806 blocks" in line and "budget_us=600000 elapsed_us=565395" in line for line in direct)
        stopped = [line for line in refused if "bytes=536870912 " in line and "require_direct=1 flex=0" in line]
        assert any("blocks=4864 " in line and "stage=5 " in line and "budget_us=550000" in line for line in stopped)
        assert any("blocks=3392 " in line and "stage=5 " in line and "budget_us=300000" in line for line in stopped)
        assert any("blocks=4000 " in line and "stage=1 " in line and "rc=0x8002000c" in line
                   and "timeout=0" in line for line in stopped)


if __name__ == "__main__":
    main()
