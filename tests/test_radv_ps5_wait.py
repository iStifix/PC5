#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the current RADV queue and binary sync code with a simulated clock.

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
    platform = (directory / "radv_ps5_platform.c").read_text()
    submit = cs[cs.index("static VkResult\nradv_ps5_cs_submit("):]
    assert submit.index("radv_ps5_queue_claim(") < submit.index("radv_ps5_stamp_prepare(") < submit.index("radv_ps5_stamp_start_words(")
    init = section(queue, "      memset(queue->stamps.cpu,", "   } else {")
    assert "radv_ps5_cpu_flush(" in init and "RADV_PS5_STAMP_SLOTS * 16" in queue
    code = [
        section(header, "struct radv_ps5_progress {", "bool radv_ps5_queue_stalled"),
        "#define PC5_TRACE 1",
        section(queue, "uint64_t\nradv_ps5_queue_poll(", "/* ---"),
        # Wait timing itself advances the fake clock, including on the lost-device fast path.
        "#undef PC5_TRACE",
        section(sync, "static void\nradv_ps5_sync_set(", "static VkResult\nradv_ps5_sync_signal("),
        section(sync, "static VkResult\nradv_ps5_sync_move(", "static VkResult\nradv_ps5_wait_lost(").replace("struct vk_sync *", "struct radv_ps5_sync *"),
        section(sync, "void\nradv_ps5_sync_signal_seq(", "\nVkResult\n"),
        section(sync, "static VkResult\nradv_ps5_wait_lost(", "const struct vk_sync_type radv_ps5_sync_type"),
        section(sync, "VkResult\nradv_ps5_sync_wait_submitted(", "void\nradv_ps5_sync_signal_seq("),
        "#define PC5_TRACE 1",
        "#define radv_ps5_finish_cuts(seq, start, end, previous) ((void)0)",
        section(cs, "struct ps5_gpu_span {", "#endif /* PC5_TRACE */"),
        section(cs, "static volatile uint64_t *\nradv_ps5_stamp_slot(", "static void\nradv_ps5_stamp_start_words("),
        section(cs, "static void\nradv_ps5_stamp_count(", "/* Forgets the ring records"),
        section(cs, "static void\nradv_ps5_queue_retire(", "/* A submission walks the recorded buffers"),
    ]
    with tempfile.TemporaryDirectory(prefix="pc5-radv-wait-") as work:
        out = Path(work)
        (out / "record.inc").write_text(section(header, "#define RADV_PS5_MAX_IN_FLIGHT", "/* The GPU queue,"))
        (out / "stamp_init.inc").write_text(init)
        (out / "sleep.inc").write_text(section(platform, "void\nradv_ps5_sleep_us(", "\n}") + "\n}\n")
        (out / "queue.inc").write_text("\n".join(code))
        binary = out / "wait"
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", *flags,
                        "-UNDEBUG", "-I", work, "-I", directory, str(Path(__file__).with_suffix(".c")), "-o", binary], check=True)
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
