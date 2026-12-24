#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare PS5 and generic RADV state emission with the same instrumented packet sinks."""
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile


def function(text, name):
    start = text.index("\n" + name + "(")
    return text[text.rindex("\n", 0, start) + 1:text.index("\n}", start) + 2] + "\n"


def check_order(body, *calls):
    start = 0
    for call in calls:
        start = body.index(call + "(", start) + len(call) + 1


def main():
    root = Path(sys.argv[1]) / "src/amd/vulkan"
    src = (root / "radv_cmd_buffer.c").read_text()
    hdr = (root / "radv_cmd_buffer.h").read_text()
    check_order(function(src, "radv_before_draw"), "radv_emit_all_graphics_states",
                "radv_upload_graphics_shader_descriptors", "radv_emit_cache_flush", "radv_emit_graphics_prefetch")
    check_order(function(src, "radv_before_taskmesh_draw"), "radv_emit_all_graphics_states",
                "radv_flush_descriptors", "radv_flush_descriptor_heaps", "radv_flush_dynamic_descriptors",
                "radv_flush_constants", "radv_emit_cache_flush", "radv_gang_cache_flush")
    check_order(function(src, "radv_upload_graphics_shader_descriptors"),
                "radv_flush_vertex_descriptors", "radv_flush_streamout_descriptors")
    declarations = hdr[hdr.index("enum radv_dynamic_state_bits {"):hdr.index("enum radv_cmd_flush_bits {")]
    dynamic = function(src, "radv_get_needed_dynamic_states")
    shader = function(src, "radv_emit_shaders_state")
    pending = function(src, "radv_emit_pending_graphics_states")
    draw = function(src, "radv_emit_all_graphics_states")
    assert draw.count("radv_emit_draw_registers(") == 1
    assert "RADV_PS5" not in pending and "RADV_PS5" not in shader
    # Keep the actual state decision tree, including the nested shader and
    # tessellation paths. Replace individual GPU packet writers with distinct
    # event numbers, preserving both ordering and repeated writes.
    sinks = sorted(set(re.findall(r"\b(radv_(?:emit_\w+|gfx12_emit_hiz_wa_full|bind_ps_epilog|"
                                  r"update_guardband_raster_prim))\(cmd_buffer\);", pending + shader)))
    sinks.remove("radv_emit_shaders_state")
    assert len(sinks) >= 35
    events = "".join(f"#define {name}(cmd) record((cmd), {i})\n" for i, name in enumerate(sinks, 1))
    events += f"#define INDEX_EVENT {sinks.index('radv_emit_index_buffer') + 1}\n"
    events += f"#define SCISSOR_EVENT {sinks.index('radv_emit_scissor_state') + 1}\n"
    assert pending.count("\n{\n") == 1
    pending = pending.replace("\n{\n", "\n{\n   ++cmd_buffer->validated;\n")
    with tempfile.TemporaryDirectory(prefix="pc5-clean-draw-") as tmp:
        out = Path(tmp)
        (out / "states.inc").write_text(declarations + events)
        (out / "validation.inc").write_text(dynamic + shader + pending)
        (out / "draw.inc").write_text(draw)
        flags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        exe = out / "draw"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-URADV_PS5", "-I", out, Path(__file__).with_suffix(".c"),
                        "-o", exe], check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=6)


if __name__ == "__main__":
    main()
