#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compile the actual pressure controller and run isolated demand scenarios."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    source = (Path(sys.argv[1]) / "dlls/ntdll/unix/virtual.c").read_text()
    start = source.index("enum { HOST_PROT_LEAF_SHIFT")
    end = source.index("\n}", source.index("BOOL host_prot_matches(", start)) + 2
    cache = source[start:end].replace("sysconf( _SC_PAGESIZE )", "host_page_size")
    start = source.index("#define PS5_ZERO_PENDING")
    end = source.index("\n}", source.index("static void ps5_discard_pages(", start)) + 2
    # Include the console's AIO admission branch in the host fixture.
    branch = "#ifdef __PROSPERO__\n            extern int __wine_ps5_swap_room(void);\n            if (!__wine_ps5_swap_room()) extra = 0;\n#endif"
    assert source.count(branch) == 1
    helpers = source[start:end].replace(branch, branch.splitlines()[2])
    flags = shlex.split(os.environ.get("CFLAGS", "-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all"))
    with tempfile.TemporaryDirectory(prefix="pc5-burst-") as tmp:
        work = Path(tmp)
        (work / "zero.inc").write_text(cache + "\n" + helpers + "\n")
        exe = work / "burst"
        subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-pthread", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", tmp, Path(__file__).with_suffix(".c"), "-o", exe],
                       check=True, timeout=30)
        for case in ("quiet", "gpu", "cpu", "limits", "small", "single", "cadence", "slow", "handoff"):
            subprocess.run([exe, case], check=True, timeout=10)


if __name__ == "__main__":
    main()
