#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise VKD3D allocator ownership, reset failures and command buffer retention."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def function(src, signature):
    start = src.index(signature)
    return src[start:src.index("\n}", start) + 2] + "\n"


def main():
    root = Path(sys.argv[1]) / "libs"
    src = (root / "vkd3d/command.c").read_text()
    hdr = (root / "vkd3d/vkd3d_private.h").read_text()
    assert "VK_DEVICE_PFN(vkTrimCommandPool)" in (root / "vkd3d/vulkan_procs.h").read_text()
    reserve = function((root / "vkd3d-common/memory.c").read_text(), "bool vkd3d_array_reserve(")
    pool = function(hdr, "struct d3d12_command_allocator_command_pool\n").rstrip() + ";\n"
    calls = "".join(function(src, name) for name in (
        "static VkCommandBuffer d3d12_command_allocator_allocate_vk_command_buffer(",
        "static void vkd3d_pc5_abort_begin(",
        "static HRESULT d3d12_command_allocator_reset_command_pool(",
        "static void d3d12_command_allocator_free_command_buffer(",
        "static void d3d12_command_allocator_free_command_pool("))
    reset = function(src, "static HRESULT STDMETHODCALLTYPE d3d12_command_allocator_Reset(")
    assert reset.index("list->is_recording") < reset.index("internal_refs =") < reset.index("reset_command_pool(")
    reset = reset[:reset.index("    /* Return scratch buffers")] + "    return S_OK;\n}\n"
    record = function(src, "static HRESULT d3d12_command_allocator_allocate_command_buffer(")
    assert record.index("list->submit_allocator = NULL;") < record.index("memset(&list->cmd")
    assert "list->submit_allocator = list->is_valid ? list->allocator : NULL;" in src
    assert "vkd3d_array_reserve" not in function(src, "static HRESULT d3d12_command_allocator_reset_command_pool(")
    assert "pool->pending." not in src and "pool->recycled." not in src
    assert src.count("vkd3d_pc5_abort_begin(") == 7
    assert src.count("if (FAILED(d3d12_command_allocator_allocate_init_post_indirect_command_buffer(") == 5
    assert src.count("if (!d3d12_command_list_copy_queue_fallback(list))") == 10
    destroy = function(src, "static ULONG d3d12_command_allocator_dec_ref(struct d3d12_command_allocator *allocator)\n")
    guard = destroy.index("        if ((vkd3d_config_flags & VKD3D_CONFIG_FLAG_RECYCLE_COMMAND_POOLS)")
    condition = destroy[guard:destroy.index("\n        {", guard)]
    first = destroy.index("                    if (allocator->primary_pool.count)")
    last = destroy.index("                    /* Don't bother recycling", first)
    publish = condition + "\n        {\n" + destroy[first:last] + "        }\n"
    init = function(src, "static HRESULT d3d12_command_allocator_init(")
    fallback = init.index("&allocator->fallback_pool.vk_command_pool))) < 0)")
    failure = init[init.index("        {", fallback):init.index("\n        }", fallback) + 10]
    with tempfile.TemporaryDirectory(prefix="pc5-pool-") as tmp:
        folder = Path(tmp)
        (folder / "pool.inc").write_text(pool)
        (folder / "functions.inc").write_text(reserve + calls + reset.replace("    size_t i, j;\n", ""))
        (folder / "publish.inc").write_text(publish)
        (folder / "failure.inc").write_text(failure + "\n")
        flags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        exe = folder / "test"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", folder, "-I", root / "vkd3d", Path(__file__).with_suffix(".c"),
                        "-o", exe], check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=15)


if __name__ == "__main__":
    main()
