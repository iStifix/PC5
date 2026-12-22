#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run Wine's actual commit_pages and host protection cache on Linux."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def extract(src):
    first = src.index("enum { HOST_PROT_LEAF_SHIFT")
    last = src.index("\n}", src.index("BOOL host_prot_matches(", first)) + 2
    cache = src[first:last].replace("sysconf( _SC_PAGESIZE )", "host_page_size")
    first = src.index("#define PS5_ZERO_PENDING")
    last = src.index("static inline BOOL ps5_zero_pending", first)
    helpers = src[first:last]
    first = src.index("struct ps5_commit_run {")
    last = src.index("\n}", src.index("static NTSTATUS commit_pages(", first)) + 2
    return cache + "\n" + helpers + "\n" + src[first:last] + "\n"


def run(src, dmem_dir, dmem, extra=()):
    with tempfile.TemporaryDirectory(prefix="pc5-recommit-") as tmp:
        work = Path(tmp)
        (work / "recommit.inc").write_text(extract(src))
        flags = shlex.split(os.environ.get("CFLAGS", "-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all"))
        subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                        "-Wno-unused-variable", *flags, *extra, "-UNDEBUG", "-I", tmp, "-I", str(dmem_dir),
                        str(Path(__file__).with_suffix(".c")), "-x", "c", "-", "-o", str(work / "test")],
                       input=dmem, text=True, check=True, timeout=20)
        subprocess.run([work / "test"], check=True, timeout=15)


if __name__ == "__main__":
    source = Path(sys.argv[1]).resolve()
    dmem_dir = source.parents[2] / "wine/ps5"
    vm = (source / "dlls/ntdll/unix/virtual.c").read_text()
    dmem = (dmem_dir / "pw_wine_dmem.c").read_text()
    run(vm, dmem_dir, dmem)
    run(vm, dmem_dir, dmem, ["-DPC5_RECOMMIT_STRESS"])
