#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Test Wine's kernelbase memory counter layouts with both Windows pointer widths.

    python3 tests/test_wine_counters.py .build/prospero-win/.deps/wine-host/source
"""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def block(source, first, last):
    start = source.index(first)
    return source[start:source.index(last, start) + len(last)]


def main():
    wine = Path(sys.argv[1]).resolve()
    psapi = (wine / "include/psapi.h").read_text()
    nt = (wine / "include/winternl.h").read_text()
    code = (wine / "dlls/kernelbase/debug.c").read_text()
    types = [
        block(psapi, "typedef struct _PROCESS_MEMORY_COUNTERS {", "} PROCESS_MEMORY_COUNTERS;"),
        block(nt, "typedef struct _VM_COUNTERS\n{", "} VM_COUNTERS, *PVM_COUNTERS;"),
        block(nt, "typedef struct _VM_COUNTERS_EX", "} VM_COUNTERS_EX, *PVM_COUNTERS_EX;"),
    ]
    function = block(code, "BOOL WINAPI DECLSPEC_HOTPATCH GetProcessMemoryInfo(", "\n}")
    with tempfile.TemporaryDirectory(prefix="pc5-memory-info-") as work:
        output = Path(work)
        (output / "types.inc").write_text("\n".join(types))
        (output / "query.inc").write_text(function)
        for width in (32, 64):
            binary = output / f"counters{width}"
            subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG",
                            f"-DWORD_BITS={width}", "-I", work, Path(__file__).with_suffix(".c"),
                            "-o", binary], check=True)
            subprocess.run([binary], timeout=10, check=True)


if __name__ == "__main__":
    main()
