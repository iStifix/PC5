#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the real Wine DMEM run table and first-touch policy on host-backed mappings."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    ps5 = Path(sys.argv[1]).resolve() / "wine/ps5"
    fixture = Path(__file__).with_name("test_wine_spill_commit.c").read_text()
    kernel = fixture[:fixture.index("static void cycle(")]
    # Demand-zero, aliases, mprotect and revocation use real host mappings.
    # Model 2 GiB of reported capacity separately from the small physical test window.
    kernel = kernel.replace("return PAGES * PAGE;", "return 2u << 30;")
    kernel = kernel.replace("(void)start; (void)end; (void)alignment; (void)at; (void)bytes;\n    return -1;",
                            "(void)start; (void)end; (void)alignment; *at = 0; *bytes = extent; return 0;")
    assert "*bytes = extent" in kernel
    with tempfile.TemporaryDirectory(prefix="pc5-private-runs-") as tmp:
        out = Path(tmp)
        (out / "kernel.inc").write_text(kernel)
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        exe = out / "private-runs"
        subprocess.run([os.getenv("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
                        "-pthread", "-I", out, "-I", ps5, Path(__file__).with_suffix(".c"),
                        ps5 / "pw_wine_dmem.c", "-o", exe], check=True, timeout=25)
        for case in ("placement", "pressure", "failure", "probe", "credit", "shutdown"):
            subprocess.run([exe, case], check=True, timeout=10)


if __name__ == "__main__":
    main()
