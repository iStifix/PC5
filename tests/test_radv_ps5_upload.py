#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the actual RADV command upload allocator against constrained window storage."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def section(text, start, end):
    at = text.index(start)
    return text[at:text.index(end, at) + len(end)]


def main():
    root = Path(sys.argv[1]) / "src/amd/vulkan"
    header = (root / "radv_cmd_buffer.h").read_text()
    winsys = (root / "radv_radeon_winsys.h").read_text()
    source = (root / "radv_cmd_buffer.c").read_text()
    start = source.index("static bool\nradv_cmd_buffer_resize_upload_buf(")
    end = source.index("\n}", source.index("\nradv_cmd_buffer_upload_data(", start)) + 2
    with tempfile.TemporaryDirectory(prefix="pc5-upload-") as tmp:
        work = Path(tmp)
        (work / "types.inc").write_text("\n".join([
            section(winsys, "enum radeon_bo_domain {", "\n};"),
            section(winsys, "enum radeon_bo_flag {", "\n};"),
            section(header, "struct radv_cmd_buffer_upload {", "\n};"),
        ]))
        (work / "upload.inc").write_text(source[start:end] + "\n")
        flags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", *flags, "-UNDEBUG",
                        "-I", work, "-I", root / "winsys/ps5", Path(__file__).with_suffix(".c"), "-o", work / "test"],
                       timeout=30, check=True)
        subprocess.run([work / "test"], timeout=15, check=True)


if __name__ == "__main__":
    main()
