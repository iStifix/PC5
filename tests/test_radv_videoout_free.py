#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare VideoOut selection with the preceding revision in a temporary directory.

Run python3 tests/test_radv_videoout_free.py /path/to/radv-src before or after patch 0073.
"""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


def main():
    relative = Path("src/vulkan/wsi/wsi_common_videoout.c")
    source = (Path(sys.argv[1]) / relative).read_text()
    patch = Path(__file__).resolve().parents[1] / "patches/radv/0073-ps5-videoout-free.patch"
    signature = "static uint32_t\nvideoout_free_buffer_locked("
    with tempfile.TemporaryDirectory(prefix="pc5-videoout-") as tmp:
        directory = Path(tmp)
        # The single 0073 hunk includes both complete selector bodies.
        # Read the original directly to avoid reversing later WSI patches
        # on top of each other while testing the live implementation.
        hunk = patch.read_text().split("@@\n", 1)[1].splitlines()
        def selector(sign):
            text = "static uint32_t\n" + "\n".join(
                line[1:] for line in hunk if line.startswith((" ", sign)))
            return function(text, signature)
        before = selector("-")
        current = function(source, signature)
        helpers = [function(source, sig) for sig in
                   ("static inline uint32_t\nvideoout_select_range_locked(",
                    "static inline uint32_t\nvideoout_select_buffer_locked(") if sig in source]
        if not helpers and current == before:
            current = selector("+")
        output_wake = any("out->flip_argument > shown" in f for f in [current, *helpers])
        constants = [line for line in source.splitlines()
                     if line.startswith(("#define VIDEOOUT_SETS ", "#define VIDEOOUT_BUFFERS "))]
        if output_wake:
            constants.append("#define OUTPUT_WIDE_WAKE 1")
        (directory / "limits.inc").write_text("\n".join(constants) + "\n")
        code = [function(source, "static int64_t\nvideoout_shown_argument_locked("),
                before.replace("videoout_free_buffer_locked", "previous_free_buffer_locked"),
                *helpers, current]
        (directory / "selection.inc").write_text("\n".join(code))
        binary = directory / "free"
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", *flags,
                        "-I", tmp, str(Path(__file__).with_suffix(".c")), "-o", binary], check=True)
        subprocess.run([binary], check=True, timeout=30)


if __name__ == "__main__":
    main()
