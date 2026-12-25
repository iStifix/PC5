#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare actual RADV direct packet encoders with generic multi-draw and dispatch."""
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile


def function(code, name):
    begin = code.index("\n" + name + "(")
    return code[code.rindex("\n", 0, begin) + 1:code.index("\n}", begin) + 2] + "\n"


def macro(code, name):
    m = re.search(r"^#define\s+" + name + r"(?=\s|\()", code, re.M)
    assert m, name
    end = code.index("\n", m.end())
    while code[end - 1] == "\\":
        end = code.index("\n", end + 1)
    return code[m.start():end + 1]


def main():
    root = Path(sys.argv[1]) / "src/amd"
    cmd = (root / "vulkan/radv_cmd_buffer.c").read_text()
    hdr = (root / "vulkan/radv_cmd_buffer.h").read_text()
    sid = (root / "common/sid.h").read_text()
    ac = (root / "common/ac_cmdbuf.h").read_text()
    packets = "".join(macro(sid, name) for name in (
        "SI_SH_REG_OFFSET", "SI_SH_REG_END", "PKT_TYPE_S", "PKT_COUNT_S", "PKT3_IT_OPCODE_S",
        "PKT3_PREDICATE", "PKT3_SHADER_TYPE_S", "PKT3_RESET_FILTER_CAM_S", "PKT3", "PKT3_SET_SH_REG",
        "PKT3_NUM_INSTANCES", "PKT3_DRAW_INDEX_2", "PKT3_DRAW_INDEX_AUTO", "PKT3_DISPATCH_DIRECT",
        "PKT3_DISPATCH_INDIRECT", "PKT3_LOAD_SH_REG_INDEX"))
    packets += "".join(macro(ac, name) for name in ("ac_cmdbuf_begin", "ac_cmdbuf_end", "ac_cmdbuf_emit",
                                                    "__ac_cmdbuf_set_reg_seq", "ac_cmdbuf_set_sh_reg_seq",
                                                    "ac_cmdbuf_emit_64bit_pointer"))
    packets += hdr[hdr.index("struct radv_draw_info {"):hdr.index("void radv_compute_dispatch(")]
    common = "".join(function(cmd, name) for name in (
        "radv_get_vgt_index_size", "radv_handle_zero_index_buffer_bug", "radv_cs_emit_draw_packet",
        "radv_cs_emit_draw_indexed_packet", "radv_emit_userdata_vertex_internal", "radv_vertex_userdata_changed",
        "radv_emit_userdata_vertex", "radv_emit_userdata_vertex_drawid", "radv_emit_draw_packets_indexed",
        "radv_emit_direct_draw_packets", "radv_ps5_emit_single_draw", "radv_ps5_emit_direct_dispatch"))
    paths = "".join(function(cmd, name) for name in (
        "radv_before_draw", "radv_CmdDraw", "radv_CmdDrawIndexed", "radv_emit_dispatch_packets"))
    assert cmd.count("radv_before_draw(cmd_buffer, &info, 1, false, true)") == 2
    assert cmd.count("radv_ps5_emit_single_draw(cmd_buffer, &info") == 2
    with tempfile.TemporaryDirectory(prefix="pc5-draw-") as tmp:
        out = Path(tmp)
        (out / "packets.inc").write_text(packets)
        (out / "common.inc").write_text(common)
        (out / "paths.inc").write_text(paths)
        flags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        exe = out / "draw"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-Wno-unused-parameter", "-Wno-sign-compare", *flags, "-UNDEBUG", "-URADV_PS5", "-I", out,
                        Path(__file__).with_suffix(".c"), "-o", exe], check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=8)


if __name__ == "__main__":
    main()
