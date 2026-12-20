#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the real RADV upload, ownership, serialization and replay paths with host arenas."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def function(source, name):
    start = source.index("\n" + name + "(")
    return source[source.rindex("\n", 0, start):source.index("\n}", start) + 2]


def main():
    mesa = Path(sys.argv[1]).resolve()
    radv = mesa / "src/amd/vulkan"
    header = (radv / "radv_shader.h").read_text()
    shader = (radv / "radv_shader.c").read_text()
    cache = (radv / "radv_pipeline_cache.c").read_text()
    rt = (radv / "radv_pipeline_rt.c").read_text()
    with tempfile.TemporaryDirectory(prefix="pc5-arena-") as tmp:
        root = Path(tmp)
        (root / "types.inc").write_text("\n".join((
            header[header.index("enum radv_shader_binary_type {"):header.index("struct radv_shader_part_binary {")],
            header[header.index("enum radv_shader_arena_type {"):header.index("struct radv_shader_free_list {")],
            header[header.index("struct radv_shader_debug_info {"):header.index("struct radv_shader_part {")],
        )))
        (root / "paths.inc").write_text("\n".join((
            shader[shader.index("struct radv_shader_binary_layout {"):
                   shader.index("static VkResult\nradv_shader_dma_resize_upload_buf")],
            function(shader, "radv_shader_upload"),
            function(shader, "radv_shader_reupload"),
            function(cache, "radv_shader_binary_valid"),
            function(cache, "serialize_shader_debug_info"),
            function(cache, "radv_shader_serialize"),
            function(cache, "radv_shader_destroy"),
            function(rt, "radv_rt_init_capture_replay"),
        )))
        flags = [os.getenv("CC", "cc"), "-std=gnu11", "-DHAVE_ENDIAN_H", "-Wall", "-Wextra", "-Werror",
                 *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", "-I", root, "-I", mesa / "src",
                 "-I", mesa / "include"]
        subprocess.run([*flags, "-Wno-sign-compare", "-c", mesa / "src/util/blob.c",
                        "-o", root / "blob.o"], check=True)
        for mode in ("-URADV_PS5", "-DRADV_PS5"):
            binary = root / "arena"
            subprocess.run([*flags, mode, "-Wno-unused-parameter", Path(__file__).with_suffix(".c"),
                            root / "blob.o", "-o", binary], check=True)
            subprocess.run([binary], check=True, timeout=10)


if __name__ == "__main__":
    main()
