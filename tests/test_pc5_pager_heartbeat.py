#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the title's pager cadence alongside the actual WSI callback."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile


def main():
    root = Path(sys.argv[1])
    title = (root / "native/wine64_main.c").read_text()
    wsi = (root / "wine/ps5/pw_vulkan_radv.c").read_text()
    assert '"__wine_ps5_private_pulse"' in title
    assert "__wine_ps5_private_pulse" in (root / "tools/build_wine_ps5.sh").read_text()
    first = title.index("    void (*const pager_pulse)(void)")
    assert first > title.index("status = pw_wine_start_run(")
    loop = title[first:title.index("        PwPresentView view;", first)]
    start = wsi.index("static void (*private_pulse)(void);")
    end = wsi.index("\n}", wsi.index("int pw_videoout_idle(void)\n{", start)) + 2
    source = r"""
#include <assert.h>
#include <stdint.h>
#include <string.h>
enum { PW_OK = 0 };
static int wsi_videoout_idle(void) { return 0; }
""" + wsi[start:end] + r"""
static uint64_t stamp, deadline;
static unsigned resolved, attempts, services, denied, absent, diagnostics;
static uint64_t now_ns(void) { return stamp; }
static void pw_diagnostics_tick(uint64_t now) { assert(now==stamp); ++diagnostics; }
/* Model ntdll's shared gate. A failed VM trylock leaves the deadline
 * untouched so that a later VideoOut poll can still make progress. */
static void pulse(void)
{
    ++attempts;
    if (!stamp || stamp<deadline) return;
    if (denied) { --denied; return; }
    ++services;
    deadline=stamp+16000000;
}
static uintptr_t pw_prx_lookup(int id,const char *name)
{
    assert(id==3 && !strcmp(name,"__wine_ps5_private_pulse"));
    ++resolved;
    return absent ? 0 : (uintptr_t)pulse;
}
static void exercise(int status,unsigned missing,unsigned video,unsigned blocked)
{
    struct { int descriptor; } start={3};
    resolved=attempts=services=diagnostics=0;
    absent=missing;
    denied=blocked;
    deadline=0;
    stamp=1000000;
    pw_videoout_set_private_pulse(video ? pulse : NULL);
""" + loop + r"""
        if (video) (void)pw_videoout_idle();
        if (tick==65) break;
        stamp+=1000000;
    }
    assert(resolved==(unsigned)(status==PW_OK));
    assert(diagnostics==(unsigned)(status==PW_OK)*65*PC5_TELEMETRY);
    if (status!=PW_OK) { assert(!attempts && !services); return; }
    assert(attempts==(missing ? 0u : 5u)+(video ? 65u : 0u));
    assert(services==(!video && missing ? 0u : 5u));
}
int main(void)
{
    exercise(-1,0,1,0);
    exercise(PW_OK,1,0,0);
    exercise(PW_OK,1,1,0);
    exercise(PW_OK,0,0,0);
    exercise(PW_OK,0,1,0);
    exercise(PW_OK,0,1,1);
    return 0;
}
"""
    with tempfile.TemporaryDirectory(prefix="pc5-pager-") as tmp:
        c = Path(tmp) / "pulse.c"
        binary = Path(tmp) / "pulse"
        c.write_text(source)
        for mode in (0, 1):
            subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-O2", "-Wall", "-Wextra",
                            "-Werror", f"-DPC5_TELEMETRY={mode}", c, "-o", binary], check=True, timeout=10)
            subprocess.run([binary], check=True, timeout=5)
    print("Pager pulse: direct and WSI ticks, missing exports, failed start and trylock retry passed")


if __name__ == "__main__":
    main()
