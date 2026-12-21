#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check arena reuse and the shared runtime command pool against actual Mesa lists."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def section(source, start, end):
    i = source.index(start)
    return source[i:source.index(end, i)]


def main():
    mesa = Path(sys.argv[1])
    vk = mesa / "src/amd/vulkan"
    runtime = mesa / "src/vulkan/runtime"
    shader = (vk / "radv_shader.c").read_text()
    header = (vk / "radv_shader.h").read_text()
    constants = (vk / "radv_constants.h").read_text()
    pool = (runtime / "vk_command_pool.c").read_text()
    counters = (vk / "winsys/ps5/radv_ps5_cs.c").read_text()
    assert "arenas=%u cmd_drop=%llu cmd_trim=%llu shader_fit=%llu shader_fit_kib=%llu shader_grow=%llu" in counters
    assert "vk_common_device_entrypoints" in (vk / "radv_device.c").read_text()
    with tempfile.TemporaryDirectory(prefix="radv-storage-") as tmp:
        out = Path(tmp)
        (out / "defs.inc").write_text(
            section(constants, "#define RADV_SHADER_ALLOC_ALIGNMENT", "#define PERF_CTR_MAX_PASSES") +
            section(header, "enum radv_shader_arena_type {", "struct radv_serialized_shader_arena_block {") +
            section((vk / "radv_radeon_winsys.h").read_text(), "enum radeon_bo_domain {", "enum radeon_ctx_priority {"))
        (out / "arena.inc").write_text(
            section(shader, "static unsigned\nget_size_class(", "VkResult\nradv_shader_wait_for_upload(") +
            section(shader, "static struct radv_shader_arena *\nradv_create_shader_arena(",
                    "union radv_shader_arena_block *\nradv_replay_shader_arena_block("))
        split = pool.index("#if defined(RADV_PS5) && defined(__PROSPERO__)\nextern unsigned radv_ps5_cs_pressure;")
        (out / "pool.inc").write_text(
            section(pool, "static bool\nshould_recycle_command_buffers(", "VkResult MUST_CHECK\nvk_command_pool_init(") +
            pool[split:])
        exe = out / "storage"
        flags = shlex.split(os.environ.get("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                        "-Wno-unused-parameter", *flags, "-UNDEBUG", "-I", mesa / "src", "-I", mesa / "include",
                        "-I", out, "-pthread", Path(__file__).with_suffix(".c"), "-o", exe], check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=15)


if __name__ == "__main__":
    main()
