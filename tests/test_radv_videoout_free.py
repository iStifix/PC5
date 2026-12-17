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
        path = directory / relative
        path.parent.mkdir(parents=True)
        path.write_text(source)
        reverse = "Skip this prefix once" in function(source, signature)
        args = ["git", "apply", "--reverse"] if reverse else ["git", "apply"]
        subprocess.run([*args, str(patch)], cwd=tmp, check=True)
        before, after = source, path.read_text()
        if reverse:
            before, after = after, before
        constants = [line for line in source.splitlines()
                     if line.startswith(("#define VIDEOOUT_SETS ", "#define VIDEOOUT_BUFFERS "))]
        (directory / "limits.inc").write_text("\n".join(constants) + "\n")
        code = [function(before, "static int64_t\nvideoout_shown_argument_locked("),
                function(before, signature).replace("videoout_free_buffer_locked", "previous_free_buffer_locked"),
                function(after, signature)]
        (directory / "selection.inc").write_text("\n".join(code))
        binary = directory / "free"
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", *flags,
                        "-I", tmp, str(Path(__file__).with_suffix(".c")), "-o", binary], check=True)
        subprocess.run([binary], check=True, timeout=30)


if __name__ == "__main__":
    main()
