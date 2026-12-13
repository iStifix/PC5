#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compile Wine's decommit and reset implementations against a host page model."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    code = (Path(sys.argv[1]) / "dlls/ntdll/unix/virtual.c").read_text()
    start = code.index("static NTSTATUS clear_committed_pages(")
    end = code.index("/***********************************************************************",
                     code.index("static void reset_pages(", start))
    with tempfile.TemporaryDirectory(prefix="wine-page-edges-") as tmp:
        out = Path(tmp)
        (out / "edges.inc").write_text(code[start:end])
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", "-I", tmp,
                        str(Path(__file__).with_suffix(".c")), "-o", out / "test"], check=True)
        subprocess.run([out / "test"], check=True, timeout=30)


if __name__ == "__main__":
    main()
