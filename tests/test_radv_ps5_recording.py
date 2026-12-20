#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Use the actual command storage and reset implementations with a finite heap."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    src = (Path(sys.argv[1]) / "src/amd/vulkan/winsys/ps5/radv_ps5_cs.c").read_text()
    initial = src.index("#define RADV_PS5_CS_INITIAL_DW")
    start = src.index("static unsigned radv_ps5_cs_pressure")
    reset = src.index("static void\nradv_ps5_cs_reset(")
    parts = [src[initial:src.index("/* The most words", initial)],
             src[start:src.index("static struct ac_cmdbuf *", start)],
             src[reset:src.index("static bool\nradv_ps5_cs_chain", reset)]]
    with tempfile.TemporaryDirectory(prefix="pc5-record-") as tmp:
        exe = Path(tmp) / "record"
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-x", "c", "-", "-o", exe],
                       input=FIXTURE.replace("@SOURCE@", "\n".join(parts)), text=True, check=True)
        subprocess.run([exe], check=True, timeout=10)


FIXTURE = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define __PROSPERO__ 1
#define PC5_TRACE 0
#define VK_SUCCESS 0
struct ac_cmdbuf { uint32_t *buf, max_dw, cdw, reserved_dw; };
struct radv_ps5_barriers { unsigned first; };
struct radv_ps5_cs {
   struct ac_cmdbuf base;
   struct radv_ps5_barriers barriers;
   uint64_t words_in_chunks, split_at;
   uint8_t small_resets;
   bool buf_starts_submission;
   int status;
};
static size_t available, requested, calls;
static bool no_libc;
static void *ps5_heap_malloc(size_t n) {
    ++calls;
    return n <= available ? malloc(n) : NULL;
}
static void *fallback(size_t n) {
    requested = n;
    return no_libc ? NULL : malloc(n);
}
static struct radv_ps5_cs *radv_ps5_cs(struct ac_cmdbuf *base) { return (struct radv_ps5_cs *)base; }
static void radv_ps5_cs_free_chunks(struct radv_ps5_cs *cs) { cs->words_in_chunks = 0; }
#define malloc fallback
@SOURCE@
#undef malloc
int main(void)
{
    struct radv_ps5_cs cs = {0};
    const unsigned big = RADV_PS5_CS_MAX_CHUNK_DW, small = RADV_PS5_CS_INITIAL_DW;
    available = big * 4;
    assert(radv_ps5_cs_alloc(&cs, big, small) && calls == 1 && !requested);
    uint32_t *old = cs.base.buf;
    for (unsigned i = 0; i < 16; ++i) radv_ps5_cs_reset(&cs.base);
    assert(!cs.small_resets && calls == 1 && cs.base.buf == old);
    radv_ps5_cs_pressure = 1;
    for (unsigned i = 0; i < 7; ++i) radv_ps5_cs_reset(&cs.base);
    cs.words_in_chunks = 1;
    radv_ps5_cs_reset(&cs.base);
    assert(!cs.small_resets && calls == 1 && cs.base.buf == old);
    cs.base.cdw = big;
    radv_ps5_cs_reset(&cs.base);
    assert(!cs.small_resets && calls == 1);
    available = 0;
    for (unsigned i = 0; i < 8; ++i) radv_ps5_cs_reset(&cs.base);
    assert(cs.base.buf == old && cs.base.max_dw == big && calls == 2 && !requested);
    available = small * 4;
    for (unsigned i = 0; i < 8; ++i) radv_ps5_cs_reset(&cs.base);
    assert(cs.base.buf && cs.base.max_dw == small && calls == 3 && !requested && radv_ps5_cs_trims == 1);
    free(cs.base.buf);
    assert(radv_ps5_cs_alloc(&cs, big, small + 3));
    assert(requested == (small + 3) * 4 && cs.base.max_dw == small + 3 && radv_ps5_cs_retries == 1);
    cs.base.buf[small+2] = 1234;
    old = cs.base.buf;
    no_libc = true;
    assert(!radv_ps5_cs_alloc(&cs, big, big));
    assert(cs.base.buf == old && old[small+2] == 1234 && requested == big * 4);
    free(cs.base.buf);
    puts("RADV command storage passed delayed trim, active growth and failure preservation");
}
"""

if __name__ == "__main__":
    main()
