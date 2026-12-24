#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Test the real RADV split submit loop against instrumented AGC callbacks."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    mesa = Path(sys.argv[1]).resolve()
    ps5 = mesa / "src/amd/vulkan/winsys/ps5"
    sdk = (Path(sys.argv[2]) if len(sys.argv) > 2 else
           mesa.parents[1] / "native/ps5-payload-sdk/target/include")
    source = (ps5 / "radv_ps5_cs.c").read_text()

    def extract(start, end):
        first = source.index(start)
        return source[first:source.index(end, first)]

    counters = extract("struct radv_ps5_agc_totals {", "static void\nradv_ps5_report_agc(void)")
    submit = extract("   /* PC5_SUBMIT_DISPATCH */", "   /* If any part failed,")
    ready = extract("   uint64_t hw[5];\n   if (wait_count)", "   simple_mtx_lock(&queue->submit_lock);")
    signal = extract("   if (signal_count && !submitted && !p_atomic_read(&queue->lost))",
                     "   radv_ps5_collect_buffers(queue);")
    post = extract("   if (submitted != 0)\n      p_atomic_set(&queue->lost, 1);",
                   "      struct ps5_gpu_span *span = radv_ps5_gpu_span(count);")
    with tempfile.TemporaryDirectory(prefix="pc5-agc-") as folder:
        out = Path(folder)
        (out / "counters.inc").write_text(counters)
        (out / "submit.inc").write_text(submit + post + "   }\n#endif\n")
        (out / "ready.inc").write_text("#if !PC5_TRACE\n" + ready + signal)
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        for trace in (0, 1):
            exe = out / "agc"
            subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            *flags, "-UNDEBUG", f"-DPC5_TRACE={trace}", "-I", ps5, "-I", out,
                            "-idirafter", sdk, Path(__file__).with_suffix(".c"), "-o", exe],
                           check=True)
            subprocess.run([exe], check=True, timeout=6)


if __name__ == "__main__":
    main()
