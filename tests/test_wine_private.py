#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the actual PS5 virtual memory counters with synthetic page ranges."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    wine = Path(sys.argv[1]).resolve()
    source = (wine / "dlls/ntdll/unix/virtual.c").read_text()
    header = (wine / "include/winternl.h").read_text()

    def function(start):
        i = source.index(start)
        return source[i:source.index("\n}", i) + 2]

    with tempfile.TemporaryDirectory(prefix="pc5-private-") as work:
        out = Path(work)
        start = header.index("typedef struct _VM_COUNTERS_EX\n{")
        end = header.index(";", header.index("} VM_COUNTERS_EX,", start))
        (out / "vm.inc").write_text(header[start:end + 1])
        (out / "counts.inc").write_text(
            function("static inline int is_view_valloc(") + "\n" +
            function("void virtual_fill_vm_counters("))
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", work, Path(__file__).with_suffix(".c"),
                        "-o", out / "counter"], check=True)
        test = subprocess.run([out / "counter"], stderr=subprocess.PIPE, text=True, timeout=5)
        if test.returncode:
            sys.stderr.write(test.stderr)
            test.check_returncode()
        if test.stderr.count("wine-ps5: VM counters ") != 8:
            raise RuntimeError("unexpected number of counter reports")


if __name__ == "__main__":
    main()
