#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the release RADV platform helpers against a single-shot kernel model."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def run(root):
    source = (root / "radv_ps5_platform.c").read_text()
    agc = (root / "radv_ps5_agc.h").read_text()
    cs = (root / "radv_ps5_cs.c").read_text()
    winsys = (root / "radv_ps5_winsys.c").read_text()
    sync = (root / "radv_ps5_sync.c").read_text()
    assert "return !now || now < progress.since ? VK_ERROR_UNKNOWN : VK_TIMEOUT;" in sync
    assert "radv_ps5_queue_wait_checked(queue, need, abs_timeout_ns, &clock_failed)" in sync
    assert "radv_ps5_budget_elapsed(recovery_ns)" in source
    assert "radv_ps5_budget_elapsed(start_ns)" in source
    assert "radv_ps5_now_ns() -" not in source
    assert "radv_ps5_monotonic_ns() - started < UINT64_C(1000000000)" in cs
    stamp = agc.index("static inline uint64_t\nradv_ps5_agc_clock(")
    thread = cs.index("static uint64_t\nradv_ps5_thread_clock(")
    wait = winsys.index("bool\nradv_ps5_queue_wait_checked(")
    clock = source.index("uint64_t\nradv_ps5_now_ns(void)")
    quota = source.index("#define RADV_PS5_FLEX_RESERVE")
    end = source.index("\n}", source.index("static bool\nradv_ps5_blocks_give(", quota)) + 2
    with tempfile.TemporaryDirectory(prefix="pc5-native-memory-") as tmp:
        work = Path(tmp)
        (work / "native_memory.inc").write_text(
            source[clock:source.index("\n}", clock) + 2] + "\n" + source[quota:end] + "\n" +
            cs[thread:cs.index("\n}", thread) + 2] + "\n" +
            agc[stamp:agc.index("\n}", stamp) + 2] + "\n" +
            winsys[wait:winsys.index("\n}", wait) + 2] + "\n")
        flags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        exe = work / "test"
        subprocess.run([os.getenv("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", work, "-I", root, Path(__file__).with_suffix(".c"), "-o", exe],
                       check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=10)


if __name__ == "__main__":
    run(Path(sys.argv[1]) / "src/amd/vulkan/winsys/ps5")
