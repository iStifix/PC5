#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the RADV ray tracing counter sites and HUD report on a Linux host."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def section(source, start, end):
    pos = source.index(start)
    return source[pos:source.index(end, pos)]


def trace_block(source, after):
    pos = source.index("#if", source.index(after) + len(after))
    return source[pos:source.index("#endif", pos) + len("#endif")]


def main():
    mesa = Path(sys.argv[1]).resolve()
    radv = mesa / "src/amd/vulkan"
    winsys = radv / "winsys/ps5"
    ws = (winsys / "radv_ps5_winsys.h").read_text()
    cs = (winsys / "radv_ps5_cs.c").read_text()
    cmd = (radv / "radv_cmd_buffer.c").read_text()
    accel = (radv / "radv_acceleration_structure.c").read_text()
    rays = section(cmd, "\nradv_trace_rays(", "\n}")
    build = section(accel, "\nradv_CmdBuildAccelerationStructuresKHR(", "\n}")
    assert rays.index("RADV_DEBUG_NO_RT") < rays.index("radv_emit_dispatch_packets(") < rays.index("radv_ps5_rt.")
    assert build.index("vk_cmd_build_acceleration_structures(") < build.index("radv_ps5_rt.")
    for suffix, mode in (("", "direct"), ("Indirect", "indirect"), ("Indirect2", "indirect2")):
        call = section(cmd, f"\nradv_CmdTraceRays{suffix}KHR(", "\n}")
        assert f"radv_rt_mode_{mode});" in call

    source = "\n".join((
        "#include <pthread.h>\n#include <stdio.h>\n#include <assert.h>\n#include \"util/u_atomic.h\"",
        trace_block(ws, "extern uint64_t radv_ps5_allocated_bytes;"),
        "#if PC5_TRACE",
        section(cs, "struct radv_ps5_rt_counts radv_ps5_rt;", "\n}") + "\n}",
        "#endif",
        section(cmd, "enum radv_rt_mode {", "static void\nradv_upload_trace_rays_params"),
        "struct cmd { int vk; };",
        "#define vk_command_buffer_has_error(vk) (*(vk) != 0)",
        "static void rays(struct cmd *cmd_buffer, enum radv_rt_mode mode) {",
        trace_block(rays, "radv_after_trace_rays(cmd_buffer);"), "}",
        "static void build(struct cmd *cmd_buffer, uint32_t infoCount) {",
        trace_block(build, "radv_meta_end(cmd_buffer);"), "}",
        "#define radv_ps5_report_phases() ((void)0)",
        "static void sample(int queue) {",
        trace_block(section(cs, "\nradv_ps5_gpu_busy_ns(", "\n}"), "radv_ps5_queue_peek();"),
        "}",
        """
static void *record(void *unused)
{
    struct cmd cmd = {0};
    for (unsigned i = 0; i < 1000; i++) {
        build(&cmd, 3);
        rays(&cmd, radv_rt_mode_direct);
        if (i % 2 == 0) rays(&cmd, radv_rt_mode_indirect);
        if (i % 4 == 0) rays(&cmd, radv_rt_mode_indirect2);
    }
    return NULL;
}

int main(void)
{
    struct cmd broken = {1}, valid = {0};
    build(&broken, 7);
    build(&valid, 0);
    rays(&broken, radv_rt_mode_direct);
    rays(&broken, radv_rt_mode_indirect);
    rays(&broken, radv_rt_mode_indirect2);
    sample(0);
    sample(1);
    pthread_t workers[4];
    for (unsigned i = 0; i < 4; i++) assert(!pthread_create(&workers[i], NULL, record, NULL));
    for (unsigned i = 0; i < 4; i++) assert(!pthread_join(workers[i], NULL));
    sample(1);
    build(&valid, UINT32_MAX);
    sample(1);
    return 0;
}
"""))
    with tempfile.TemporaryDirectory(prefix="pc5-rt-") as tmp:
        src = Path(tmp) / "rt.c"
        src.write_text(source)
        flags = [os.getenv("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
                 *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", "-DRADV_PS5", "-DUSE_GCC_ATOMIC_BUILTINS",
                 "-I", mesa / "src", "-I", mesa / "include", "-pthread"]
        for mode in (0, 1):
            binary = Path(tmp) / "rt"
            subprocess.run([*flags, f"-DPC5_TRACE={mode}", src, "-o", binary], check=True)
            run = subprocess.run([binary], timeout=10, capture_output=True, text=True, check=True)
            expected = [
                "radv/ps5: rt_recorded builds=0 structures=0 direct=0 indirect=0 indirect2=0",
                "radv/ps5: rt_recorded builds=4000 structures=12000 direct=4000 indirect=2000 indirect2=1000",
                "radv/ps5: rt_recorded builds=4001 structures=4294979295 direct=4000 indirect=2000 indirect2=1000",
            ] if mode else []
            assert run.stderr.splitlines() == expected, run.stderr
            if not mode:
                assert b"radv_ps5_rt" not in binary.read_bytes()
    print("RADV PS5 ray tracing telemetry passed in Debug and Release")


if __name__ == "__main__":
    main()
