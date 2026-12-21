#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the actual sparse compactor, tile update and descriptor initialization."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile


def function(src, signature):
    start = src.index(signature)
    return src[start:src.index("\n}", start) + 2] + "\n"


def main():
    src = Path(sys.argv[1]) / "libs/vkd3d"
    header = (src / "vkd3d_private.h").read_text()
    cmd = (src / "command.c").read_text()
    resource = (src / "resource.c").read_text()
    submit = function(cmd, "static void d3d12_command_queue_bind_sparse(")
    assert submit.index("register_sparse_hazard(") < submit.index("compact_sparse_bind_ranges(")
    assert "vkd3d_free(bind_infos)" not in submit and "vkd3d_free(bind_ranges)" not in submit
    assert "vkd3d_free(submission.bind_sparse.bind_infos);" in cmd
    types = header[header.index("enum vkd3d_sparse_memory_bind_mode\n"):
                   header.index("struct d3d12_command_queue_submission_wait\n")]
    compact = function(cmd, "static unsigned int vkd3d_compact_sparse_bind_ranges(")
    update = function(cmd, "static void STDMETHODCALLTYPE d3d12_command_queue_UpdateTileMappings(")
    init = function(resource, "static void d3d12_descriptor_heap_zero_initialize(")
    with tempfile.TemporaryDirectory(prefix="pc5-transient-") as tmp:
        folder = Path(tmp)
        (folder / "types.inc").write_text(types)
        (folder / "functions.inc").write_text(compact + update + init)
        flags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        exe = folder / "test"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", *flags,
                        "-UNDEBUG", "-I", folder, Path(__file__).with_suffix(".c"), "-o", exe],
                       check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=15)


if __name__ == "__main__":
    main()
