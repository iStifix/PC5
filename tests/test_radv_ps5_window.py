#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the 32-bit PS5 window allocator, admission and BO error quotas."""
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
    vk = Path(sys.argv[1]) / "src/amd/vulkan"
    ps5 = vk / "winsys/ps5"
    platform = (ps5 / "radv_ps5_platform.c").read_text()
    bo = (ps5 / "radv_ps5_bo.c").read_text()
    batch = (ps5 / "radv_ps5_batch.h").read_text()
    flags = (vk / "radv_radeon_winsys.h").read_text()
    assert "const bool reusable = ordinary && !window32" in bo
    assert "bo->reusable = reusable && bo->memory.physical >= 0 && !bo->memory.blocks;" in bo
    for stage in ("object", "sparse_object", "sparse_va", "import_object"):
        assert f'return radv_ps5_bo_failure("{stage}"' in bo
    assert 'return radv_ps5_bo_failure(replayable ? "replay" : window32 ? "window" : "backing"' in bo
    with tempfile.TemporaryDirectory(prefix="pc5-window-") as tmp:
        out = Path(tmp)
        (out / "batch.inc").write_text(
            section(batch, "struct radv_ps5_map_item {", "/* Initialize before publishing"))
        (out / "window.inc").write_text(
            section(flags, "enum radeon_bo_domain {", "enum radeon_ctx_priority {") +
            section(flags, "enum {\n   RADV_BO_PRIORITY_APPLICATION_MAX", "\n};") + "\n};\n" +
            section(platform, "static bool\nradv_ps5_window_contains(", "\n}") + "\n}\n" +
            section(platform, "static bool\nradv_ps5_blocks_give(", "\n}") + "\n}\n" +
            section(platform, "static inline bool\nradv_ps5_extent_shortage(", "\n#endif") + "\n" +
            section(platform, "bool\nradv_ps5_memory_alloc_window_blocks(", "\n}") + "\n}\n" +
            section(platform, "void\nradv_ps5_memory_free(", "\n}") + "\n}\n" +
            section(bo, "static bool\nradv_ps5_window_private(", "\n}") + "\n}\n" +
            section(bo, "static __attribute__((cold, noinline)) VkResult\nradv_ps5_bo_failure(", "\n}") + "\n}\n")
        (out / "gate.inc").write_text(section(bo, "   /* A request larger than one hardware page", "#endif"))
        exe = out / "window"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", "-I", out, "-I", ps5,
                        Path(__file__).with_suffix(".c"), "-o", exe], check=True)
        result = subprocess.run([exe], timeout=25, capture_output=True, text=True)
        if result.returncode:
            sys.exit(result.stderr or f"window test exited with {result.returncode}")
        windows = [dict(field.split("=", 1) for field in line.split()[1:])
                   for line in result.stderr.splitlines() if line.startswith("radv/ps5: window32=")]
        assert all(int(row["budget_us"]) <= 500000 for row in windows)
        assert any(row["stage"] == "deadline" and row["blocks"] == "512" for row in windows)
        assert any(row["stage"] == "success" and row["blocks"] == "1025" and row["groups"] == "64"
                   and row["mapped"] == "1024" and row["page_level"] == "1" for row in windows)
        assert any(row["stage"] == "success" and row["us"] == "307500"
                   and 307500 <= int(row["budget_us"]) <= 500000 for row in windows)
        assert any(row["stage"] == "batch" and row["held"] == "0" for row in windows)
        assert any(row["stage"] == "changed" and row["held"] == "16" for row in windows)
        assert any(row["stage"] == "headroom" and row["groups"] == "64" for row in windows)
        records = [line for line in result.stderr.splitlines() if "bo_failure stage=" in line]
        assert len(records) == 64
        for stage in ("object", "sparse_va", "window", "backing"):
            assert sum(f"stage={stage} " in line for line in records) == 16
        assert any("flags=0x143 priority=30 reclaim=2" in line for line in records)
        print(result.stdout.strip())


if __name__ == "__main__":
    main()
