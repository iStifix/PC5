/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Run the actual two-phase allocator over disjoint physical holes. The
 * VM calls here verify ownership and VA offsets, never emulate GPU work. */
#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RADV_PS5_PAGE_BYTES 16384ull
#define RADV_PS5_PAGE_RESERVE (32 * RADV_PS5_PAGE_BYTES)
#define RADV_PS5_SPLIT_NS 250000000ull
#define RADV_PS5_DIRECT_TYPE 12
#define RADV_PS5_PROTECTION 0x33
enum { RADV_PS5_GROUP = 16, MAX = 80000 };
#define PAGE RADV_PS5_PAGE_BYTES
#define NOMEM ((int32_t)0x8002000c)
#define REQUIRE UINT64_C(1126563840)
struct radv_ps5_block { int64_t physical; uint64_t end; };
struct radv_ps5_memory {
    void *cpu;
    uint64_t bytes;
    int64_t physical;
    uint32_t granule, granules;
    struct radv_ps5_block *blocks;
    uint32_t block_count;
};
struct radv_ps5_map_item {
    void *address;
    int64_t physical;
    size_t length;
    unsigned char protection, type;
    uint16_t reserved;
    unsigned operation;
};
static unsigned radv_ps5_batch_units, radv_ps5_region;
static uint64_t duration, flex, mapped, elapsed, latency, space;
static unsigned nr, nalloc, nrelease, claims, queries, batches, scalar, freed_va;
static unsigned rejected, reserved, fail_alloc;
static unsigned char *target;
static struct region { int64_t at; size_t len, owned; } region[MAX];
enum behavior { NORMAL, RACE, BAD_QUERY, WRONG, PARTIAL, CORRUPT, NOMAP, UNSURE, NOHEAD, DECLINE,
                MISPLACED, DROP, NOCLOCK, FAIL_FLEX, UNEXPECTED };
static enum behavior mode;
static int64_t sceKernelGetDirectMemorySize(void) { return 12ll << 30; }
static uint64_t radv_ps5_budget_elapsed(uint64_t start) { return start ? duration : UINT64_MAX; }
#ifndef PC5_NO_TELEMETRY
static uint64_t radv_ps5_sample_us(uint64_t start) { return radv_ps5_budget_elapsed(start) / 1000; }
#endif
static bool radv_ps5_extent_shortage(int rc, bool page) { return page && rc == NOMEM; }
static uint64_t radv_ps5_flex_capacity(void) { return flex; }
static bool radv_ps5_flex_tail(void *p, uint64_t n, uint64_t *fit, bool *uncertain) {
    assert(p == target + mapped && n <= flex && !*uncertain);
    *fit = flex;
    if (mode == FAIL_FLEX) return false;
    mapped += n;
    return true;
}
static bool radv_ps5_page_headroom(int64_t pool, uint64_t start, uint64_t limit) {
    assert(pool == sceKernelGetDirectMemorySize() && start && limit && space >= RADV_PS5_PAGE_RESERVE);
    return mode != NOHEAD;
}
static void radv_ps5_granules_give(unsigned *p, unsigned id, unsigned n) {
    assert(p == &radv_ps5_region && id == 7 && n == 538 && !freed_va++);
}
static unsigned index_of(int64_t at) {
    unsigned l = 0, h = nr;
    while (l < h) {
        unsigned m = (l + h) / 2;
        if (region[m].at < at) l = m + 1;
        else h = m;
    }
    return l;
}
static int sceKernelAvailableDirectMemorySize(int64_t lo, int64_t hi, size_t align, int64_t *at, size_t *n) {
    assert(lo >= 0 && lo < hi && hi <= sceKernelGetDirectMemorySize() && align == PAGE);
    duration += 1000;
    ++queries;
    if (mode == BAD_QUERY) { *at = hi - PAGE; *n = 2 * PAGE; return 0; }
    unsigned l = index_of(lo), h = index_of(hi);
    if (l == h) return NOMEM;
    unsigned best = l + (h-l)/2;
    for (unsigned j = l; j < h; ++j) {
        unsigned k = best + j - l;
        if (k >= h) k -= h - l;
        if (!region[k].owned && region[k].at + (int64_t)region[k].len <= hi) {
            *at = region[k].at;
            *n = region[k].len;
            return 0;
        }
    }
    return NOMEM;
}
static int sceKernelAllocateDirectMemory(int64_t lo, int64_t hi, size_t n, size_t align, int type, int64_t *at) {
    assert((uint64_t)(hi - lo) == n && align == PAGE && type == 12);
    unsigned i = index_of(lo);
    assert(i < nr && region[i].at == lo && region[i].len >= n && !region[i].owned);
    duration += latency;
    ++claims;
    if (mode == WRONG) return -22;
    if (mode == UNEXPECTED && claims == 11) { *at = 0; return 0; }
    if (mode == RACE && !(claims % 601) && rejected < 20) { ++rejected; return NOMEM; }
    region[i].owned = n;
    ++nalloc;
    space -= n;
    *at = lo;
    return 0;
}
static int sceKernelReleaseDirectMemory(int64_t physical, size_t size) {
    if (mode == UNEXPECTED && !physical) return -1;
    unsigned i = index_of(physical);
    assert(i < nr && region[i].owned == size && size);
    region[i].owned = 0;
    space += size;
    ++nrelease;
    return 0;
}
static int sceKernelReserveVirtualRange(void **p, size_t n, int flags, size_t align) {
    assert(*p == target + mapped && !flags && align == PAGE && n && !reserved);
    if (mode == DECLINE) return -1;
    if (mode == MISPLACED) *p = target + 1;
    ++reserved;
    return 0;
}
static int sceKernelBatchMap(void *data, int count, int *done) {
    struct radv_ps5_map_item *list = data;
    assert(reserved == 1 && count == 16);
    ++batches;
    duration += 20000;
    size_t next = mapped;
    for (int i = 0; i < count; i++) {
        struct radv_ps5_map_item *e = &list[i];
        assert(e->address == target + next && e->protection == 0x33 && e->type == 12 && !e->reserved && !e->operation);
        assert(region[index_of(e->physical)].owned == e->length);
        next += e->length;
    }
    if (batches == 3 && (mode == PARTIAL || mode == CORRUPT || mode == UNSURE)) {
        *done = 7;
        if (mode == CORRUPT) list[3].length++;
        return -5;
    }
    *done = count;
    mapped = next;
    reserved = 0;
    return 0;
}
static bool radv_ps5_batch_rights(void *p, size_t n) { (void)p; (void)n; abort(); }
static int sceKernelMunmap(void *p, size_t n) {
    assert(reserved && n && (p == target + mapped || p == target + 1));
    --reserved;
    return mode == UNSURE ? -1 : 0;
}
static int sceKernelMapDirectMemory(void **p, size_t n, int prot, int flags, int64_t physical, size_t align) {
    assert(*p == target + mapped && region[index_of(physical)].owned == n && prot == 0x33 && !flags && align == PAGE);
    ++scalar;
    if (mode == NOMAP || (mode == DROP && scalar == 2)) return -5;
    mapped += n;
    return 0;
}
static bool radv_ps5_blocks_give(uint8_t *base, const struct radv_ps5_block *b, unsigned count) {
    assert(base == target);
    uint64_t at = 0;
    for (unsigned i = 0; i < count; i++) {
        assert(b[i].end > at && b[i].end <= mapped);
        if (b[i].physical >= 0) sceKernelReleaseDirectMemory(b[i].physical, b[i].end - at);
        at = b[i].end;
    }
    assert(at == mapped);
    mapped = 0;
    return mode != DROP;
}
static void *try_malloc(size_t size) { return fail_alloc && !--fail_alloc ? NULL : malloc(size); }
#define malloc try_malloc
#include "radv_ps5_scatter.h"
#undef malloc

static void reset(enum behavior how, uint64_t capacity, unsigned units) {
    space = capacity;
    duration = flex = mapped = 0;
    nr = nalloc = nrelease = claims = queries = batches = scalar = freed_va = rejected = reserved = fail_alloc = 0;
    mode = how;
    latency = 6000;
    int64_t cursor = PAGE;
    while (capacity) {
        unsigned n = units ? units : 1 + (nr * 3) % 5;
        size_t bytes = (uint64_t)n * PAGE;
        if (bytes > capacity) bytes = capacity;
        assert(nr < MAX);
        region[nr++] = (struct region){cursor, bytes, 0};
        capacity -= bytes;
        cursor += bytes + PAGE;
    }
    radv_ps5_batch_units = 7;
    pc5_scatter_batch = 1;
}
static void place(int expected) {
    struct radv_ps5_memory mem = {0};
    int status = pc5_scatter_place(target, sceKernelGetDirectMemorySize(), REQUIRE, mode != NOCLOCK,
                                   !flex, 7, 538, &mem);
    elapsed = duration;
    assert(status == expected && !reserved);
    if (expected == 1) {
        assert(mem.cpu == target && mem.physical == -1 && mem.bytes == REQUIRE && !freed_va);
        assert(mem.blocks && mem.block_count && mapped == REQUIRE && mem.blocks[mem.block_count-1].end == REQUIRE);
        assert(radv_ps5_blocks_give(mem.cpu, mem.blocks, mem.block_count));
        free(mem.blocks);
    } else {
        assert(!mem.cpu && !mem.blocks && !mapped);
        assert(freed_va == (unsigned)(!expected && mode != CORRUPT && mode != UNSURE && mode != DROP));
    }
    assert(nalloc == nrelease + ((mode == CORRUPT || mode == UNSURE) ? 16u : 0u));
}
int main(void) {
    target = malloc(REQUIRE);
    assert(target);
    pc5_scatter_probe(); /* Missing shape evidence may not launch an untested batch. */
    const uint64_t measured = UINT64_C(1143373824);
    reset(NORMAL, measured, 0);
    place(1);
    assert(batches && nalloc > 22000);
    printf("PS5 scatter: %" PRIu64 " bytes in %u physical runs, %u queries and %u mixed groups, modeled %" PRIu64 " us\n",
           REQUIRE, nalloc, queries, batches, elapsed / 1000);
    reset(NORMAL, measured, 1);
    place(1);
    assert(nalloc > 65536 && elapsed <= PC5_SCATTER_NS);
    reset(RACE, measured, 0); place(1); assert(rejected == 20);
    reset(NORMAL, REQUIRE - PAGE, 0); place(0); assert(!nalloc);
    reset(NORMAL, REQUIRE, 0); place(0); assert(!nalloc);
    reset(NORMAL, REQUIRE + PC5_SCATTER_RESERVE, 0); place(1);
    reset(NORMAL, REQUIRE - (16ull<<20), 0); flex = 32ull << 20; place(1);
    reset(FAIL_FLEX, REQUIRE - (16ull<<20), 0); flex = 32ull << 20; place(0);
    reset(BAD_QUERY, measured, 0); place(0); assert(!nalloc);
    reset(WRONG, measured, 0); place(-1);
    reset(UNEXPECTED, measured, 0); place(0); assert(nrelease == 10);
    reset(NOCLOCK, measured, 0); place(-1);
    reset(PARTIAL, measured, 0); place(1); assert(scalar && batches == 3);
    reset(DECLINE, measured, 0); place(1); assert(scalar == nalloc);
    reset(MISPLACED, measured, 0); place(1); assert(scalar == nalloc);
    reset(CORRUPT, measured, 0); place(0);
    assert(!pc5_scatter_batch);
    reset(UNSURE, measured, 0); place(0); assert(!pc5_scatter_batch);
    reset(NORMAL, measured, 0); radv_ps5_batch_units = 3; place(1); assert(!batches);
    reset(NOMAP, measured, 0); pc5_scatter_batch = 0; place(0);
    reset(DROP, measured, 0); pc5_scatter_batch = 0; place(0);
    reset(NOHEAD, measured, 0); place(0);
    reset(NORMAL, measured, 0); latency = 60000; place(0); assert(elapsed >= PC5_SCATTER_NS);
    for (unsigned step = 1; step <= 7; ++step) {
        reset(NORMAL, measured, 0); fail_alloc = step; place(0); assert(!nalloc);
    }
    free(target);
    puts("Scatter ownership, racing claims, reserve, flexible tail, hard deadlines and partial groups passed");
}
