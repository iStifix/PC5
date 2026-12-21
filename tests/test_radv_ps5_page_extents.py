#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise private layout admission and fragmented allocations through R101."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    ps5 = Path(sys.argv[1]) / "src/amd/vulkan/winsys/ps5"
    source = (ps5 / "radv_ps5_platform.c").read_text()
    bo = (ps5 / "radv_ps5_bo.c").read_text()
    flags = (ps5.parent.parent / "radv_radeon_winsys.h").read_text()
    start = source.index("#define RADV_PS5_MAX_BLOCKS")
    end = source.index("bool\nradv_ps5_memory_alloc(", start)
    assert "radv_ps5_page_headroom" in source[start:end]
    gate = bo.index("static bool\nradv_ps5_private_page_layout(")
    assert "ordinary && radv_ps5_private_page_layout(flags)" in bo
    enum = flags.index("enum radeon_bo_flag {")
    with tempfile.TemporaryDirectory(prefix="pc5-page-extents-") as tmp:
        folder = Path(tmp)
        (folder / "page_extents.inc").write_text(
            flags[enum:flags.index("\n};", enum) + 3] + "\n" +
            bo[gate:bo.index("\n}", gate) + 2] + "\n" + source[start:end])
        flags = shlex.split(os.environ.get("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", *flags,
                        "-UNDEBUG", "-I", ps5, "-I", folder, Path(__file__).with_suffix(".c"), "-o", folder / "test"],
                       check=True, timeout=30)
        result = subprocess.run([folder / "test"], stderr=subprocess.PIPE, text=True, timeout=15)
        if result.returncode:
            sys.exit(result.stderr or f"page extent test exited with {result.returncode}")
        tails = [line for line in result.stderr.splitlines() if "page_tail bytes=8388608 " in line]
        assert any("reserve_failed=1 failed=1 rc=0x8002000c" in line and
                   "direct=1015808 flex=7372800 reserve_need=524288" in line for line in tails)
        assert any("reserve_failed=0 failed=0" in line and
                   "plan=1 fit=8388608 direct=0 flex=8388608 reserve_need=524288" in line for line in tails)
        for failed in (0, 1):
            assert any(f"reserve_failed={failed} failed={failed}" in line and
                       "plan=2 fit=7503872 direct=884736 flex=7503872 reserve_need=524288" in line for line in tails)


if __name__ == "__main__":
    main()
