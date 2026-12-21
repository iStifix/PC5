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
    cs = (amd / "vulkan/winsys/ps5/radv_ps5_cs.c").read_text()
    flags_src = (amd / "vulkan/radv_radeon_winsys.h").read_text()
    assert "radv_ps5_bo_report(ns);" in section(cs, "static void\nradv_ps5_hw_report(", "\n}")
    compiler = amd / "compiler"
    epilog = (compiler / "instruction_selection/aco_select_ps_epilog.cpp").read_text()
    ir = (compiler / "aco_ir.cpp").read_text()
    asm = (compiler / "aco_assembler.cpp").read_text()
    with tempfile.TemporaryDirectory(prefix="pc5-life-") as folder:
        out = Path(folder)
        (out / "domains.inc").write_text(
            section(flags_src, "enum radeon_bo_domain {", "enum radeon_ctx_priority {") +
            section(flags_src, "enum {\n   RADV_BO_PRIORITY_APPLICATION_MAX", "\n};") + "\n};\n")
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
        result = subprocess.run([exe], timeout=20, stderr=subprocess.PIPE, text=True)
        if result.returncode:
            sys.exit(result.stderr or f"lifetime test exited with {result.returncode}")
        records = [line for line in result.stderr.splitlines() if "bo_usage ns=" in line]
        assert records == [
            "radv/ps5: bo_usage ns=1 driver=2162688 direct=2080768 flex=81920 "
            "live_direct_only=16384 live_window=32768 live_other=1081344 retained=1032192",
            "radv/ps5: bo_usage ns=2000000001 driver=2162688 direct=2080768 flex=81920 "
            "live_direct_only=0 live_window=0 live_other=0 retained=2162688",
        ], records
        reserve = [line for line in result.stderr.splitlines() if "upload_reserve pages=" in line]
        assert reserve[0] == reserve[-1] == "radv/ps5: upload_reserve pages=64 used=0 hits=0"
        assert "radv/ps5: upload_reserve pages=64 used=64 hits=64" in reserve
        assert [int(line.rsplit("=", 1)[1]) for line in reserve] == [
            0, 1, 2, 3, 4, 8, 16, 32, 64, 128, 256, 512, 1024, 0]


if __name__ == "__main__":
    main()
