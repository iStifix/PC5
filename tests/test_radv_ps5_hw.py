#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run PS5 GPU clock accounting and concurrent snapshots from the Mesa tree."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile


def main():
    cs = Path(sys.argv[1]) / "src/amd/vulkan/winsys/ps5/radv_ps5_cs.c"
    src = cs.read_text()
    start = src.index("/* PC5 HW begin */")
    end = src.index("/* PC5 HW end */", start)
    source = FIXTURE.replace("@CODE@", src[start:end])
    with tempfile.TemporaryDirectory(prefix="pc5-hw-") as folder:
        exe = Path(folder) / "hw"
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-pthread", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-x", "c", "-", "-o", exe],
                       input=source, text=True, check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=15)


FIXTURE = r"""
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
@CODE@

static struct radv_ps5_hw_stats read_stats(void)
{
    struct radv_ps5_hw_stats s = {0};
    assert(radv_ps5_hw_read(&s));
    return s;
}
static void stamps(void)
{
    const uint64_t prev = UINT64_C(1000000000000);
    struct radv_ps5_hw_stats s = read_stats();
    assert(!s.bad && !s.stamps && !s.jobs && !s.gap_ticks);
    radv_ps5_hw_stamp(0, prev, 0);
    radv_ps5_hw_stamp(prev, 0, prev - 1);
    radv_ps5_hw_stamp(prev, prev - 1, prev - 1000000);
    s = read_stats();
    assert(s.bad == 3 && !s.stamps && !s.gap_ticks && !s.gap1 && !s.gap5);
    /* A stale previous end cannot establish a gap across a bad stamp. */
    radv_ps5_hw_stamp(prev, prev + 1, prev - 1000000);
    s = read_stats();
    assert(s.stamps == 1 && !s.gap_ticks && !s.gap1 && !s.gap5);
    radv_ps5_hw_stamp(prev + 2, prev + 3, prev + 1);
    s = read_stats();
    assert(s.stamps == 2 && s.gap_ticks == 1 && !s.gap1 && !s.gap5);
    radv_ps5_hw_stamp(prev, prev + 1, 0);
    radv_ps5_hw_stamp(prev - 3, prev + 5, prev);
    radv_ps5_hw_stamp(prev, prev, prev);
    s = read_stats();
    assert(s.stamps == 5 && s.bad == 3 && s.gap_ticks == 1);
    /* 100 MHz counter. Exercise exact 1 ms and 5 ms thresholds,
     * the tick below each, and a gap beyond the low 32 bits. */
    const uint64_t gaps[] = {99999, 100000, 499999, 500000, UINT64_C(4294967303)};
    uint64_t total = 1;
    for (unsigned i = 0; i < sizeof(gaps)/sizeof(gaps[0]); ++i) {
        total += gaps[i];
        radv_ps5_hw_stamp(prev + gaps[i], prev + gaps[i] + 1, prev);
        s = read_stats();
        assert(s.bad == 3 && s.stamps == 6 + i && s.gap_ticks == total);
        assert(s.gap1 == i && s.gap5 == (i < 3 ? 0 : i - 2));
    }
}
static void phases(void)
{
    const uint64_t base = UINT64_MAX - 400;
    const uint64_t t[] = {base, base + 7, base + 18, base + 31, base + 48};
    const uint64_t skew[] = {100, 90, 110, 80, 120};
    const uint64_t equal[] = {1, 1, 1, 1, 1};
    radv_ps5_hw_submit(UINT32_MAX, 1, t);
    radv_ps5_hw_submit(6, 3, skew);
    radv_ps5_hw_submit(3, 1, equal);
    struct radv_ps5_hw_stats s = read_stats();
    assert(s.jobs == 3 && s.words == (uint64_t)UINT32_MAX + 9 && s.parts == 5);
    assert(s.ready_ns == 7 && s.lock_ns == 31 && s.build_ns == 13 && s.agc_ns == 57);
    uint64_t prior = radv_ps5_hw.generation;
    assert(!(prior & 1));
    radv_ps5_hw.generation = prior | 1;
    assert(!radv_ps5_hw_read(&s));
    radv_ps5_hw.generation = prior;
    assert(read_stats().jobs == 3);
}

enum { SAMPLES = 100000, READERS = 3 };
static unsigned ready, done;
static void *reader(void *data)
{
    struct radv_ps5_hw_stats s;
    __atomic_add_fetch(&ready, 1, __ATOMIC_RELEASE);
    do {
        if (!radv_ps5_hw_read(&s)) continue;
        assert(!(s.generation & 1));
        assert(s.stamps == s.jobs || s.stamps == s.jobs + 1);
        assert(s.generation == 2 * (s.jobs + s.stamps));
        assert(s.words == 11 * s.jobs && s.parts == 3 * s.jobs);
        assert(s.ready_ns == 2 * s.jobs && s.lock_ns == 3 * s.jobs);
        assert(s.build_ns == 5 * s.jobs && s.agc_ns == 7 * s.jobs);
        assert(!s.bad && s.gap1 == s.stamps && s.gap5 == s.stamps);
        assert(s.gap_ticks == UINT64_C(500001) * s.stamps);
    } while (!__atomic_load_n(&done, __ATOMIC_ACQUIRE));
    return data;
}
static void concurrent(void)
{
    pthread_t readers[READERS];
    const uint64_t t[] = {1, 3, 6, 11, 18};
    radv_ps5_hw = (struct radv_ps5_hw_stats){0};
    for (unsigned i = 0; i < READERS; ++i) assert(!pthread_create(&readers[i], NULL, reader, NULL));
    while (__atomic_load_n(&ready, __ATOMIC_ACQUIRE) != READERS) {}
    /* One producer, as serialized by submit_lock. Readers never own it. */
    for (unsigned i = 0; i < SAMPLES; ++i) {
        radv_ps5_hw_stamp(500002, 500003, 1);
        radv_ps5_hw_submit(11, 3, t);
    }
    __atomic_store_n(&done, 1, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < READERS; ++i) assert(!pthread_join(readers[i], NULL));
    struct radv_ps5_hw_stats s = read_stats();
    assert(s.jobs == SAMPLES && s.stamps == SAMPLES && s.words == SAMPLES * 11);
}
int main(void)
{
    stamps();
    phases();
    concurrent();
    puts("RADV HW: invalid stamps, overlap, 100 MHz gaps, clock skew and three concurrent readers passed");
}
"""


if __name__ == "__main__":
    main()
