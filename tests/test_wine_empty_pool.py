#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the PS5 direct-memory sampler with scripted kernel replies."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    ps5 = Path(sys.argv[1]) / "wine/ps5"
    flags = shlex.split(os.environ.get("CFLAGS", "-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all"))
    with tempfile.TemporaryDirectory(prefix="pc5-empty-pool-") as tmp:
        exe = Path(tmp) / "sampler"
        subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
                        "-pthread", "-I", ps5, Path(__file__).with_suffix(".c"), ps5 / "pw_wine_dmem.c",
                        "-o", exe], check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=10)


if __name__ == "__main__":
    main()
