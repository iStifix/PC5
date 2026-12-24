#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Test DCB planning, publication and Debug-only optional ring readback."""
from pathlib import Path
import os
import re
import shlex
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from test_radv_ps5_submit import run_fixtures, section


def main():
    mesa = Path(sys.argv[1]).resolve()
    ps5 = mesa / "src/amd/vulkan/winsys/ps5"
    sdk = Path(sys.argv[2]) if len(sys.argv) > 2 else mesa.parents[1] / "native/ps5-payload-sdk/target/include"
    cs = (ps5 / "radv_ps5_cs.c").read_text()
    agc = (ps5 / "radv_ps5_agc.h").read_text()
    submit = section(cs, "static VkResult\nradv_ps5_cs_submit(", "bool\nradv_ps5_gpu_busy_ns(")
    assert submit.index("radv_ps5_agc_flat_plan(") < submit.index("radv_ps5_queue_claim(")
    assert submit.index("radv_ps5_agc_flat_write(") < submit.index("radv_ps5_completion_words(")
    assert submit.index("queue->hs_offchip_param_set = true;") < submit.index("radv_ps5_agc_verify(false,")
    assert submit.index("queue->tess_factor_ring_size = submit->tess_factor_ring_size;") < submit.index("radv_ps5_agc_verify(true,")
    run_fixtures(("direct_agc",))
    # Model only individual instructions. Keep the actual range calculations,
    # controls, CPU feature reads, and nested branch predicates intact.
    publish = section(agc, "radv_ps5_agc_publish(const void *address", "\n#else")
    publish = "static void\n" + publish.replace("__builtin_ia32_mfence();", "++fences;")
    publish = publish.replace("__builtin_ia32_clflush((const void *)line);", "writeback(line);")
    def model(match):
        offsets = re.findall(r"clflushopt (\d*)\(%0\)", match[0])
        assert offsets in (["", "64", "128", "192"], [""])
        return "do { " + " ".join("writeback(line + %d);" % int(n or 0) for n in offsets) + " } while (0);"
    publish, count = re.subn(r'__asm__ volatile\("clflushopt .*?: "memory"\);', model, publish, flags=re.S)
    assert count == 2 and "__asm__" not in publish
    check = section(cs, "/* PC5_AGC_VERIFY_BEGIN */", "/* PC5_AGC_VERIFY_END */")
    with tempfile.TemporaryDirectory(prefix="pc5-direct-agc-") as tmp:
        out = Path(tmp)
        (out / "output.inc").write_text(publish + "\n" + check)
        binary = out / "readback"
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror", *flags,
                        "-UNDEBUG", "-I", out, "-idirafter", sdk,
                        Path(__file__).with_name("test_radv_agc_output.c"), "-o", binary], check=True)
        result = subprocess.run([binary], stderr=subprocess.PIPE, text=True, timeout=10, check=True)
        assert result.stderr.count("match=1") == 2 and result.stderr.count("match=0") == 2


if __name__ == "__main__":
    main()
