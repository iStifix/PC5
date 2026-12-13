#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run RADV's cache reader with Mesa's real blob reader and controlled GPU allocation failures."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def function(source, name):
    start = source.index(name + "(")
    return source[start:source.index("\n}", start) + 2]


def main():
    mesa = Path(sys.argv[1]).resolve()
    vulkan = mesa / "src/amd/vulkan"
    cache = (vulkan / "radv_pipeline_cache.c").read_text()
    shader = (vulkan / "radv_shader.c").read_text()
    graphics = (vulkan / "radv_pipeline_graphics.c").read_text()
    assert "if (!state->ia)" in function(graphics, "radv_pipeline_needed_dynamic_state")
    with tempfile.TemporaryDirectory(prefix="pc5-cache-") as tmp:
        root = Path(tmp)
        (root / "cache.inc").write_text("\n".join((
            shader[shader.index("struct radv_shader_binary_layout {"):
                   shader.index("static VkResult\nradv_shader_dma_resize_upload_buf")],
            "static bool radv_shader_upload(struct radv_device *d, struct radv_shader *s, "
            "const struct radv_shader_binary *b) { return radv_shader_binary_upload(d, b, s, mapped); }",
            "VkResult " + function(shader, "radv_shader_create_uncached"),
            "VkResult " + function(shader, "radv_parse_binary_debug_info"),
            "static bool " + function(cache, "radv_shader_binary_valid"),
            "struct radv_shader *" + function(cache, "radv_shader_deserialize"),
            cache[cache.index("struct radv_pipeline_cache_object {"):
                  cache.index("static bool\nradv_pipeline_cache_object_serialize")],
            "static bool " + function(cache, "radv_pipeline_cache_reject"),
            "bool " + function(cache, "radv_graphics_shader_set_valid"),
            "bool " + function(cache, "radv_graphics_pipeline_cache_search"),
            "bool " + function(cache, "radv_compute_pipeline_cache_search"),
        )))
        binary = root / "cache"
        flags = [os.getenv("CC", "cc"), "-std=gnu11", "-DHAVE_ENDIAN_H", "-Wall", "-Wextra", "-Werror",
                 *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG",
                 "-I", root, "-I", mesa / "src", "-I", mesa / "include"]
        subprocess.run([*flags, "-Wno-sign-compare", "-c", mesa / "src/util/blob.c",
                        "-o", root / "blob.o"], check=True)
        subprocess.run([*flags, "-Wno-unused-parameter", Path(__file__).with_suffix(".c"),
                        root / "blob.o", "-o", binary], check=True)
        subprocess.run([binary], check=True, timeout=10)


if __name__ == "__main__":
    main()
