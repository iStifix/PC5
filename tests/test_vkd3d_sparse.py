#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the patched VKD3D heap, chunk fallback and sparse update paths."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def section(src, start, stop):
    begin = src.index(start)
    return src[begin:src.index(stop, begin)]


def function(src, start):
    return section(src, start, "\n}") + "\n}\n"


def main():
    root = Path(sys.argv[1]) / "libs/vkd3d"
    mem = (root / "memory.c").read_text()
    header = (root / "vkd3d_private.h").read_text()
    resource = (root / "resource.c").read_text()
    heap = (root / "heap.c").read_text()
    cmd = (root / "command.c").read_text()
    # The other callers, including scratch and committed buffers, never opt in.
    for src, name, count in ((resource, "allocate_info", 1), ((root / "device.c").read_text(), "alloc_info", 2)):
        calls = src.split(f"struct vkd3d_allocate_heap_memory_info {name};")
        assert len(calls) == count + 1
        for call in calls[1:]:
            init = call[:call.index("vkd3d_allocate_heap_memory(")]
            assert f"memset(&{name}, 0, sizeof({name}))" in init and "sparse_type_mask" not in init
    # An ordinary global buffer still needs to support the selected backing.
    allocation = function(mem, "static HRESULT vkd3d_memory_allocation_init(")
    assert "memory_requirements.memoryTypeBits &= info->memory_requirements.memoryTypeBits;" in allocation
    assert "type_mask = memory_requirements.memoryTypeBits;" in allocation

    with tempfile.TemporaryDirectory(prefix="pc5-vkd3d-sparse-") as tmp:
        folder = Path(tmp)
        (folder / "types.inc").write_text(
            section(header, "enum vkd3d_allocation_flag\n{", "struct vkd3d_allocate_resource_memory_info\n{") +
            function(header, "static inline bool is_cpu_accessible_system_memory_heap("))
        (folder / "probe.inc").write_text(section(resource, "    info->sparse_heap_type_mask = 0;",
                                                  "    memset(&image_info, 0, sizeof(image_info));"))
        (folder / "explicit.inc").write_text(section(heap, "    memset(&alloc_info, 0, sizeof(alloc_info));",
                                                     "    if (!(vkd3d_config_flags"))
        (folder / "chunk.inc").write_text("".join(function(mem, sig) for sig in (
            "static HRESULT vkd3d_memory_allocator_try_add_chunk(",
            "static HRESULT vkd3d_memory_allocator_try_suballocate_memory(",
            "static HRESULT vkd3d_suballocate_memory(",
            "static bool vkd3d_memory_info_allow_suballocate(")))
        (folder / "heap.inc").write_text(function(mem, "HRESULT vkd3d_allocate_heap_memory("))
        (folder / "ranges.inc").write_text(section(cmd, "        if (range_tile == 0)\n        {",
                                                   "        if (region_tile == 0)"))
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        exe = folder / "sparse"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", folder, Path(__file__).with_suffix(".c"),
                        "-o", exe], check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=10)


if __name__ == "__main__":
    main()
