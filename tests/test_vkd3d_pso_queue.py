#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the VKD3D disk worker and graphics creation failure cleanup on the host."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile


def section(src, left, right):
    first = src.index(left)
    return src[first:src.index(right, first)]


def main():
    root = Path(sys.argv[1]) / "libs/vkd3d"
    hdr = (root / "vkd3d_private.h").read_text()
    src = (root / "cache.c").read_text()
    state = (root / "state.c").read_text()
    types = section(hdr, "struct vkd3d_pipeline_library_disk_cache_item\n", "struct d3d12_pipeline_library\n")
    enqueue = section(src, "HRESULT vkd3d_pipeline_library_store_pipeline_to_disk_cache(", "\n}") + "\n}\n"
    worker = section(src, "static void *vkd3d_pipeline_library_disk_thread_main(void *userarg)\n{", "\n}") + "\n}\n"
    stop = section(src, "void vkd3d_pipeline_library_flush_disk_cache(", "\n}") + "\n}\n"
    assert "vkd3d_array_reserve" not in worker + enqueue and "memcpy(" not in worker
    assert "d3d12_pipeline_state_inc_ref(pipeline_state);" in src
    failure = section(state[state.index("HRESULT d3d12_pipeline_state_create("):],
                      "        d3d12_pipeline_state_destroy_shader_modules(object, device);",
                      "        VK_CALL(vkDestroyPipelineCache(")
    with tempfile.TemporaryDirectory(prefix="pc5-pso-") as tmp:
        folder = Path(tmp)
        (folder / "types.inc").write_text(types)
        (folder / "queue.inc").write_text(enqueue + worker + stop)
        (folder / "cleanup.inc").write_text(failure)
        flags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        exe = folder / "test"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-pthread", "-UNDEBUG", "-I", folder, Path(__file__).with_suffix(".c"),
                        "-o", exe], check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=15)


if __name__ == "__main__":
    main()
