#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build the actual queue planner, packet walker and CP DMA code with host fixtures.

    python3 tests/test_radv_ps5_submit.py .build/PS5_Vulkan/.deps/work/radv-src
"""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def section(src, start, end):
    at = src.index(start)
    return src[at:src.index(end, at)]


def run_fixtures(targets, report=None):
    mesa = Path(sys.argv[1]).resolve()
    vulkan = mesa / "src/amd/vulkan"
    ps5 = vulkan / "winsys/ps5"
    generated = mesa.parent / "radv-build-ps5-release/src/amd/common"
    cs = (ps5 / "radv_ps5_cs.c").read_text()
    ws = (ps5 / "radv_ps5_winsys.h").read_text()
    queue = (ps5 / "radv_ps5_winsys.c").read_text()
    cp = (vulkan / "radv_cp_dma.c").read_text()
    command = (vulkan / "radv_cmd_buffer.c").read_text()
    header = (vulkan / "radv_cmd_buffer.h").read_text()
    query = (vulkan / "radv_query.c").read_text()
    split = section(command, "void\nradv_split_cmd_stream_if_due(", "/* What the hardware holds")
    assert split.rindex("return;") < split.index("radv_cp_dma_wait_for_idle(") < split.index("PC5_WS(device->ws, cs_split)(")
    reset = section(query, "radv_CmdResetQueryPool(", "radv_ResetQueryPool(")
    assert reset.index("radv_suspend_conditional_rendering") < reset.index("radv_fill_buffer")
    assert reset.rindex("radv_fill_buffer") < reset.index("radv_resume_conditional_rendering")
    submit = [
        section(ws, "#define RADV_PS5_RING_BYTES", "struct radv_ps5_in_flight {"),
        section(ws, "struct radv_ps5_cs_chunk {", "struct radv_ps5_cs {"),
        section(cs, "#define RADV_PS5_SUBMIT_MAX_DW", "/* Each AGC submission"),
        section(cs, "#define RADV_PS5_COMPLETION_WORDS", "static void\nradv_ps5_completion_words"),
        section(cs, "#define RADV_PS5_STAMP_START_WORDS", "static volatile uint64_t *"),
        section(ws, "static inline uint64_t\nradv_ps5_cs_words", "static inline bool\nradv_ps5_cs_split_due"),
        section(cs, "static void\nradv_ps5_stamp_start_words(", "static void\nradv_ps5_stamp_end_words("),
        section(cs, "#if PC5_TRACE\n/* One queue, one outstanding sample", "/* Writers hold submit_lock."),
        section(cs, "struct radv_ps5_unit {", "static VkResult\nradv_ps5_cs_submit("),
        section(queue, "static void\nradv_ps5_trace_report(", "uint64_t\nradv_ps5_queue_poll("),
    ]
    dma = [
        section(cp, "#define CP_DMA_SYNC", "/* The max number"),
        section(cp, "static void\nradv_emit_cp_dma(", "/* Emit a CP DMA prefetch."),
        section(cp, "static void\nradv_cp_dma_prepare(", "static void\nradv_cp_dma_realign_engine("),
        section(cp, "void\nradv_cp_dma_copy_memory(", "void\nradv_cp_dma_fill_memory("),
        cp[cp.index("void\nradv_cp_dma_wait_for_idle("):],
        section(command, "static void\nradv_cp_dma_wait_for_stages(", "void\nradv_emit_cache_flush("),
        section(header, "static inline void\nradv_suspend_conditional_rendering(", "/* The command buffer's memory counters"),
    ]
    with tempfile.TemporaryDirectory(prefix="pc5-radv-submit-") as work:
        out = Path(work)
        (out / "submit.inc").write_text("\n".join(submit))
        (out / "dma.inc").write_text("\n".join(dma))
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        for name in targets:
            binary = out / name
            source = Path(__file__).with_name(f"test_radv_ps5_{name}.c")
            subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-DUSE_GCC_ATOMIC_BUILTINS", *flags, "-I", work, "-I", str(ps5),
                            "-I", str(mesa / "include"), "-I", str(mesa / "src"), "-I", str(mesa / "src/amd/common"),
                            "-I", str(generated), str(source), "-o", binary], check=True)
            subprocess.run([binary], timeout=45, check=True, stderr=report)


if __name__ == "__main__":
    run_fixtures(("submit", "dma"))
