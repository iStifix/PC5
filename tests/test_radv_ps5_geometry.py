#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the patched Mesa geometry, pixel and CU selection with its generated register fields."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def function(source, name):
    start = source.index(name)
    return source[start:source.index("\n}", start) + 2]


def main():
    mesa = Path(sys.argv[1]).resolve()
    common = mesa / "src/amd/common"
    generated = mesa.parent / "radv-build-ps5-release/src/amd/common"
    util = (common / "ac_shader_util.c").read_text()
    gpu = (common / "ac_gpu_info.c").read_text()
    ws = (mesa / "src/amd/vulkan/winsys/ps5/radv_ps5_winsys.c").read_text()
    init = function(ws, "radv_ps5_describe_gpu(struct")
    traits = function(ws, "radv_ps5_take_gc_10_1_3_traits(struct")
    assert "info->has_gfx10_geometry_scheduler = model.gfx_level == GFX10;" in traits
    assert "info->spi_cu_en = UINT32_MAX;" in init
    with tempfile.TemporaryDirectory(prefix="pc5-geometry-") as work:
        out = Path(work)
        (out / "geometry.inc").write_text("\n".join((
            function(util, "void ac_compute_late_alloc("),
            function(util, "uint32_t ac_apply_cu_en("),
            function(gpu, "uint32_t ac_gfx103_get_cu_mask_ps("))))
        binary = out / "geometry"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", "-I", out,
                        "-I", generated, str(Path(__file__).with_suffix(".c")), "-o", binary], check=True)
        subprocess.run([binary], check=True, timeout=10)


if __name__ == "__main__":
    main()
