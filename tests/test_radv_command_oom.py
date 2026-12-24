#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fail each command allocation, including partial pool, trace and DMA ownership."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def function(text, name):
    start = text.index(name)
    return text[start:text.index("\n}", start) + 2]


def main():
    root = Path(sys.argv[1]) / "src"
    radv = root / "amd/vulkan"
    cmd = (radv / "radv_cmd_buffer.c").read_text()
    cs = (radv / "radv_cs.c").read_text()
    queue = (radv / "radv_shader.c").read_text()
    pool = (root / "vulkan/runtime/vk_command_pool.c").read_text()
    sets = (root / "util/set.c").read_text()
    rra = (radv / "layers/radv_rra_layer.c").read_text()
    trace = (radv / "tools/radv_rra.c").read_text()
    assert "struct set accel_struct_buffers;" in (radv / "radv_cmd_buffer.h").read_text()
    assert "_mesa_pointer_set_create(" not in function(cmd, "static VkResult\nradv_create_cmd_buffer(")
    start = rra.index("   if (data->size < size) {")
    stop = rra.index("   VkBufferCopy2 region", start)
    snippets = [
        function(sets, "void\n_mesa_set_init("),
        function(sets, "void\n_mesa_pointer_set_init("),
        function(cs, "VkResult\nradv_create_cmd_stream("),
        function(cs, "void\nradv_destroy_cmd_stream("),
        function(trace, "void\nradv_radv_rra_accel_struct_buffer_ref("),
        function(trace, "void\nradv_rra_accel_struct_buffer_unref("),
        "static void track(struct radv_cmd_buffer *cmd_buffer, struct radv_rra_accel_struct_data *data, uint64_t size) {",
        "   struct radv_device *device = radv_cmd_buffer_device(cmd_buffer);",
        "   VkDevice _device = radv_device_to_handle(device); bool can_be_tlas = true;",
        rra[start:stop], "}",
        function(cmd, "static void\nradv_destroy_msrtss_transients(struct radv_cmd_buffer *cmd_buffer)\n{"),
        function(cmd, "static void\nradv_destroy_cmd_buffer("),
        function(cmd, "static VkResult\nradv_create_cmd_buffer("),
        function(pool, "VKAPI_ATTR VkResult VKAPI_CALL\nvk_common_AllocateCommandBuffers("),
        function(queue, "VkResult\nradv_init_shader_upload_queue("),
        function(queue, "void\nradv_destroy_shader_upload_queue("),
    ]
    with tempfile.TemporaryDirectory(prefix="pc5-command-oom-") as tmp:
        work = Path(tmp)
        (work / "owners.inc").write_text("\n".join(snippets))
        subprocess.run([os.getenv("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                        "-Wno-unused-parameter", *shlex.split(os.getenv("CFLAGS", "-O2")),
                        "-UNDEBUG", "-I", work, "-I", root, "-I", root.parent / "include",
                        Path(__file__).with_suffix(".c"), "-o", work / "owners"], check=True, timeout=25)
        subprocess.run([work / "owners"], check=True, timeout=8)


if __name__ == "__main__":
    main()
