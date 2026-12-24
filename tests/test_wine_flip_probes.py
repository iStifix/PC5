#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build the real PC5 flip wrapper and HUD tick, then parse their reports."""
from pathlib import Path
import io
import os
import runpy
import subprocess
import sys
import tempfile


HARNESS = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdint.h>
#include <time.h>
#include "pw_pc5_hud.h"
#include "pw_pc5_pacing.h"
static int videoout_handle = 3, cursor_locked, result, failure;
static uint64_t now = 1000000000;
static unsigned clocks;
static int sample_clock(clockid_t clock, struct timespec *ts)
{
    assert(clock == CLOCK_MONOTONIC);
    ++clocks;
    ts->tv_sec = now / 1000000000;
    ts->tv_nsec = now % 1000000000;
    return failure;
}
#define clock_gettime sample_clock
static int __real_sceVideoOutSubmitFlip(int h, int i, unsigned mode, int64_t arg)
{
    assert(h == 3 && i == 7 && !mode && !arg);
    return result;
}
static void cursor_lock(void) { assert(!cursor_locked++); }
static void cursor_unlock(void) { assert(!--cursor_locked); }
static void sceVideoOutCursorDisable(int h, int id) { assert(h == 3 && id == 1); }
static PwPc5HudStats displayed;
static unsigned gpu_queries;
static void pc5_hud_show_locked(int h, const PwPc5HudStats *s)
{
    assert(cursor_locked && h == 3 && s);
    displayed = *s;
}
static int pc5_gpu_percent(uint64_t t, int restart) { (void)t; (void)restart; ++gpu_queries; return 70; }
#include "state.inc"
static void emit(FILE *file, const char *format, ...)
{
    static unsigned seq;
    assert(!pc5.lock && !cursor_locked && file == stderr);
    printf("REC seq=%u t=%llu.%09llu WINESERVER ", ++seq, (unsigned long long)(now / 1000000000),
           (unsigned long long)(now % 1000000000));
    va_list args;
    va_start(args, format);
    vprintf(format,args);
    va_end(args);
}
#define fprintf emit
#include "probes.inc"
static void flip(uint64_t ns)
{
    unsigned before = clocks;
    now += ns;
    assert(__wrap_sceVideoOutSubmitFlip(3, 7, 0, 0) == result);
    assert(clocks == before + (!result && PC5_TELEMETRY && (PC5_TRACE || pc5.hud_lines)));
}
int main(void)
{
    pw_pc5_hud(1, 0);
    flip(0);
    pw_pc5_hud_tick();
    for (unsigned i = 0; i < 100; ++i) {
        if (i == 50) {
            result = -1;
            unsigned before = clocks;
            flip(0);
            assert(clocks == before);
            result = 0;
        }
        flip(i < 94 ? 16666667 : i < 98 ? 34000000 : 51000000);
    }
    pw_pc5_hud_tick();
    assert(displayed.fps == 55 && displayed.frame_us == 18047);
    assert(displayed.gpu_percent == (PC5_TELEMETRY ? 70 : -1));
    for (unsigned i = 0; i < 146; ++i) flip(10000000);
    pw_pc5_hud_tick();
    assert(displayed.fps == 100 && displayed.frame_us == 10000);
    pw_pc5_hud(0, 0);
    uint64_t before = pc5.flips;
    flip(3000000000ull);
    assert(pc5.flips == before + PC5_TELEMETRY);
    pw_pc5_hud(1, 0);
    pw_pc5_hud_tick();
    flip(20000000);
    flip(1000000000);
    pw_pc5_hud_tick();
    failure = -1;
    flip(30000000);
    failure = 0;
    flip(500000000);
    flip(500000000);
    pw_pc5_hud_tick();
    assert((gpu_queries != 0) == PC5_TELEMETRY);
    if (!PC5_TELEMETRY)
        assert(!pc5.last_flip && !pc5.pacing[0].count && !pc5.pacing[1].count && !pc5.writing);
    return 0;
}
"""


def main():
    root = Path(__file__).resolve().parents[1]
    folder = Path(sys.argv[1]) / "wine/ps5"
    src = (folder / "pw_vulkan_radv.c").read_text()
    state = src[src.index("enum { PC5_BUFFERS"):src.index("void __wrap_sceVideoOutSetBufferAttribute2(")]
    code = src[src.index("int __wrap_sceVideoOutSubmitFlip("):src.index("/* From the title's loop, about once")]
    code += src[src.index("/* One write per line."):src.index("/* The colour of the frame on screen")]
    with tempfile.TemporaryDirectory(prefix="pc5-flips-") as tmp:
        work = Path(tmp)
        (work / "state.inc").write_text(state)
        (work / "probes.inc").write_text(code)
        (work / "test.c").write_text(HARNESS)
        def run(telemetry, trace):
            subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                            f"-DPC5_TRACE={trace}", f"-DPC5_TELEMETRY={telemetry}",
                            "-I", folder, work / "test.c", "-o", work / "test"], check=True, timeout=20)
            return subprocess.check_output([work / "test"], timeout=10)
        release = run(0, 0)
        assert release == b""
        debug = run(1, 1)
        data = run(1, 0)
    perf = runpy.run_path(str(root / "tools/pc5-perf.py"))
    trace = list(perf["records"](io.BytesIO(debug)))
    reports = [fields for _, _, tag, fields in trace if tag == b"pw_pc5_hud: second"]
    assert [h["flip_count"] for h in reports] == [100, 146, 1, 2]
    assert [h["flip_lost"] for h in reports] == [0, 0, 0, 1]
    records = list(perf["records"](io.BytesIO(data)))
    headers = [fields for _, _, tag, fields in records if tag == b"pw_pc5_hud: second"]
    assert [h["presented"] for h in headers] == [100, 146, 2, 3]
    assert headers[0]["elapsed_ns"] == 94*16666667 + 4*34000000 + 2*51000000
    assert [h["flip_lost"] for h in headers] == [0, 2, 0, 1]
    samples = []
    list(perf["summarize_records"](iter(records), flips=samples))
    assert samples == [16666]*94 + [34000]*4 + [51000]*2 + [1000000]
    stats = perf["flip_stats"](samples)
    assert stats["flip_p95_us"] == 34000 and stats["flip_p99_us"] == 51000
    assert stats["flip_over33"] == 7 and stats["flip_over50"] == 3
    print("PC5 HUD: silent Release FPS, Debug flip intervals, failed flips, overflow and clock gaps passed")


if __name__ == "__main__":
    main()
