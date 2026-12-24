#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the release RADV platform helpers against a single-shot kernel model."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def run(source):
    clock = source.index("uint64_t\nradv_ps5_now_ns(void)")
    quota = source.index("#define RADV_PS5_FLEX_RESERVE")
    end = source.index("\n}", source.index("static bool\nradv_ps5_blocks_give(", quota)) + 2
    with tempfile.TemporaryDirectory(prefix="pc5-native-memory-") as tmp:
        work = Path(tmp)
        (work / "native_memory.inc").write_text(
            source[clock:source.index("\n}", clock) + 2] + "\n" + source[quota:end] + "\n")
        flags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        exe = work / "test"
        subprocess.run([os.getenv("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", work, Path(__file__).with_suffix(".c"), "-o", exe],
                       check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=10)


if __name__ == "__main__":
    run((Path(sys.argv[1]) / "src/amd/vulkan/winsys/ps5/radv_ps5_platform.c").read_text())
