#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compile the actual PC5 descriptor encoder against an independent driver model."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    src = Path(sys.argv[1]) / "libs/vkd3d"
    resource = (src / "resource.c").read_text()
    header = (src / "vkd3d_private.h").read_text()
    state = (src / "state.c").read_text()
    assert resource.count("vkd3d_pc5_buffer_descriptor(device, VK_DESCRIPTOR_TYPE_") == 5
    counter = resource.index("addr_info.address = counter_resource->res.va + desc->Buffer.CounterOffsetInBytes;")
    assert resource.index("addr_info.range = 4;", counter) < resource.index(
        "vkd3d_pc5_buffer_descriptor(device, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER", counter)
    first = resource.index("static unsigned int vkd3d_pc5_texel_stride(")
    stop = resource.index("void d3d12_desc_create_cbv_embedded(", first)
    setup = state.index("        /* The deferred Wine path")
    end = state.index("\n    }", setup)
    members = header.index("    bool pc5_native_buffers;")
    with tempfile.TemporaryDirectory(prefix="pc5-buffer-") as tmp:
        work = Path(tmp)
        (work / "encoder.inc").write_text(resource[first:stop])
        (work / "eligibility.inc").write_text(state[setup:end])
        (work / "members.inc").write_text(header[members:header.index("\n};", members)])
        flags = shlex.split(os.getenv("CFLAGS", "-O3"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                        *flags, "-pthread", "-I", work, Path(__file__).with_suffix(".c"), "-o", work / "native"],
                       check=True, timeout=30)
        subprocess.run([work / "native"], check=True, timeout=12)


if __name__ == "__main__":
    main()
