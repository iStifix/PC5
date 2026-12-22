#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the actual private-page policy against the PC5 demand-zero model."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    here = Path(__file__).resolve()
    source = (Path(sys.argv[1]) / "dlls/ntdll/unix/virtual.c").read_text()
    start = source.index("enum { HOST_PROT_LEAF_SHIFT")
    end = source.index("\n}", source.index("BOOL host_prot_matches(", start)) + 2
    cache = source[start:end].replace("sysconf( _SC_PAGESIZE )", "host_page_size")
    start = source.index("#define PS5_ZERO_PENDING")
    end = source.index("\n}", source.index("static void ps5_discard_pages(", start)) + 2
    helpers = source[start:end]
    opts = shlex.split(os.environ.get("CFLAGS", "-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all"))
    with tempfile.TemporaryDirectory(prefix="pc5-refault-") as tmp:
        directory = Path(tmp)
        (directory / "zero.inc").write_text(cache + "\n" + helpers + "\n")
        exe = directory / "refault"
        subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-pthread", "-Wall", "-Wextra", "-Werror",
                        *opts, "-UNDEBUG", "-I", directory, here.with_suffix(".c"), "-o", exe],
                       check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=15)


if __name__ == "__main__":
    main()
