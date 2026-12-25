#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check DCB cache publication, GPU packet identity and pressure claims on the host."""
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile

from test_radv_ps5_submit import run_fixtures, section


def test_ring(ps5, out):
    src = (ps5 / "radv_ps5_cs.c").read_text()
    ws = (ps5 / "radv_ps5_winsys.h").read_text()
    queue = (ps5 / "radv_ps5_winsys.c").read_text()
    (out / "record.inc").write_text(section(ws, "#define RADV_PS5_RING_BYTES", "/* The GPU queue,"))
    (out / "publish.inc").write_text(section(queue, "__atomic_store_n(&radv_ps5_queue_instance,", "\n}") + "\n")
    (out / "lookup.inc").write_text(section(queue, "struct radv_ps5_queue *\nradv_ps5_queue_get(",
                                            "static void\nradv_ps5_trace_report("))
    claims = section(src, "static void\nradv_ps5_queue_retire(", "/* A submission walks the recorded buffers")
    (out / "ring.inc").write_text("""
#define __PROSPERO__ 1
static unsigned radv_ps5_cs_pressure;
static bool radv_ps5_memory_alloc_window_blocks(uint64_t size, unsigned align_bytes, struct radv_ps5_memory *m) {
    (void)size; (void)align_bytes; (void)m; return false;
}
""" + claims)
    fixture = Path(__file__).with_name("test_radv_ps5_ring.c").read_text()
    source = fixture[:fixture.index("int main(")] + """
int main(void)
{
    (void)claim;
    (void)test_publication;
    (void)visits;
    (void)random_word;
    q.ring.cpu = ring;
    q.ring_head = WORDS - 7;
    radv_ps5_cs_pressure = 1;
    assert(radv_ps5_queue_claim(&q, WORDS, 1) == ring);
    assert(!dedicated && !waits && q.in_flight[0].end == WORDS);
    q.submitted_seq = 1;
    assert(radv_ps5_queue_claim(&q, WORDS / 2 + 1, 2) == &tokens[1]);
    assert(dedicated == 1 && !waits);
    q.submitted_seq = q.completed_seq = 2;
    assert(radv_ps5_queue_claim(&q, WORDS + 1, 3) == &tokens[2]);
    assert(released == 1 && dedicated == 2);
    radv_ps5_cs_pressure = 0;
    q.submitted_seq = q.completed_seq = 3;
    assert(radv_ps5_queue_claim(&q, WORDS, 4) == &tokens[3]);
    q.submitted_seq = q.completed_seq = 4;
    radv_ps5_queue_retire(&q);
    assert(!waits && !q.in_flight_count && released == 3 && dedicated == released);
}
"""
    binary = out / "ring"
    subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Werror", "-Wall", "-Wextra", "-pthread",
                    *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", "-I", out,
                    "-I", Path(__file__).resolve().parent, "-x", "c", "-", "-o", binary],
                   input=source, text=True, check=True, timeout=15)
    subprocess.run([binary], check=True, timeout=8)


def main():
    mesa = Path(sys.argv[1]).resolve()
    ps5 = mesa / "src/amd/vulkan/winsys/ps5"
    sdk = Path(sys.argv[2]) if len(sys.argv) > 2 else mesa.parents[1] / "native/ps5-payload-sdk/target/include"
    cs = (ps5 / "radv_ps5_cs.c").read_text()
    agc = (ps5 / "radv_ps5_agc.h").read_text()
    submit = cs[cs.index("static VkResult\nradv_ps5_cs_submit("):]
    assert submit.index("if (points) {") < submit.index("pc5_agc_line_copy(") < submit.index("radv_ps5_completion_words(")
    assert "radv_ps5_submit_dcb_range(words, count, dirty," in submit
    assert "queue->in_flight[pos].end ?" in submit
    publish = "static void\n" + section(agc, "radv_ps5_agc_publish(const void *address", "\n#else")
    fused = section(cs, "static inline void\npc5_agc_writeback(", "/* PC5_AGC_LINES_END */")
    send = "static int\n" + section(agc, "radv_ps5_submit_dcb_range(", "\n}") + "\n}"
    code = publish + "\n" + fused + "\n" + send
    if not os.getenv("PC5_AGC_BENCH"):
        def model(match):
            offsets = re.findall(r"clflushopt (\d*)\(%0\)", match[0])
            assert offsets in (["", "64", "128", "192"], [""])
            ops = " ".join("observe((uintptr_t)line + %d);" % int(n or 0) for n in offsets)
            return "do { " + ops + " } while (0);"
        code, n = re.subn(r'__asm__ volatile\("clflushopt .*?: "memory"\);', model, code, flags=re.S)
        assert n == 3 and "__asm__" not in code
        code = code.replace("__builtin_ia32_mfence();", "++fences;")
        code = code.replace("__builtin_ia32_clflush((const void *)line);", "observe(line);")
    with tempfile.TemporaryDirectory(prefix="pc5-publish-") as tmp:
        out = Path(tmp)
        test_ring(ps5, out)
        (out / "publish_queue.inc").write_text(code)
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        flags += ["-I", str(out), "-idirafter", str(sdk), "-UNDEBUG"]
        if os.getenv("PC5_AGC_BENCH"):
            flags.append("-DPC5_AGC_BENCH")
        os.environ["CFLAGS"] = shlex.join(flags)
        run_fixtures(("agc_queue",))


if __name__ == "__main__":
    main()
