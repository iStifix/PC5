#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run VKD3D's actual range allocator and budget query on controlled heaps."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    folder = Path(sys.argv[1]) / "libs/vkd3d"
    src = (folder / "memory.c").read_text()
    header = (folder / "vkd3d_private.h").read_text()
    first = header.index("struct vkd3d_memory_free_range\n{")
    structs = header[first:header.index("#define VKD3D_MEMORY_TRANSFER_COMMAND_BUFFER_COUNT", first)]
    ranges = src[src.index("static void vkd3d_memory_chunk_insert_range("):
                 src.index("static HRESULT vkd3d_memory_chunk_create(")]
    budget = src[src.index("static VkDeviceSize vkd3d_pc5_chunk_size("):
                 src.index("static HRESULT vkd3d_memory_allocator_try_add_chunk(")]
    with tempfile.TemporaryDirectory(prefix="pc5-chunk-fit-") as tmp:
        work = Path(tmp)
        (work / "chunks.inc").write_text(structs + ranges + budget)
        flags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", work, Path(__file__).with_suffix(".c"),
                        "-o", work / "test"], check=True)
        subprocess.run([work / "test"], check=True, timeout=20)


if __name__ == "__main__":
    main()
