/* SPDX-License-Identifier: LGPL-2.1-or-later
 * cc -O2 -Wall -Wextra -Werror -I"$PW/tests" tests/test_wine_dmem_pressure.c \
 *    "$PW/wine/ps5/pw_wine_dmem.c" -o /tmp/pc5-dmem-pressure
 * Reuse the kernel model from the pinned prospero-win source tree. */
#define main model_main
#include "test_pw_wine_dmem.c"
#undef main

static unsigned queries;
static int largest_extent(void *context, size_t *bytes)
{
    unsigned best = 0, n = 0;
    queries++;
    (void)context;
    for (unsigned p = 0; p < PHYS_PAGES; p++) {
        n = allocated[p] ? 0 : n + 1;
        if (n > best) best = n;
    }
    *bytes = best * PAGE;
    return 0;
}

static unsigned spills;
static int spill_once(uintptr_t address, size_t bytes, unsigned protection)
{
    if (spills++) return -1;
    assert(bytes == PAGE && state[page_of(address)] == RESERVED);
    assert(mmap((void *)address, bytes, host_prot(protection),
                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == (void *)address);
    state[page_of(address)] = FOREIGN;
    return 0;
}

static void mixed(void)
{
    const uintptr_t start = at(10);
    const size_t span = 3 * PAGE;
    assert(!pw_wine_dmem_protect(&dmem, at(11), PAGE, 3));
    *(unsigned char *)at(11) = 0x5a;
    /* One live page between two holes. Only enough DMEM for the first. */
    for (unsigned p = 2; p < PHYS_PAGES; p++) allocated[p] = 1;
    for (unsigned trial = 0; trial < 100; trial++) {
        assert(pw_wine_dmem_protect(&dmem, start, span, 1) == -1);
        assert(state[10] == RESERVED && state[12] == RESERVED && !allocated[1]);
        assert(dmem.run_count == 1 && dmem.stats.backed_bytes == PAGE);
        assert(prot_of[11] == 3 && *(unsigned char *)at(11) == 0x5a);
    }
    allocated[1] = 1;
    dmem.map_gap = spill_once;
    assert(pw_wine_dmem_protect(&dmem, start, span, 3) == -1);
    assert(spills == 2 && state[10] == RESERVED && state[12] == RESERVED);
    dmem.map_gap = NULL;
    for (unsigned p = 1; p < PHYS_PAGES; p++) allocated[p] = 0;
    dmem.run_capacity = 2;
    assert(pw_wine_dmem_protect(&dmem, start, span, 3) == -1);
    assert(dmem.stats.table_full && allocated_pages() == 1 && state[10] == RESERVED);
    dmem.run_capacity = 3;
    fail_map = 2;
    assert(pw_wine_dmem_protect(&dmem, start, span, 3) == -1);
    assert(allocated_pages() == 1 && state[10] == RESERVED && state[12] == RESERVED);
    fail_protect = 3;
    assert(pw_wine_dmem_protect(&dmem, start, span, 1) == -1);
    assert(allocated_pages() == 1 && state[10] == RESERVED && state[12] == RESERVED);
    assert(!pw_wine_dmem_protect(&dmem, start, span, 1));
    assert(allocated_pages() == 3 && dmem.run_count == 3 && dmem.stats.backed_bytes == span);
    assert(!*(unsigned char *)at(10) && *(unsigned char *)at(11) == 0x5a && !*(unsigned char *)at(12));
    assert(!pw_wine_dmem_replace(&dmem, start, span, 0));
    assert(!allocated_pages() && !dmem.run_count);
}

static int reject_unmap(void *ctx, uintptr_t address, size_t bytes)
{
    (void)ctx;
    (void)address;
    (void)bytes;
    return -1;
}

static int checked_release(void *ctx, int64_t offset, size_t bytes)
{
    for (size_t i = 0; i < bytes; i += PAGE) assert(!mapped_anywhere(offset + (int64_t)i));
    return model_release(ctx, offset, bytes);
}

static void failed_rollback(void)
{
    dmem.ops.release = checked_release;
    dmem.ops.unmap = reject_unmap;
    dmem.run_capacity = 4;
    /* Two live pages, two staged gaps and no slot for a third gap.
     * Recover both staged records even when the table fills exactly. */
    assert(!pw_wine_dmem_protect(&dmem, at(11), PAGE, 3));
    assert(!pw_wine_dmem_protect(&dmem, at(13), PAGE, 3));
    assert(pw_wine_dmem_protect(&dmem, at(10), 5 * PAGE, 3) == -1);
    assert(prot_of[10] == 0 && prot_of[12] == 0 && state[14] == RESERVED);
    assert(prot_of[11] == 3 && prot_of[13] == 3 && allocated_pages() == 4);
    check_consistent();
    dmem.ops.unmap = model_unmap;
    assert(!pw_wine_dmem_replace(&dmem, at(10), 5 * PAGE, 0));
    assert(!allocated_pages() && !dmem.run_count);

    /* Split stopped by a full table before normal zero-fill. A failed
     * rollback forbids the MAP_FIXED spill and keeps every mapped byte. */
    largest_block = 1;
    dmem.run_capacity = 2;
    dmem.ops.unmap = reject_unmap;
    dmem.map_gap = spill_once;
    spills = 0;
    assert(pw_wine_dmem_protect(&dmem, at(10), 3 * PAGE, 3) == -1);
    assert(!spills && allocated_pages() == 2 && state[12] == RESERVED);
    assert(prot_of[10] == 0 && prot_of[11] == 0);
    check_consistent();
    dmem.ops.unmap = model_unmap;
    dmem.map_gap = NULL;
    largest_block = 0;
    assert(!pw_wine_dmem_protect(&dmem, at(10), 2 * PAGE, 1));
    for (size_t i = 0; i < 2 * PAGE; ++i) assert(!*(unsigned char *)(at(10) + i));
    assert(!pw_wine_dmem_replace(&dmem, at(10), 3 * PAGE, 0));
    assert(!allocated_pages() && !dmem.run_count);
    dmem.run_capacity = RUNS;
    dmem.ops.release = model_release;
}

static void fragmented(void)
{
    /* 64 pages free in exactly 32 extents, the largest has 33 pages. */
    for (unsigned p = 33; p < PHYS_PAGES; p++) allocated[p] = p % 2 || p > 94;
    assert(PHYS_PAGES - allocated_pages() == 64);
    dmem.run_capacity = 32;
    dmem.ops.split = model_split;
    assert(!pw_wine_dmem_protect(&dmem, at(20), 64 * PAGE, 3));
    assert(split_blocks == 32 && dmem.run_count == 32 && runs[0].bytes == 33 * PAGE);
    assert(allocated_pages() == PHYS_PAGES && dmem.stats.backed_bytes == 64 * PAGE);
    assert(!pw_wine_dmem_replace(&dmem, at(20), 64 * PAGE, 0));
    assert(PHYS_PAGES - allocated_pages() == 64 && !dmem.run_count);
    memset(allocated, 0, sizeof(allocated));
    dmem.run_capacity = RUNS;
}

static uint64_t now, step;
static uint64_t split_clock(void)
{
    now += step;
    return now;
}

static void native_fragments(void)
{
    /* Real R92 commitment, 4 MiB. No adjacent pages. A forced failure
     * at the old boundary and a timed-out walk must return every byte. */
    const unsigned first = 20, n = 256;
    const size_t size = n * PAGE;
    dmem.ops.largest = largest_extent;
    dmem.ops.split = model_split;
    assert(!pw_wine_dmem_protect(&dmem, at(330), PAGE, 3));
    *(unsigned char *)at(330) = 97;
    for (unsigned i = 1; i < PHYS_PAGES; ++i) allocated[i] = i & 1;
    unsigned original = allocated_pages();
    assert(pw_wine_dmem_protect(&dmem, at(first), size, 3) == -1);
    assert(allocated_pages() == original && dmem.run_count == 1);
    dmem.split_clock = split_clock;
    step = 32000000;
    assert(pw_wine_dmem_protect(&dmem, at(first), size, 3) == -1);
    assert(allocated_pages() == original && dmem.run_count == 1);
    step = 1000;
    fail_map = 217;
    assert(pw_wine_dmem_protect(&dmem, at(first), size, 3) == -1);
    assert(allocated_pages() == original && dmem.run_count == 1);
    fail_protect = 245;
    assert(pw_wine_dmem_protect(&dmem, at(first), size, 1) == -1);
    assert(allocated_pages() == original && dmem.run_count == 1);
    for (unsigned trial = 0; trial < 3; ++trial) {
        dmem.run_capacity = trial ? n + 1 : RUNS;
        queries = 0;
        assert(!pw_wine_dmem_protect(&dmem, at(first), size, 1));
        assert(split_blocks == n && dmem.run_count == n + 1 && queries == 1);
        assert(allocated_pages() == original + n && dmem.stats.backed_bytes == (n + 1) * PAGE);
        assert(*(unsigned char *)at(330) == 97 && runs[n].address == at(330));
        for (unsigned j = first; j < first + n; ++j) {
            assert(runs[j - first].address == at(j) && prot_of[j] == 1);
            assert(phys_of[j] == runs[j - first].offset && !*(unsigned char *)at(j));
        }
        assert(!pw_wine_dmem_replace(&dmem, at(first), size, 0));
        assert(allocated_pages() == original && dmem.run_count == 1);
    }
    dmem.run_capacity = RUNS;
    /* Two staged gaps around an existing live page. */
    assert(!pw_wine_dmem_protect(&dmem, at(100), PAGE, 3));
    *(unsigned char *)at(100) = 23;
    fail_map = 245;
    assert(pw_wine_dmem_protect(&dmem, at(first), size, 3) == -1);
    assert(allocated_pages() == original + 1 && dmem.run_count == 2);
    assert(!pw_wine_dmem_protect(&dmem, at(first), size, 3));
    assert(*(unsigned char *)at(100) == 23 && *(unsigned char *)at(330) == 97);
    assert(!pw_wine_dmem_replace(&dmem, at(first), size, 0));
    assert(!pw_wine_dmem_replace(&dmem, at(330), PAGE, 0));
    for (unsigned i = 1; i < PHYS_PAGES; i += 2) allocated[i] = 0;
    assert(!allocated_pages() && !dmem.run_count && !dmem.stats.backed_bytes);
    dmem.split_clock = NULL;
    puts("Wine DMEM 4 MiB over 256 isolated pages, 1 extent query, rollback, timeout and live islands passed");
}

int main(int argc, char **argv)
{
    const size_t bytes = (PAGES + 1) * PAGE;
    void *raw = mmap(NULL, bytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(raw != MAP_FAILED);
    space = (uint8_t *)(((uintptr_t)raw + PAGE - 1) & ~(uintptr_t)(PAGE - 1));
    phys_fd = memfd_create("pc5-pressure", 0);
    assert(phys_fd >= 0 && !ftruncate(phys_fd, PHYS_PAGES * PAGE));
    assert(!pw_wine_dmem_init(&dmem, &ops, runs, RUNS, 1));
    assert(!pw_wine_dmem_add_region(&dmem, at(0), PAGES * PAGE, 0));
    dmem.ops.largest = largest_extent;
    if (argc == 1 || !strcmp(argv[1], "mixed")) mixed();
    if (argc == 1 || !strcmp(argv[1], "fragmented")) fragmented();
    if (argc == 1 || !strcmp(argv[1], "rollback")) failed_rollback();
    if (argc == 1 || !strcmp(argv[1], "native")) native_fragments();
    assert(!close(phys_fd) && !munmap(raw, bytes));
    puts("Wine DMEM pressure passed");
    return 0;
}
