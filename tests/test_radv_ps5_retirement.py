#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Race retirement, pressure transitions and fresh recording with unique per-block owners."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile


def main():
    src = (Path(sys.argv[1]) / "src/amd/vulkan/winsys/ps5/radv_ps5_cs.c").read_text()
    pool = src[src.index("/* PC5_CS_RESERVE_BEGIN"):src.index("/* PC5_CS_RESERVE_END")]
    initial = next(line for line in src.splitlines() if line.startswith("#define RADV_PS5_CS_INITIAL_DW "))
    with tempfile.TemporaryDirectory(prefix="pc5-retire-") as tmp:
        out = Path(tmp) / "retire"
        for flags in ([], ["-DPC5_NO_TELEMETRY"]):
            subprocess.run([os.getenv("CC", "cc"), "-std=gnu11", "-pthread", "-Wall", "-Wextra", "-Werror",
                            *shlex.split(os.getenv("CFLAGS", "-O2")), *flags, "-UNDEBUG",
                            "-x", "c", "-", "-o", out], input=TEST.replace("@POOL@", initial + "\n" + pool),
                           text=True, check=True, timeout=20)
            subprocess.run([out], check=True, timeout=20)


TEST = r"""
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

enum { WORKERS = 8, N = 48, LOOPS = 20000 };
static unsigned radv_ps5_cs_pressure, owners[N], released;
static uint32_t slots[N];
static unsigned claim(uint32_t *p) {
    assert(p >= slots && p < slots + N);
    unsigned i = (unsigned)(p - slots);
    assert(__atomic_exchange_n(&owners[i], 1, __ATOMIC_ACQ_REL) == 0);
    return i;
}
static void retire(uint32_t *p) {
    if (!p) return;
    unsigned i = claim(p);
    __atomic_add_fetch(&released, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&owners[i], 2, __ATOMIC_RELEASE);
}
#define free retire
@POOL@
#undef free

static pthread_barrier_t gate;
static void *race(void *arg) {
    unsigned start = (unsigned)(uintptr_t)arg;
    pthread_barrier_wait(&gate);
    for (unsigned k = 0; k < LOOPS; ++k) {
        if (start == 0 && !(k & 15))
            radv_ps5_recording_pressure(!(k & 16));
        uint32_t *p = pc5_cs_take();
        unsigned i;
        if (p) {
            i = claim(p);
        } else {
            i = (k + start) % N;
            unsigned expected = 2;
            if (!__atomic_compare_exchange_n(&owners[i], &expected, 1, false,
                                              __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) continue;
            p = &slots[i];
        }
        *p = k + 31 * start;
        assert(__atomic_exchange_n(&owners[i], 0, __ATOMIC_RELEASE) == 1);
        pc5_cs_release(p, RADV_PS5_CS_INITIAL_DW);
    }
    return NULL;
}
int main(void) {
    pthread_t t[WORKERS];
    for (unsigned i = 0; i < N; ++i) owners[i] = 2;
    assert(!pthread_barrier_init(&gate, NULL, WORKERS));
    radv_ps5_recording_pressure(1);
    for (unsigned i = 0; i < WORKERS; ++i)
        assert(!pthread_create(&t[i], NULL, race, (void *)(uintptr_t)i));
    for (unsigned i = 0; i < WORKERS; ++i) assert(!pthread_join(t[i], NULL));
    radv_ps5_recording_pressure(1);
    radv_ps5_recording_pressure(0);
    assert(!pc5_cs_take() && released);
    for (unsigned i = 0; i < N; ++i) assert(owners[i] == 2);
#ifndef PC5_NO_TELEMETRY
    assert(pc5_cs_hits + pc5_cs_drains == pc5_cs_puts);
#endif
    pthread_barrier_destroy(&gate);
    puts("RADV recording ownership: eight threads, 160000 iterations, all blocks returned");
}
"""


if __name__ == "__main__":
    main()
