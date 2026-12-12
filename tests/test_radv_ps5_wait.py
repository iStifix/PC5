#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the queue and binary sync code from RADV patch 0017 with a simulated clock.

    python3 tests/test_radv_ps5_wait.py /path/to/patched/radv-src

The host needs neither the console SDK nor a Vulkan device.
"""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def section(source, start, stop):
    i = source.index(start)
    return source[i:source.index(stop, i)]


def main():
    directory = Path(sys.argv[1]) / "src/amd/vulkan/winsys/ps5"
    header = (directory / "radv_ps5_winsys.h").read_text()
    queue = (directory / "radv_ps5_winsys.c").read_text()
    sync = (directory / "radv_ps5_sync.c").read_text()
    cs = (directory / "radv_ps5_cs.c").read_text()
    code = [
        section(header, "struct radv_ps5_progress {", "bool radv_ps5_queue_stalled"),
        section(queue, "uint64_t\nradv_ps5_queue_poll(", "/* ---"),
        section(sync, "static VkResult\nradv_ps5_wait_lost(", "const struct vk_sync_type radv_ps5_sync_type"),
        section(cs, "static void\nradv_ps5_queue_retire(", "/* Words for a submission"),
    ]
    with tempfile.TemporaryDirectory(prefix="pc5-radv-wait-") as work:
        out = Path(work)
        (out / "queue.inc").write_text("\n".join(code))
        binary = out / "wait"
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", *flags,
                        "-I", work, str(Path(__file__).with_suffix(".c")), "-o", binary], check=True)
        result = subprocess.run([binary], capture_output=True, text=True, timeout=15)
        if result.returncode:
            sys.exit(result.stderr or f"wait model exited with {result.returncode}")
        if "GPU stall wait_ms=" not in result.stderr or "GPU lost wait_ms=" not in result.stderr:
            sys.exit("Missing GPU stall diagnostics")
        if "next_started=1 next_ended=0 driver_MiB=321" not in result.stderr:
            sys.exit("Expected the first stalled command's timestamp and allocation counters")
        print(result.stdout.strip())


if __name__ == "__main__":
    main()
