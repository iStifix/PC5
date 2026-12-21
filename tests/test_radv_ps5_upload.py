#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the actual RADV command upload allocator against constrained window storage."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def section(text, start, end):
    at = text.index(start)
    return text[at:text.index(end, at) + len(end)]


def main():
    root = Path(sys.argv[1]) / "src/amd/vulkan"
    header = (root / "radv_cmd_buffer.h").read_text()
    winsys = (root / "radv_radeon_winsys.h").read_text()
    source = (root / "radv_cmd_buffer.c").read_text()
    reset = section(source, "static void\nradv_reset_cmd_buffer(", "\n}")
    assert (reset.index("radv_reset_cmd_stream(") < reset.index("radv_ps5_reset_storage(")
            < reset.index("list_for_each_entry_safe") < reset.index("radv_cs_add_buffer("))
    assert source.count("radv_ps5_reset_storage(cmd_buffer);") == 1
    gs = section(source, "static uint64_t\nradv_gs_compute_heap(", "\n}")
    assert gs.index("cmd_buffer->upload.ps5_gs_used = true") < gs.index("gs_compute_heap_ready = true")
    cold = source.index("static inline bool\nradv_ps5_storage_cold(")
    reset_storage = source.index("static inline void\nradv_ps5_reset_storage(", cold)
    storage = source[cold:source.index("\n}", reset_storage) + 2]
    meta = (root / "meta/radv_meta_buffer.c").read_text()
    update = section(meta, "void\nradv_update_memory(", "\n}")
    dma = (root / "radv_cp_dma.c").read_text()
    realign = section(dma, "static void\nradv_cp_dma_realign_engine(", "\n}")
    start = source.index("static bool\nradv_cmd_buffer_resize_upload_buf(")
    end = source.index("\n}", source.index("\nradv_cmd_buffer_upload_data(", start)) + 2
    with tempfile.TemporaryDirectory(prefix="pc5-upload-") as tmp:
        work = Path(tmp)
        (work / "types.inc").write_text("\n".join([
            section(winsys, "enum radeon_bo_domain {", "\n};"),
            section(winsys, "enum radeon_bo_flag {", "\n};"),
            section(header, "struct radv_cmd_buffer_upload {", "\n};"),
        ]))
        (work / "upload.inc").write_text("\n".join([storage, source[start:end], update, realign, ""]))
        flags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", *flags, "-UNDEBUG",
                        "-I", work, "-I", root / "winsys/ps5", Path(__file__).with_suffix(".c"), "-o", work / "test"],
                       timeout=30, check=True)
        subprocess.run([work / "test"], timeout=15, check=True)


if __name__ == "__main__":
    main()
