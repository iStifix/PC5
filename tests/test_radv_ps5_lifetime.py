#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build the PS5 BO lifetime code and ACO selection paths against host fixtures."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile


def section(src, start, stop):
    i = src.index(start)
    return src[i:src.index(stop, i)]


def main():
    amd = Path(sys.argv[1]) / "src/amd"
    bo = (amd / "vulkan/winsys/ps5/radv_ps5_bo.c").read_text()
    compiler = amd / "compiler"
    epilog = (compiler / "instruction_selection/aco_select_ps_epilog.cpp").read_text()
    ir = (compiler / "aco_ir.cpp").read_text()
    asm = (compiler / "aco_assembler.cpp").read_text()
    with tempfile.TemporaryDirectory(prefix="pc5-life-") as folder:
        out = Path(folder)
        (out / "buffers.inc").write_text(
            section(bo, "uint64_t radv_ps5_allocated_bytes;", "static void *\nradv_ps5_buffer_map("))
        (out / "hazards.inc").write_text(
            section(ir, "   program->gfx_level = options->gfx_level;", "   program->wave_size =") +
            section(ir, "   if (program->gfx_level >= GFX12) {\n      /* Same as GFX11,", "   program->wgp_mode =") +
            section(asm, "      const bool change_prefetch =", "      if (change_prefetch)") +
            "   return change_prefetch;\n")
        (out / "color.inc").write_text(
            section(epilog, "         const uint8_t cb_idx = einfo->color_map[i];",
                    "         if (export_fs_mrt_color(") + "         result[i] = col_type;\n")
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        exe = out / "test"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-pthread", "-I", out, Path(__file__).with_suffix(".c"),
                        "-o", exe], check=True)
        subprocess.run([exe], timeout=20, check=True)


if __name__ == "__main__":
    main()
