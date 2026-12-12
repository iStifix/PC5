/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host check for prospero-win patch 0237. With PW pointing at the patched tree,
 * cc -std=c11 -O2 -I"$PW/wine/ps5" tests/test_wine_dmem_compact.c -o /tmp/dmem-check
 * /tmp/dmem-check
 *
 * Count the bytes moved under the allocator lock instead of timing host libc.
 * No pages are mapped. The run table describes a fragmented virtual region. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

static size_t moves, moved_bytes;
static void *count_move(void *dst, const void *src, size_t n)
{
    if (n) moves++;
    moved_bytes += n;
    return memmove(dst, src, n);
}
#define memmove count_move
#include "pw_wine_dmem.c"
#undef memmove

enum { PAGE = 16384, RUNS = 8192, LAST = 4096 };
static PwWineDmemRun table[RUNS];
static unsigned released;

static uintptr_t addr(unsigned i) { return (uintptr_t)(4 * i + 1) * PAGE; }
static int64_t phys(unsigned i) { return (int64_t)i * 4 * PAGE; }

static int drop(void *ctx, int64_t offset, size_t bytes)
{
    /* Every other run in the range is caller-owned. Both ends are partial. */
    unsigned i = 2 * released++;
    (void)ctx;
    assert(i <= LAST && offset == phys(i) + (i == 0 ? PAGE : 0));
    assert(bytes == (i == 0 || i == LAST ? 2 : 3) * PAGE);
    return i == 2 ? -1 : 0;  /* The rest must still be released in order. */
}

static int noop(void *ctx, uintptr_t address, size_t bytes)
{
    (void)ctx;
    (void)address;
    (void)bytes;
    return 0;
}

int main(void)
{
    PwWineDmem d = {
        .ops = { .page = PAGE, .reserve = noop, .unmap = noop, .release = drop },
        .regions = 1, .region_low = { addr(0) }, .region_high = { addr(RUNS) },
        .runs = table, .run_count = RUNS, .run_capacity = RUNS,
    };
    for (unsigned i = 0; i < RUNS; i++) {
        int caller = i < LAST && (i & 1);
        table[i] = (PwWineDmemRun){ addr(i), 3 * PAGE, caller ? PW_WINE_DMEM_CALLER : phys(i) };
        if (!caller) note_backed(&d, addr(i), 3 * PAGE, 1);
    }

    const uintptr_t low = addr(0) + PAGE, high = addr(LAST) + 2 * PAGE;
    const unsigned tail = RUNS - LAST - 1;
    assert(!pw_wine_dmem_replace(&d, low, high - low, 0));
    assert(released == LAST / 2 + 1 && d.stats.releases == released - 1 && d.stats.failures == 1);
    assert(d.stats.backed_bytes == (2 + tail * 3) * PAGE && d.stats.low_backed_bytes == d.stats.backed_bytes);
    assert(d.run_count == tail + 2 && !pw_wine_dmem_backed(&d, low, high - low));
    assert(table[0].address == addr(0) && table[0].offset == phys(0) && table[0].bytes == PAGE);
    assert(table[1].address == high && table[1].offset == phys(LAST) + 2 * PAGE && table[1].bytes == PAGE);
    for (unsigned i = 0; i < tail; i++) {
        const PwWineDmemRun *run = &table[i + 2];
        assert(run->address == addr(LAST + 1 + i) && run->offset == phys(LAST + 1 + i));
        assert(run->bytes == 3 * PAGE);
    }
    printf("Wine dmem, %d fragmented runs, tail moves = %zu, bytes moved = %zu\n", LAST + 1, moves, moved_bytes);
    return moves > 1 || moved_bytes > tail * sizeof(table[0]);
}
