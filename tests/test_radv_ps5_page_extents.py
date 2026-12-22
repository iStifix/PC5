#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise private layout admission and fragmented allocations through R106."""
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
        image = [line for line in result.stderr.splitlines() if "page_tail bytes=2097152 blocks=2 " in line]
        for failed in (0, 1):
            assert sum(f"reserve_failed={failed} failed={failed} rc=0 " in line and
                       "direct=2097152 flex=0 reserve_need=524288" in line for line in image) == 2
        assert sum("split refused bytes=2097152 direct=2097152 blocks=2 map_failed=0 " in line and
                   "stage=6 " in line for line in result.stderr.splitlines()) == 2
        small = [line for line in result.stderr.splitlines() if "page_tail bytes=1048576 " in line]
        assert sum("blocks=4 page_level=1" in line and "reserve_failed=0 failed=0" in line and
                   "first_align=65536" in line and "direct=1048576 flex=0 reserve_need=524288" in line
                   for line in small) >= 2
        assert any("reserve_failed=1 failed=1" in line and "direct=1048576 flex=0 reserve_need=524288" in line
                   for line in small)
        assert any("reserve_failed=0 failed=0" in line and "direct=999424 flex=49152 reserve_need=524288" in line
                   for line in small)
        assert any("split refused bytes=1048576 direct=0 blocks=0 map_failed=0 align=65536 first=999424 rc=0" in line
                   and "stage=7 " in line for line in result.stderr.splitlines())
        tails = [line for line in result.stderr.splitlines() if "page_tail bytes=8388608 " in line]
        assert any("reserve_failed=1 failed=1 rc=0x8002000c" in line and
                   "direct=1015808 flex=7372800 reserve_need=524288" in line for line in tails)
        assert any("reserve_failed=0 failed=0" in line and
                   "plan=1 fit=8388608 direct=0 flex=8388608 reserve_need=524288" in line for line in tails)
        for failed in (0, 1):
            assert any(f"reserve_failed={failed} failed={failed}" in line and
                       "plan=2 fit=7503872 direct=884736 flex=7503872 reserve_need=524288" in line for line in tails)
        native = [line for line in result.stderr.splitlines() if "page_tail bytes=16777216 " in line]
        assert any("failed=0 rc=0 " in line and "races=1 reprobes=1 shrinks=0 stale=1" in line for line in native)
        assert any("failed=0 rc=0 " in line and "races=3 reprobes=3 shrinks=3 stale=0" in line for line in native)
        refused = [line for line in result.stderr.splitlines() if "split refused bytes=16777216 " in line]
        assert any("direct=12271616 blocks=212 " in line and "first=196608 rc=0x80020023" in line and
                   "stage=2 last_align=16384 last_extent=196608 last_request=16384" in line and
                   "last_skip=0 races=5 reprobes=4 shrinks=3 stale=0" in line for line in refused)
        assert any("direct=10698752 blocks=325 " in line and "stage=2 last_align=16384" in line and
                   "last_skip=0 races=2 reprobes=1 shrinks=0 stale=1" in line for line in refused)
        assert any("stage=1 last_align=16384 last_extent=0 last_request=0" in line and
                   "races=0 reprobes=1 shrinks=0" in line for line in refused)
        assert any("timeout=1 " in line and "stage=5 " in line for line in refused)
        assert any("stage=6 " in line and "require_direct=1 flex=0" in line for line in refused)


if __name__ == "__main__":
    main()
