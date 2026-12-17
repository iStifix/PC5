#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise placement code extracted from a Wine tree with PS5 VA partition and overflow patches."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile


def main():
    src = (Path(sys.argv[1]) / "dlls/ntdll/unix/virtual.c").read_text()

    def section(start, stop):
        i = src.index(start)
        return src[i:src.index(stop, i)]

    code = [
        section("#define VPROT_READ ", "#define VPROT_ARM64EC"),
        section("static BYTE get_page_vprot(", "\n}") + "\n}",
        section("static BYTE get_host_page_vprot(", "\n}") + "\n}",
        section("static void set_page_vprot(", "\n}") + "\n}",
        section("static void set_page_vprot_bits(", "\n}") + "\n}",
        section("static int get_unix_prot(", "\n}") + "\n}",
        section("static int get_host_page_unix_prot(", "\n}") + "\n}",
        section("static int mprotect_range(", "\n}") + "\n}",
        section("static BOOL set_vprot(", "\n}") + "\n}",
        section("#define PS5_HIGH_BASE", "static BOOL ps5_cache_files;"),
        section("static void* try_map_free_area(", "/***********************************************************************"),
        section("static void *map_reserved_area(", "\n}") + "\n}",
        section("static BOOL ps5_grow_large_area(", "\n#endif"),
    ]
    with tempfile.TemporaryDirectory(prefix="wine-ps5-va-") as work:
        out = Path(work)
        (out / "va.inc").write_text("\n".join(code))
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", work, str(Path(__file__).with_suffix(".c")),
                        "-o", str(out / "va")], check=True)
        subprocess.run([out / "va"], timeout=15, check=True)


if __name__ == "__main__":
    main()
