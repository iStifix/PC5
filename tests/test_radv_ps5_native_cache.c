/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static _Alignas(64) unsigned char arena[4096];
static unsigned events;
static const void *expected;
static size_t length;

static void fence(void)
{
    assert(events == 0 || events == 2);
    ++events;
}
static void flush(const void *addr)
{
    assert(events++ == 1 && addr == expected && length);
    assert((uintptr_t)addr / 64 == ((uintptr_t)addr + length - 1) / 64);
}
static void util_flush_range_no_fence(void *addr, size_t bytes)
{
    assert(events++ == 1 && addr == expected && bytes == length && length);
    assert((uintptr_t)addr / 64 != ((uintptr_t)addr + length - 1) / 64);
}
#define __builtin_ia32_mfence fence
#define __builtin_ia32_clflush flush
#include "radv_ps5_cache.h"
int main(void)
{
    for (unsigned i = 0; i < 64; ++i) {
        expected = arena + i;
        for (length = 0; length <= sizeof(arena) - i; ++length) {
            events = 0;
            radv_ps5_cpu_flush(expected, length);
            assert(events == (length ? 3 : 0));
        }
    }
    puts("RADV native cache: 64 offsets, 0..4096 bytes, cache-line crossings and fence order passed");
}
