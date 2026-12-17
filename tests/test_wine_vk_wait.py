#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the generated x64 fence and timeline wait thunks against a recording driver."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def definition(source, marker, end):
    start = source.index(marker)
    return source[start:source.index(end, start) + len(end)]


def main():
    root = Path(sys.argv[1]) / "dlls/winevulkan"
    source = (root / "vulkan_thunks.c").read_text()
    header = (root / "loader_thunks.h").read_text()
    prelude, tests = Path(__file__).with_suffix(".c").read_text().split("/* Generated wait functions */")
    code = [prelude]
    for name in ("vkWaitForFences", "vkResetFences", "vkWaitSemaphores", "vkWaitSemaphoresKHR"):
        code.append(definition(header, "struct " + name + "_params\n", "\n};"))
        code.append(definition(source, "static __attribute__((noinline)) NTSTATUS pc5_many_" + name + "(", "\n}"))
        code.append(definition(source, "static NTSTATUS thunk64_" + name + "(", "\n}"))
    code.append(tests)
    with tempfile.TemporaryDirectory(prefix="pc5-waits-") as out:
        file = Path(out) / "wait.c"
        file.write_text("\n".join(code))
        exe = file.with_suffix("")
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", file, "-o", exe], check=True)
        subprocess.run([exe], timeout=8, check=True)


if __name__ == "__main__":
    main()
