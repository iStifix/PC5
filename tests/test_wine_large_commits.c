/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Reuse the direct-memory mapping and ownership checks of the zero test. */
#define main run_existing_zero_test
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wreturn-type"
#include "test_wine_zero_commit.c"
#pragma GCC diagnostic pop
#undef main

enum { OLD_RUNS = 131072, DIRECT_PAGES = 12u * 1024u * (1024u * 1024u / PAGE) };
extern int pw_wine_dmem_zero_gap(PwWineDmem *, uintptr_t, size_t, const void *,
                                int (*)(uintptr_t, size_t, const void *, int64_t *, PwWineDmemStats *));
static unsigned issued;
static int publish_scrambled(uintptr_t va, size_t n, const void *src, int64_t *off, PwWineDmemStats *stats)
{
    assert(dmem.lock && stats == &dmem.stats && n == PAGE && !src && !(va & (PAGE - 1)));
    /* Even and odd offsets live in different halves of the pool. */
    *off = ((int64_t)(issued / 2) + (issued & 1) * (DIRECT_PAGES / 2)) * PAGE;
    ++issued;
    return 0;
}

static void scattered(void)
{
    const uintptr_t start = UINT64_C(0x1100000000);
    const size_t span = (size_t)DIRECT_PAGES * PAGE;
    size_t capacity, extent;
    assert(RUNS >= DIRECT_PAGES + 262144);
    for (unsigned pass = 0; pass < 2; ++pass) {
        issued = 0;
        assert(!pw_wine_dmem_init(&dmem, &ops, runs, pass ? RUNS : OLD_RUNS, 1));
        assert(!pw_wine_dmem_add_region(&dmem, start, span, 1));
        state = 1;
        unsigned limit = pass ? DIRECT_PAGES : OLD_RUNS;
        for (unsigned i = 0; i < limit; ++i) {
            uintptr_t at = start + (size_t)i * PAGE;
            if (pass && !(i & 3)) assert(__wine_ps5_can_defer((void *)at, 4 * PAGE));
            assert(!pw_wine_dmem_zero_gap(&dmem, at, PAGE, NULL, publish_scrambled));
        }
        assert(issued == limit && dmem.run_count == limit);
        assert(dmem.stats.backed_bytes == (size_t)limit * PAGE);
        if (!pass) {
            assert(pw_wine_dmem_zero_gap(&dmem, start + (size_t)limit * PAGE, PAGE, NULL,
                                        publish_scrambled) == -5);
            assert(issued == limit && dmem.stats.table_full == 1);
            continue;
        }
        assert(!dmem.stats.table_full && dmem.stats.peak_runs == DIRECT_PAGES);
        assert(pw_wine_dmem_backed(&dmem, start, span) == span);
        assert(pw_wine_dmem_zero_gap(&dmem, start + (size_t)OLD_RUNS * PAGE, PAGE, NULL,
                                    publish_scrambled) == -3);
        largest_extent = PAGE;
        assert(__wine_ps5_pool_recount(PAGE, &capacity, &extent) == PAGE && capacity == pool);
    }
}

int main(void)
{
    scattered();
    const size_t gib = (size_t)1 << 30, span = 16 * gib, bytes = 3 * gib;
    const size_t total = span + 3 * PAGE;
    unsigned char *raw = mmap(NULL, total, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    assert(raw != MAP_FAILED);
    unsigned char *base = (void *)page_down(raw + PAGE), *start = base + PAGE;
    physical = memfd_create("pc5-large-commit", 0);
    assert(physical >= 0 && !ftruncate(physical, 16 * PAGE));
    memset(dirty, 0xa5, sizeof(dirty));
    assert(!pw_wine_dmem_init(&dmem, &ops, runs, RUNS, 1));
    assert(!pw_wine_dmem_add_region(&dmem, (uintptr_t)base, span + 2 * PAGE, 1));
    state = 1;
    assert(!__wine_ps5_zero_commit(base, PAGE));
    base[0] = 0x35;
    assert(!pw_wine_dmem_adopt(&dmem, (uintptr_t)start + span, PAGE));
    assert(dmem.run_count == 2 && dmem.runs == runs && pc5_run_limit() == RUNS);
    assert(__wine_ps5_can_defer(start, gib));
    assert(!__wine_ps5_can_defer(base, bytes));
    assert(!__wine_ps5_can_defer(start + span - bytes + PAGE, bytes));
    assert(!__wine_ps5_can_defer(start + 1, bytes));
    assert(!__wine_ps5_can_defer(start, bytes - 1));
    assert(!__wine_ps5_can_defer(start, span));
    assert(!__wine_ps5_can_defer((void *)(UINTPTR_MAX - PAGE + 1), bytes));
    errno = ERANGE;
    assert(__wine_ps5_can_defer(start, bytes) && errno == ERANGE);
    assert(dmem.run_count == 2 && base[0] == 0x35);
    assert(attempts == 1 && used == PAGE && dmem.stats.backed_bytes == PAGE);
    assert(__wine_ps5_can_defer(start, span - 34 * PAGE));
    assert(!__wine_ps5_can_defer(start, span - 33 * PAGE));
    unsigned char *targets[] = {start + bytes - PAGE, start + bytes / 2, start};
    for (unsigned i = 0; i < 3; ++i) {
        assert(!__wine_ps5_zero_commit(targets[i], PAGE));
        assert(targets[i][0] == 0 && targets[i][PAGE - 1] == 42);
        targets[i][0] = 0x60 + i;
        assert(!__wine_ps5_can_defer(start, bytes));
    }
    assert(used == 4 * PAGE && dmem.stats.backed_bytes == 4 * PAGE);
    for (int i = 2; i >= 0; --i) {
        assert(targets[i][0] == 0x60 + i && targets[i][PAGE - 1] == 42);
        assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)targets[i], PAGE, 0));
    }
    for (size_t i = 0; i <= OLD_RUNS; ++i)
        assert(!pw_wine_dmem_adopt(&dmem, (uintptr_t)start + 2 * i * PAGE, PAGE));
    assert(dmem.run_count > OLD_RUNS && !dmem.stats.table_full && dmem.runs == runs);
    assert(!__wine_ps5_can_defer(start + 4 * gib, bytes));
    assert(__wine_ps5_can_defer(start + 4 * gib + PAGE, bytes));
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)base, span + 2 * PAGE, 0));
    assert(!dmem.run_count && !dmem.stats.backed_bytes && !used && !alias);
    assert(!munmap(raw, total) && !close(physical));
    puts("Native run coverage: old -5, 786432 scattered direct pages, 3 GiB sparse commit, 131073 adopted runs OK");
    return 0;
}
