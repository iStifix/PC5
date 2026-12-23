/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Build like test_wine_dmem_compact.c. No emulated VM pages are touched.
 * Count table traffic under the allocator lock, independent of host libc. */
#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "pw_wine_dmem.h"

static uint64_t moved;
static void *move_runs(void *dst, const void *src, size_t n)
{
    moved += n;
    return memmove(dst, src, n);
}
#define memmove move_runs
#include "pw_wine_dmem.c"
#undef memmove

enum { PAGE = 16384, N = 131072, MAX_RUNS = 1048576, BURST = 2048 };
static PwWineDmem d;
static PwWineDmemRun table[MAX_RUNS];
static unsigned refusals, published, spilled;
static int64_t chosen;
static uintptr_t va(unsigned page) { return (uintptr_t)(page + 1) * PAGE; }
static int64_t pa(unsigned page) { return (int64_t)(page + 3) * 5 * PAGE; }
static int noop(void *ctx, uintptr_t address, size_t bytes)
{
    (void)ctx;
    assert(d.lock && address && bytes);
    return 0;
}
static int map(void *ctx, uintptr_t address, size_t bytes, int64_t offset)
{
    assert(!d.gap_slots && offset >= 0);
    return noop(ctx, address, bytes);
}
static int protect(void *ctx, uintptr_t address, size_t bytes, unsigned prot)
{
    assert(!d.gap_slots && prot == 3);
    return noop(ctx, address, bytes);
}
static int release(void *ctx, int64_t offset, size_t bytes)
{
    (void)ctx;
    assert(d.lock && offset >= 0 && bytes);
    return 0;
}
static int allocate(void *ctx, size_t bytes, int64_t *offset)
{
    (void)ctx;
    assert(d.lock && !d.gap_slots && bytes);
    if (refusals && !--refusals) return -1;
    *offset = chosen;
    chosen += 7 * PAGE;
    return 0;
}
static int publish(uintptr_t address, size_t bytes, const void *data, int64_t *offset, PwWineDmemStats *stats)
{
    assert(d.lock && stats == &d.stats && address && bytes);
    ++published;
    if (data) return -ENOMEM;
    *offset = chosen;
    return 0;
}
static int evict(uintptr_t address, int64_t offset, void *data, PwWineDmemStats *stats)
{
    assert(d.lock && stats == &d.stats && address && offset == chosen);
    ++spilled;
    return !!data;
}
static int put(unsigned page, unsigned count, int64_t offset)
{
    chosen = offset;
    return pw_wine_dmem_zero_gap(&d, va(page), (size_t)count * PAGE, NULL, publish);
}
static void drop(unsigned page, int64_t offset)
{
    chosen = offset;
    assert(!pw_wine_dmem_spill_page(&d, va(page), NULL, evict));
}

static void init(unsigned capacity, unsigned live)
{
    const PwWineDmemOps ops = {NULL, PAGE, noop, allocate, map, protect, noop, release, NULL, NULL};
    assert(capacity <= MAX_RUNS && live <= capacity && !pw_wine_dmem_init(&d, &ops, table, capacity, 0));
    assert(!pw_wine_dmem_add_region(&d, va(0), va(2 * MAX_RUNS + 4 * BURST), 1));
    for (unsigned i = 0; i < live; ++i) {
        unsigned p = 2 * i + 4 * BURST;
        table[i] = (PwWineDmemRun){va(p), PAGE, pa(p)};
        note_backed(&d, va(p), PAGE, 1);
    }
    d.run_count = d.stats.peak_runs = live;
    published = spilled = 0;
    moved = 0;
}
static void check_base(unsigned live)
{
    PwWineDmemStats stats;
    pw_wine_dmem_stats(&d, &stats);
    assert(!d.lock && stats.runs == live && stats.backed_bytes == (uint64_t)live * PAGE);
    assert(d.gap_slots <= d.run_capacity - live && (!d.gap_slots || d.gap_index <= live));
    for (unsigned i = 0; i < live; ++i) {
        unsigned p = 2 * i + 4 * BURST;
        const PwWineDmemRun *r = run_at(&d, i);
        assert(r->address == va(p) && r->bytes == PAGE && r->offset == pa(p));
    }
}
static void streams(unsigned live)
{
    init(MAX_RUNS, live);
    const unsigned last = 2 * live + 4 * BURST;
    uint64_t dense = 0;
    /* Alternate a low first-touch stream with a distant appending one. */
    for (unsigned i = 0; i < BURST; ++i) {
        assert(!put(i, 1, pa(i)));
        dense += (live + (uint64_t)i) * sizeof(table[0]);
        assert(!put(last + i, 1, pa(last + i)));
        size_t piece = 0;
        assert(pw_wine_dmem_owns(&d, va(i), PAGE));
        assert(pw_wine_dmem_split(&d, va(i), PAGE, &piece) && piece == PAGE);
        assert(pw_wine_dmem_backed(&d, va(i), PAGE) == PAGE);
        assert(!pw_wine_dmem_can_defer(&d, va(last + i), PAGE));
        assert(pw_wine_dmem_can_defer(&d, va(i + 1), PAGE));
    }
    assert(d.run_count == live + 2 * BURST);
    assert(pw_wine_dmem_backed(&d, va(0), va(last + BURST)) == (size_t)d.run_count * PAGE);
    for (unsigned i = BURST; i-- > 0;) {
        drop(last + i, pa(last + i));
        drop(i, pa(i));
        dense += (live + (uint64_t)i) * sizeof(table[0]);
    }
    assert(published == 2 * BURST && spilled == 2 * BURST);
    check_base(live);
    assert(moved <= (uint64_t)(live + BURST) * sizeof(table[0]) * 3);
    printf("DMEM %u live, %u interleaved insert/remove operations, dense bytes=%" PRIu64
           " sliding bytes=%" PRIu64 "\n", live, 4 * BURST, dense, moved);
}

static void joins_and_transaction(void)
{
    init(MAX_RUNS, N);
    assert(!put(10, 3, pa(10)));
    assert(d.gap_slots && d.gap_index == 1);
    chosen = pa(10) + PAGE;
    assert(pw_wine_dmem_spill_page(&d, va(11), &d, evict) == -1);
    assert(pw_wine_dmem_backed(&d, va(10), 3 * PAGE) == 3 * PAGE);
    drop(11, pa(10) + PAGE);
    assert(d.run_count == N + 2 && run_at(&d, 1)->offset == pa(10) + 2 * PAGE);
    assert(!put(11, 1, pa(10) + PAGE));
    assert(d.run_count == N + 1 && run_at(&d, 0)->bytes == 3 * PAGE);
    drop(10, pa(10));
    drop(12, pa(10) + 2 * PAGE);
    drop(11, pa(10) + PAGE);
    check_base(N);
    assert(put(3, 1, PW_WINE_DMEM_CALLER) == 1 && put(1, 1, PW_WINE_DMEM_CALLER) == 1);
    assert(put(2, 1, PW_WINE_DMEM_CALLER) == 1 && d.run_count == N + 1);
    assert(put(2, 1, pa(2)) == -4 && !pw_wine_dmem_backed(&d, va(1), 3 * PAGE));
    assert(!pw_wine_dmem_replace(&d, va(1), 3 * PAGE, 0));
    check_base(N);
    /* Exercise both sides of a pending transaction. The second allocation
     * fails after the first was staged in the physical table tail. */
    assert(!put(1, 1, pa(1)) && d.gap_slots);
    refusals = 2;
    chosen = pa(20);
    assert(pw_wine_dmem_protect(&d, va(0), 3 * PAGE, 3) == -1);
    assert(!d.gap_slots && d.run_count == N + 1 && table[0].address == va(1));
    assert(pw_wine_dmem_backed(&d, va(0), 3 * PAGE) == PAGE);
    assert(!pw_wine_dmem_protect(&d, va(0), 3 * PAGE, 3));
    assert(!pw_wine_dmem_replace(&d, va(0), 3 * PAGE, 0));
    check_base(N);
}

static void exact_capacity(void)
{
    init(N, N);
    assert(put(1, 1, pa(1)) == -5 && !published && d.stats.table_full == 1);
    drop(4 * BURST, pa(4 * BURST));
    assert(d.gap_slots == 1 && !d.gap_index);
    assert(pw_wine_dmem_zero_gap(&d, va(1), PAGE, &d, publish) == -ENOMEM);
    assert(d.gap_slots == 1 && d.run_count == N - 1);
    assert(!put(4 * BURST, 1, pa(4 * BURST)) && !d.gap_slots);
    check_base(N);
    init(N + 2, N);
    assert(!put(0, 3, pa(0)));
    assert(pw_wine_dmem_spill_page(&d, va(1), NULL, evict) == -1 && !spilled);
    assert(!put(5, 1, pa(5)) && d.run_count == N + 2);
    assert(put(6, 1, pa(6)) == -5);
    drop(5, pa(5));
    drop(0, pa(0));
    drop(1, pa(0) + PAGE);
    drop(2, pa(0) + 2 * PAGE);
    check_base(N);
}

/* Compare interior insertions and removals against an independent bitmap.
 * A synthetic page has a non-adjacent PA to prevent accidental joins. */
static void random_order(void)
{
    enum { SPAN = 8192 };
    unsigned char present[SPAN] = {0};
    init(N + 5000, N);
    unsigned live = 0;
    uint32_t seed = 1;
    for (unsigned i = 0; i < 26000; ++i) {
        seed = seed * 1664525u + 1013904223u;
        unsigned slot = seed >> 19;
        if (present[slot]) {
            drop(slot, pa(slot));
            --live;
        } else {
            assert(!put(slot, 1, pa(slot)));
            ++live;
        }
        present[slot] ^= 1;
        if (i % 127 == 0) {
            unsigned j = 0;
            for (unsigned k = 0; k < SPAN; ++k) {
                if (!present[k]) continue;
                const PwWineDmemRun *r = run_at(&d, j++);
                assert(r->address == va(k) && r->offset == pa(k) && r->bytes == PAGE);
                assert(first_after(&d, va(k)) == j - 1 && first_after(&d, va(k + 1)) == j);
            }
            assert(j == live && d.run_count == N + live);
            assert(pw_wine_dmem_backed(&d, va(0), SPAN * PAGE) == (size_t)live * PAGE);
        }
    }
    assert(!pw_wine_dmem_replace(&d, va(0), SPAN * PAGE, 0));
    check_base(N);
}
/* Unmap, physical release and reservation must be performed in order,
 * even while the cursor is live. Failed unmap leaves every owner intact. */
static struct {
    unsigned unmaps, releases, reserves;
    int fail_unmap, fail_release, fail_reserve;
    int64_t offset;
    size_t bytes;
} events;

static int unmap_test(void *ctx, uintptr_t address, size_t bytes)
{
    noop(ctx, address, bytes);
    ++events.unmaps;
    return events.fail_unmap;
}

static int reserve_test(void *ctx, uintptr_t address, size_t bytes)
{
    noop(ctx, address, bytes);
    assert(events.unmaps > events.reserves);
    ++events.reserves;
    return events.fail_reserve;
}

static int release_test(void *ctx, int64_t offset, size_t bytes)
{
    release(ctx, offset, bytes);
    assert(events.unmaps > events.reserves);
    ++events.releases;
    events.offset = offset;
    events.bytes = bytes;
    return events.fail_release;
}

static void watch_callbacks(void)
{
    memset(&events, 0, sizeof(events));
    d.ops.unmap = unmap_test;
    d.ops.reserve = reserve_test;
    d.ops.release = release_test;
}

static void decommit_stream(unsigned reverse)
{
    enum { COUNT = 32768 };
    init(COUNT, COUNT);
    watch_callbacks();
    uint64_t dense = 0;
    for (unsigned i = 0; i < COUNT; ++i) {
        unsigned p = 4 * BURST + 2 * (reverse ? COUNT - i - 1 : i);
        if (!reverse) dense += (uint64_t)(COUNT - i - 1) * sizeof(table[0]);
        assert(!pw_wine_dmem_replace(&d, va(p), PAGE, 0));
        assert(!pw_wine_dmem_remove_regions(&d, va(p), PAGE));
        assert(events.unmaps == i + 1 && events.releases == i + 1 && events.reserves == i + 1);
        assert(events.offset == pa(p) && events.bytes == PAGE);
        assert(d.run_count == COUNT - i - 1 && d.stats.backed_bytes == (uint64_t)d.run_count * PAGE);
    }
    assert(!d.gap_slots && !d.stats.low_backed_bytes && d.stats.releases == COUNT);
    assert(pw_wine_dmem_remove_regions(&d, d.region_low[0], d.region_high[0] - d.region_low[0]) == 1);
    printf("DMEM %u %s decommits, dense bytes=%" PRIu64 " moved bytes=%" PRIu64 "\n",
           COUNT, reverse ? "descending" : "ascending", dense, moved);
    assert(!moved);
}

static void decommit_edges(void)
{
    init(N + 2, N);
    assert(!put(0, 6, pa(0)));
    watch_callbacks();
    assert(d.gap_slots == 1);
    assert(pw_wine_dmem_replace(&d, va(0) + 1, PAGE, 0) == -1);
    assert(pw_wine_dmem_replace(&d, va(1), PAGE - 1, 0) == -1);
    assert(pw_wine_dmem_replace(&d, va(1), 0, 0) == -1);
    assert(pw_wine_dmem_replace(&d, UINTPTR_MAX - PAGE + 1, PAGE, 0) == -1);
    assert(!events.unmaps && !events.releases && !events.reserves);
    events.fail_unmap = 1;
    assert(pw_wine_dmem_replace(&d, va(2), 2 * PAGE, 0) == -1);
    assert(events.unmaps == 1 && !events.releases && !events.reserves && d.gap_slots == 1);
    assert(pw_wine_dmem_backed(&d, va(0), 6 * PAGE) == 6 * PAGE);
    watch_callbacks();
    events.fail_release = events.fail_reserve = 1;
    uint64_t failures = d.stats.failures;
    assert(!pw_wine_dmem_replace(&d, va(2), 2 * PAGE, 0));
    assert(events.offset == pa(0) + 2 * PAGE && events.bytes == 2 * PAGE);
    assert(events.unmaps == 1 && events.releases == 1 && events.reserves == 1);
    assert(!d.stats.releases && d.stats.failures == failures + 2);
    assert(d.run_count == N + 2 && !d.gap_slots && run_at(&d, 0)->bytes == 2 * PAGE);
    assert(run_at(&d, 1)->address == va(4) && run_at(&d, 1)->offset == pa(0) + 4 * PAGE);
    assert(pw_wine_dmem_replace(&d, va(0), 6 * PAGE, 0) == 0);
    assert(events.releases == 3 && d.gap_slots == 2 && !d.gap_index);
    check_base(N);
    /* The gap hides the first actual owner in the region. */
    assert(!pw_wine_dmem_remove_regions(&d, d.region_low[0], d.region_high[0] - d.region_low[0]));
    assert(d.gap_slots == 2 && !d.gap_index && d.regions == 1);
    watch_callbacks();
    assert(!pw_wine_dmem_replace(&d, va(0), (size_t)17 << 30, 0));
    assert(events.unmaps == 1 && events.releases == N && events.reserves == 1);
    assert(!d.run_count && !d.gap_slots);
    assert(!pw_wine_dmem_replace(&d, va(0), (size_t)17 << 30, 0));
    assert(events.unmaps == 1 && events.reserves == 1);

    init(N + 1, N);
    assert(put(0, 4, PW_WINE_DMEM_CALLER) == 1);
    watch_callbacks();
    assert(pw_wine_dmem_replace(&d, va(1), 2 * PAGE, 0) == -1);
    assert(!events.unmaps && d.stats.table_full == 1);
    assert(!pw_wine_dmem_replace(&d, va(4 * BURST), PAGE, 0));
    assert(!pw_wine_dmem_replace(&d, va(1), 2 * PAGE, 0));
    assert(events.releases == 1 && d.run_count == N + 1);
    assert(run_at(&d, 0)->offset == PW_WINE_DMEM_CALLER && run_at(&d, 0)->bytes == PAGE);
    assert(run_at(&d, 1)->offset == PW_WINE_DMEM_CALLER && run_at(&d, 1)->address == va(3));
}

/* Delete an interval on either side of a live gap or across it, then
 * reinsert exactly the old owners. Keep a tail of independent runs. */
static void decommit_ranges(void)
{
    enum { SPAN = 8000 };
    init(N + SPAN + 256, N);
    for (unsigned i = 0; i < SPAN; ++i) assert(!put(i, 1, pa(i)));
    assert(d.gap_slots);
    uint32_t seed = 29;
    for (unsigned i = 0; i < 1024; ++i) {
        seed = seed * 1664525u + 1013904223u;
        unsigned n = 1 + (seed >> 24);
        unsigned first = (seed >> 8) % (SPAN - n);
        assert(!pw_wine_dmem_replace(&d, va(first), n * PAGE, 0));
        assert(d.run_count == N + SPAN - n);
        assert(!pw_wine_dmem_backed(&d, va(first), n * PAGE));
        if (first) assert(run_at(&d, first - 1)->offset == pa(first - 1));
        assert(run_at(&d, first)->offset == pa(first + n));
        for (unsigned j = first; j < first + n; ++j) assert(!put(j, 1, pa(j)));
    }
    for (unsigned i = 0; i < SPAN; ++i) assert(run_at(&d, i)->offset == pa(i));
    assert(!pw_wine_dmem_replace(&d, va(0), SPAN * PAGE, 0));
    check_base(N);

    /* A deletion near the tail uses the nearer free end, not the
     * distant gap. A subsequent range reaches across the cursor. */
    unsigned end = 4 * BURST + 2 * N;
    uint32_t gap = d.gap_slots;
    assert(gap && !d.gap_index);
    moved = 0;
    assert(!pw_wine_dmem_replace(&d, va(end - 10), 6 * PAGE, 0));
    assert(!d.gap_index && d.gap_slots == gap && d.run_count == N - 3);
    assert(moved == 2 * sizeof(table[0]));
    assert(run_at(&d, N - 6)->address == va(end - 12));
    assert(run_at(&d, N - 5)->address == va(end - 4));
    assert(run_at(&d, N - 4)->address == va(end - 2));
    for (unsigned i = end - 10; i < end - 4; i += 2) assert(!put(i, 1, pa(i)));
    check_base(N);
    unsigned at = 4 * BURST + 256;
    assert(!pw_wine_dmem_replace(&d, va(at), PAGE, 0));
    assert(d.gap_index == 128);
    moved = 0;
    assert(!pw_wine_dmem_replace(&d, va(at - 2), 5 * PAGE, 0));
    assert(!moved && d.gap_index == 127 && d.run_count == N - 3);
    assert(run_at(&d, 126)->address == va(at - 4) && run_at(&d, 127)->address == va(at + 4));
    for (unsigned i = at - 2; i <= at + 2; i += 2) assert(!put(i, 1, pa(i)));
    check_base(N);
}

int main(void)
{
    streams(N);
    streams(MAX_RUNS - 8 * BURST);
    joins_and_transaction();
    exact_capacity();
    random_order();
    decommit_stream(0);
    decommit_stream(1);
    decommit_edges();
    decommit_ranges();
    puts("Wine DMEM run gap, rollback, owner joins, exact capacity, reads and mixed order passed");
    return 0;
}
