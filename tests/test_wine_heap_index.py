#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise Wine's real direct-heap table with controlled physical offsets."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    folder = Path(sys.argv[1]) / "wine/ps5"
    source = (folder / "pw_wine_dmem_ps5.c").read_text()
    start = source.index("#ifndef PW_WINE_HEAP_SLOTS")
    end = source.index("\n}", source.index("static void heap_use_direct_memory(", start)) + 2
    with tempfile.TemporaryDirectory(prefix="pc5-heap-index-") as tmp:
        work = Path(tmp)
        (work / "index.inc").write_text(source[start:end] + "\n")
        flags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", work, "-I", folder, Path(__file__).with_suffix(".c"),
                        "-o", work / "heap"], check=True, timeout=30)
        subprocess.run([work / "heap"], check=True, timeout=15)


if __name__ == "__main__":
    main()
