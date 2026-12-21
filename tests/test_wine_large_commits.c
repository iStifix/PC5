/* SPDX-License-Identifier: GPL-3.0-or-later
 * Build as test_wine_zero_commit.c. Share its direct-memory mocks. */
#define _GNU_SOURCE
#include <sys/mman.h>

static void *test_flex_map(void *, size_t, int, int, int, off_t);
static int test_flex_unmap(void *, size_t);
#define mmap test_flex_map
#define munmap test_flex_unmap
#define PC5_TEST_LARGE_RUNS 1
#define main run_existing_zero_test
/* The original main has an implicit return and is never invoked here. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wreturn-type"
#include "test_wine_zero_commit.c"
#pragma GCC diagnostic pop
#undef main
#undef munmap
#undef mmap

static const size_t index_bytes = PC5_LARGE_RUNS * sizeof(PwWineDmemRun);
static const size_t floor_bytes = 128u << 20;
static unsigned probes, maps, unmaps;
static void *table;
static uintptr_t late_adopt;
static int query_fail, low_before, low_after, map_fail, unmap_fail;

int sceKernelAvailableFlexibleMemorySize(size_t *bytes)
{
    assert(!dmem.lock);
    probes++;
    errno = ENOMEM;
    *bytes = table ? floor_bytes - low_after : floor_bytes + index_bytes - low_before;
    return query_fail;
}

static void *test_flex_map(void *at, size_t size, int protection, int flags, int fd, off_t offset)
{
    if (size != index_bytes) return mmap(at, size, protection, flags, fd, offset);
    assert(!at && !table && !dmem.lock && fd == -1 && !offset);
    assert(protection == (PROT_READ | PROT_WRITE) && flags == (MAP_PRIVATE | MAP_ANON));
    ++maps;
    if (map_fail) return MAP_FAILED;
    table = mmap(at, size, protection, flags, fd, offset);
    assert(table != MAP_FAILED && table);
    /* A mapping appeared between the optimistic probe and publication. */
    if (late_adopt) assert(!pw_wine_dmem_adopt(&dmem, late_adopt, PAGE));
    return table;
}

static int test_flex_unmap(void *at, size_t size)
{
    if (at != table) return munmap(at, size);
    assert(!dmem.lock && at && size == index_bytes);
    ++unmaps;
    if (unmap_fail) return -1;
    table = NULL;
    return munmap(at, size);
}

int main(void)
{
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
    assert(!probes && !maps && !unmaps);

    query_fail = 1;
    errno = EDOM;
    assert(!__wine_ps5_can_defer(start, bytes) && errno == EDOM);
    query_fail = 0;
    low_before = 1;
    assert(!__wine_ps5_can_defer(start, bytes) && !maps);
    low_before = 0;
    map_fail = 1;
    assert(!__wine_ps5_can_defer(start, bytes) && !table);
    map_fail = 0;
    late_adopt = (uintptr_t)start + 2 * gib;
    assert(!__wine_ps5_can_defer(start, bytes) && !table && unmaps == 1);
    assert(dmem.runs == runs && dmem.run_count == 3 && runs[1].address == late_adopt);
    assert(!pw_wine_dmem_replace(&dmem, late_adopt, PAGE, 0));
    late_adopt = 0;
    low_after = 1;
    assert(!__wine_ps5_can_defer(start, bytes) && !table && unmaps == 2);
    unmap_fail = 1;
    assert(!__wine_ps5_can_defer(start, bytes) && table && unmaps == 3);
    assert(!__wine_ps5_can_defer(start, bytes) && table && unmaps == 4);
    assert(maps == 4 && dmem.runs == runs && pc5_run_limit() == RUNS);
    low_after = unmap_fail = 0;
    errno = ERANGE;
    assert(__wine_ps5_can_defer(start, bytes) && errno == ERANGE);
    assert(table && dmem.runs == table && maps == 4 && unmaps == 4);
    assert(pc5_run_limit() == PC5_LARGE_RUNS && dmem.run_count == 2);
    assert(!memcmp(dmem.runs, runs, 2 * sizeof(*runs)) && base[0] == 0x35);
    assert(attempts == 1 && used == PAGE && dmem.stats.backed_bytes == PAGE);
    const unsigned before = probes;
    assert(__wine_ps5_can_defer(start, span - 34 * PAGE));
    assert(!__wine_ps5_can_defer(start, span - 33 * PAGE));
    assert(!__wine_ps5_can_defer(base, bytes));

    /* Touch the end, middle and start in reverse order. Never zero a
     * neighbouring mapping. Return each new allocation in LIFO order. */
    unsigned char *targets[] = {start + bytes - PAGE, start + bytes / 2, start};
    for (unsigned i = 0; i < 3; ++i) {
        assert(!__wine_ps5_zero_commit(targets[i], PAGE));
        assert(targets[i][0] == 0 && targets[i][PAGE - 1] == 42);
        targets[i][0] = 0x60 + i;
        assert(!__wine_ps5_can_defer(start, bytes));
    }
    assert(used == 4 * PAGE && dmem.stats.backed_bytes == 4 * PAGE);
    for (int i = 2; i >= 0; --i) {
        assert(targets[i][0] == 0x60 + i && base[0] == 0x35);
        assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)targets[i], PAGE, 0));
    }
    /* Actual sparse ownership crosses the original capacity. Recovery
     * must still poll the pool past the old high-water mark. */
    for (size_t i = 0; i <= RUNS; ++i)
        assert(!pw_wine_dmem_adopt(&dmem, (uintptr_t)start + 2 * i * PAGE, PAGE));
    assert(dmem.run_count > RUNS && !dmem.stats.table_full && dmem.runs == table);
    assert(!__wine_ps5_can_defer(start + 4 * gib, bytes));
    assert(__wine_ps5_can_defer(start + 4 * gib + PAGE, bytes));
    size_t capacity = 0, extent = 0;
    largest_extent = PAGE;
    assert(__wine_ps5_pool_recount(PAGE, &capacity, &extent) == PAGE && capacity == pool);
    assert(probes == before && maps == 4 && unmaps == 4);
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)base, span + 2 * PAGE, 0));
    assert(!dmem.run_count && !dmem.stats.backed_bytes && !used && !alias);
    assert(!munmap(table, index_bytes) && !munmap(raw, total) && !close(physical));
    puts("large clean commit: 3 GiB deferred, 3 sparse faults, 131073 adopted runs, mapping failures OK");
    return 0;
}
