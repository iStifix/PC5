#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare the PS5 ring against an exhaustive overlap scan and race queue initialization."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def section(src, begin, end):
    start = src.index(begin)
    return src[start:src.index(end, start)]


def main():
    ps5 = Path(sys.argv[1]) / "src/amd/vulkan/winsys/ps5"
    header = (ps5 / "radv_ps5_winsys.h").read_text()
    ws = (ps5 / "radv_ps5_winsys.c").read_text()
    cs = (ps5 / "radv_ps5_cs.c").read_text()
    ring = section(cs, "static void\nradv_ps5_queue_retire(", "/* A submission walks the recorded buffers")
    # Count reads of overlap candidates without changing the claim/retire decisions.
    visit = "const struct radv_ps5_in_flight *const record ="
    assert ring.count(visit) == 1
    publish = section(ws, "__atomic_store_n(&radv_ps5_queue_instance,", "\n}")
    lookup = section(ws, "struct radv_ps5_queue *\nradv_ps5_queue_get(", "static void\nradv_ps5_trace_report(")
    assert "__ATOMIC_RELEASE" in publish and "__ATOMIC_ACQUIRE" in lookup
    with tempfile.TemporaryDirectory(prefix="pc5-ring-") as tmp:
        out = Path(tmp)
        (out / "record.inc").write_text(section(header, "#define RADV_PS5_RING_BYTES", "/* The GPU queue,"))
        (out / "ring.inc").write_text(ring.replace(visit, "++visits;\n         " + visit))
        (out / "publish.inc").write_text(publish + "\n")
        (out / "lookup.inc").write_text(lookup)
        exe = out / "test"
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", *flags,
                        "-UNDEBUG", "-pthread", "-I", out, Path(__file__).with_suffix(".c"), "-o", exe],
                       check=True, timeout=30)
        subprocess.run([exe, "failed-init"], check=True, timeout=10)
        subprocess.run([exe], check=True, timeout=30)


if __name__ == "__main__":
    main()
