/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _DEFAULT_SOURCE
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "radv_ps5_platform.h"

#define MiB (UINT64_C(1) << 20)
#define MAX2(a,b) ((a) > (b) ? (a) : (b))
#define DIV_ROUND_UP(a,b) (((a) + (b) - 1) / (b))
#define align(a,b) (DIV_ROUND_UP(a,b) * (b))
#define align64 align
#define PS5_KERNEL_DIRECT_ALIGNMENT UINT64_C(0x10000)
static uint64_t util_next_power_of_two64(uint64_t n) { assert(n && !(n & (n-1))); return n; }
enum { PS5_KERNEL_PROT_CPU_READ = 1, PS5_KERNEL_PROT_CPU_WRITE = 2, PS5_KERNEL_PROT_CPU_EXEC = 4,
       PS5_KERNEL_PROT_GPU_READ = 16, PS5_KERNEL_PROT_GPU_WRITE = 32, PS5_KERNEL_MAP_FIXED = 16 };
typedef bool simple_mtx_t;
#define SIMPLE_MTX_INITIALIZER false
#define simple_mtx_init(m, type) (*(m) = false)
static void simple_mtx_lock(bool *m) { assert(!*m); *m = true; }
static void simple_mtx_unlock(bool *m) { assert(*m); *m = false; }
#include "granules.inc"
static struct radv_ps5_granules radv_ps5_window_replay;
#ifndef PC5_TEST_BATCH_MAP
#define sceKernelReserveVirtualRange(...) (abort(), -1)
#endif

#ifdef PC5_TEST_PAGE_EXTENTS
/* R108 measured 70 MiB in large pieces and 918339584 additional bytes
 * at 4800 mappings. Individual holes and clock costs are synthetic. */
#define PAGE RADV_PS5_PAGE_BYTES
#define REQUEST UINT64_C(1605763072)
#define NO_MEMORY ((int32_t)0x8002000cu)
enum scenario { STEADY, NATIVE, DIRECT, RESERVE_SHORT, STALLED, SLOW, EXPIRED, HARD_ERROR, LATE_MAP, SMALL, EARLY,
                MIXED, QUERY_COST, DRIFT, PAUSE, DEPLETED, PRIOR,
                DENSE, SINGLES, PAIRS, TAIL_A, TAIL_B, DENSE_STOP, DENSE_EARLY, DENSE_CAP };
static enum scenario mode;
static struct { size_t length; void *va; } runs[32768];
static unsigned count, released, unmapped, queries, rejected, reserves, last_probe, tiny_probes;
static size_t mapped, request;
#ifdef PC5_TEST_BATCH_MAP
static unsigned group_calls, group_parts, group_reservations, scalar_maps;
static size_t unit, reservation;
#endif

/* R111 at 3376 blocks: 313114624 direct bytes, including 4 MiB in
 * whole granules. Simulate a dip after the 200 ms throughput sample.
 * Keep syscall time independent of probe savings in the first replay. */
static uint64_t mixed_time(void)
{
    if (mode == QUERY_COST)
        return count * UINT64_C(30000) + queries * UINT64_C(46000);
    if (mode == PRIOR) {
        if (count <= 3712) return count * UINT64_C(200000000) / 3712;
        if (count <= 3968) return UINT64_C(200000000) + (count - 3712) * UINT64_C(50925000) / 256;
        return UINT64_C(250925000) + (count - 3968) * UINT64_C(65000);
    }
    if (count <= 3120)
        return count * UINT64_C(200000000) / 3120;
    if (count <= 3360)
        return UINT64_C(200000000) + (count - 3120) * UINT64_C(49000000) / 240;
    if (count <= 3376)
        return UINT64_C(249000000) + (count - 3360) * UINT64_C(4496000) / 16;
    if (mode == PAUSE) return UINT64_C(300000000);
    return UINT64_C(253496000) + (count - 3376) * (mode == DRIFT ? UINT64_C(200000) : UINT64_C(65000));
}

/* R112 checkpoint totals are measured. The individual lengths, temporary
 * slowdown and time after each refusal are synthetic. A tail costs one
 * allocation and map per fragment even if its size query was skipped. */
static uint64_t dense_time(void)
{
    if (mode == TAIL_A || mode == TAIL_B) {
        const unsigned checkpoint = mode == TAIL_A ? 6400 : 6432;
        const uint64_t elapsed = mode == TAIL_A ? 452430000 : 500273000;
        if (count <= checkpoint - 160)
            return (elapsed - 50000000) * count / (checkpoint - 160);
        if (count <= checkpoint)
            return elapsed - (checkpoint - count) * UINT64_C(312500);
        return elapsed + (count - checkpoint) * UINT64_C(50000);
    }
    if (mode == DENSE_EARLY) return count * UINT64_C(150000);
    if (mode == DENSE || mode == DENSE_STOP || mode == DENSE_CAP) {
        if (count <= 1792)
            return count * UINT64_C(256018000) / 1792;
        if (mode == DENSE_STOP) return UINT64_C(300000000);
        if (mode == DENSE_CAP && count >= 5696) return UINT64_C(750000000);
        return UINT64_C(256018000) + (count - 1792) * UINT64_C(100000);
    }
    return count * UINT64_C(100000) + queries * UINT64_C(50000);
}

uint64_t radv_ps5_now_ns(void)
{
#ifdef PC5_TEST_BATCH_MAP
    if (unit) return count * UINT64_C(9000) + queries * UINT64_C(12000) +
                     (group_calls + group_reservations + scalar_maps) * UINT64_C(8000);
#endif
    if (mode >= DENSE) return dense_time();
    if (mode >= MIXED) return mixed_time();
    if (mode == SMALL || mode == EARLY) return count >= 960 ? UINT64_C(250000000) : 0;
    if (mode == STALLED && count == 4800 && rejected > 1) return UINT64_C(300000000);
    if (mode == SLOW && count >= 4816) return UINT64_C(300000000);
    if (mode == EXPIRED && count >= 8208) return UINT64_C(750000000);
    return count <= 3 ? 0 : (count - 3) * UINT64_C(250000000) / (4800 - 3);
}

static bool native(unsigned i)
{
    return (mode == NATIVE || mode == RESERVE_SHORT || mode == EXPIRED) && i >= 4800;
}
static int64_t physical(unsigned i)
{
#ifdef PC5_TEST_BATCH_MAP
    if (unit) return i * UINT64_C(131072);
#endif
    if (mode >= DENSE) return (128 + i) * MiB + PS5_KERNEL_DIRECT_ALIGNMENT;
    if (mode >= MIXED) {
        if (i < 2) return i * 32 * MiB;
        if (i == 2) return 96 * MiB + PS5_KERNEL_DIRECT_ALIGNMENT;
        return (128 + i) * MiB + PS5_KERNEL_DIRECT_ALIGNMENT;
    }
    if (i < 3) return i * 32 * MiB;
    return (128 + i) * MiB + PS5_KERNEL_DIRECT_ALIGNMENT + (native(i) ? PAGE : 0);
}
static size_t extent(unsigned i)
{
#ifdef PC5_TEST_BATCH_MAP
    if (unit) return unit;
#endif
    if (mode == SINGLES || mode == DENSE_EARLY) return PAGE;
    if (mode == PAIRS) return 2 * PAGE;
    if (mode == TAIL_A || mode == TAIL_B) {
        if (i < 4000) return 6 * PAGE;
        if (i < (mode == TAIL_A ? 5964 : 6224)) return 2 * PAGE;
        return PAGE;
    }
    if (mode >= DENSE) return (i < 800 ? 3 : i < 1682 ? 2 : 1) * PAGE;
    if (mode >= MIXED) {
        /* Synthetic descending hole sizes. 16 early changes correspond
         * to 97 predictions and 16 stale sizes in the old allocator. */
        if (i < 2) return 2 * MiB;
        if (i == 2) return 110 * PAGE;
        if (i < 32) return 36 * PAGE;
        if (i < 145) return (35 - (i - 32) * 16 / 113) * PAGE;
        if (mode == PRIOR) {
            if (i < 401) return (19 - (i - 145) / 16) * PAGE;
            return (i < 487 ? 4 : 3) * PAGE;
        }
        if (i < 705) return (19 - (i - 145) / 35) * PAGE;
        if (i < 838) return 4 * PAGE;
        return 3 * PAGE;
    }
    if (i < 3) return (i < 2 ? 24 : 22) * MiB;
    return (i < 3287 ? 12 : 11) * PAGE;
}
static int64_t sceKernelGetDirectMemorySize(void) { return 12 * 1024 * MiB; }
static int sceKernelAvailableDirectMemorySize(int64_t lo, int64_t hi, size_t alignment,
                                             int64_t *start, size_t *bytes)
{
    assert(lo >= 0 && lo < hi && hi <= sceKernelGetDirectMemorySize());
    if (mapped == request) {
        assert(alignment == PAGE);
        ++reserves;
        *start = 11 * 1024 * MiB;
        *bytes = (mode == RESERVE_SHORT ? 31 : 32) * PAGE;
        return *start >= lo && *start + (int64_t)*bytes <= hi ? 0 : NO_MEMORY;
    }
    assert(!lo && hi == sceKernelGetDirectMemorySize());
    ++queries;
    last_probe = count;
    *start = physical(count);
    *bytes = extent(count);
    if (mode >= DENSE) {
        if (alignment == RADV_PS5_LARGE_BYTES) *bytes = 0;
        else {
            assert(alignment == PS5_KERNEL_DIRECT_ALIGNMENT);
            if (count >= 512 && *bytes <= 2 * PAGE) ++tiny_probes;
        }
        return 0;
    }
    if (mode >= MIXED) {
        if (mode == DEPLETED && count == 4000) return NO_MEMORY;
        if (alignment == RADV_PS5_LARGE_BYTES) {
            if (!count) *bytes = 3899392;
            else if (count >= 2) *bytes = 0;
        } else assert(alignment == PS5_KERNEL_DIRECT_ALIGNMENT);
        return 0;
    }
    if (count == 4800) assert(mapped == UINT64_C(991739904));
    if (alignment == RADV_PS5_LARGE_BYTES && count >= 3) *bytes = 0;
    else if (native(count) && alignment > PAGE) return NO_MEMORY;
    else assert(!(*start % alignment));
    return 0;
}
static int sceKernelAllocateDirectMemory(int64_t lo, int64_t hi, size_t bytes,
                                        size_t alignment, int type, int64_t *at)
{
    assert(!lo && hi == sceKernelGetDirectMemorySize() && type == RADV_PS5_DIRECT_TYPE);
    assert(count < sizeof(runs) / sizeof(runs[0]) && bytes && !(bytes % PAGE));
    if (bytes == request) return NO_MEMORY;
    if (mode >= MIXED) {
        assert(alignment == (mode < DENSE && count < 2 ? RADV_PS5_LARGE_BYTES : PS5_KERNEL_DIRECT_ALIGNMENT));
        if (bytes > extent(count) || (mode == DEPLETED && count == 4000)) {
            assert(last_probe != count);
            ++rejected;
            return NO_MEMORY;
        }
    } else if (count == 4800) {
        assert(mapped == UINT64_C(991739904));
        if (mode == HARD_ERROR || mode == STALLED) {
            assert(last_probe != count);
            ++rejected;
            return mode == HARD_ERROR ? (int32_t)0x80020016u : NO_MEMORY;
        }
    }
    if (bytes > extent(count) || (native(count) && alignment != PAGE)) {
        assert(last_probe != count && (count == 3287 || count == 4800));
        ++rejected;
        return mode == DIRECT ? (int32_t)0x80020023u : NO_MEMORY;
    }
    if (mode < MIXED && count == 3287) assert(last_probe == count && alignment == PS5_KERNEL_DIRECT_ALIGNMENT);
    *at = physical(count);
    assert(!(*at % alignment) && *at + (int64_t)bytes < hi);
    assert(!count || physical(count - 1) + (int64_t)runs[count - 1].length < *at);
    /* A private flexible suffix is probed again at the 128 MiB quota. */
    size_t left = request - mapped;
    if (mode < MIXED && mode != NATIVE && mode != DIRECT && left > 128 * MiB) left -= 128 * MiB;
    assert(bytes == (extent(count) < left ? extent(count) : left));
    runs[count++].length = bytes;
    return 0;
}
static int sceKernelMapDirectMemory(void **at, size_t bytes, int prot, int flags,
                                    int64_t pa, size_t alignment)
{
#ifdef PC5_TEST_BATCH_MAP
    if (unit) {
        assert(!reservation && !runs[count - 1].va);
        ++scalar_maps;
    }
#endif
    assert(prot == RADV_PS5_PROTECTION && !flags && !((uintptr_t)*at % alignment) && !(pa % alignment));
    assert((uintptr_t)*at == RADV_PS5_REGION_BASE + mapped && pa == physical(count - 1));
    assert(runs[count - 1].length == bytes);
    if (mode == LATE_MAP && count == 5003) return -1;
    runs[count - 1].va = *at;
    mapped += bytes;
    if (mode == PRIOR && count == 3968) assert(mapped == 299106304);
    if (mode >= MIXED && mode < PRIOR && count == 3376) assert(mapped == 313114624);
    if ((mode == DENSE || mode == DENSE_STOP) && count == 1792) assert(mapped == 70025216);
    if (mode == TAIL_A && count == 6400) assert(mapped == 464715776);
    if (mode == TAIL_B && count == 6432) assert(mapped == 469499904);
    return 0;
}
static int sceKernelMunmap(void *at, size_t bytes)
{
    assert(unmapped < count && runs[unmapped].va == at && runs[unmapped].length == bytes);
    runs[unmapped++].va = NULL;
    return 0;
}
static int sceKernelReleaseDirectMemory(int64_t pa, size_t bytes)
{
    const unsigned i = mode == LATE_MAP ? (released ? released - 1 : count - 1) : released;
    assert(i < count && !runs[i].va && pa == physical(i) && runs[i].length == bytes);
    runs[i].length = 0;
    ++released;
    return 0;
}
static int sceKernelAvailableFlexibleMemorySize(size_t *bytes) { *bytes = 96 * MiB; return 0; }
#ifdef PC5_TEST_BATCH_MAP
/* The ordinary virtual aperture is not a kernel reservation. Each batch
 * must own precisely its next range before mapping any physical pages. */
static int sceKernelReserveVirtualRange(void **address, size_t bytes, int flags, size_t alignment)
{
    assert(unit && !flags && alignment == PAGE && bytes && bytes % unit == 0 && !reservation);
    assert((uintptr_t)*address == RADV_PS5_REGION_BASE + mapped && !((uintptr_t)*address % alignment));
    assert(mapped + bytes <= request && mapped + bytes == count * unit);
    for (size_t i = mapped / unit; i < count; ++i)
        assert(runs[i].length == unit && !runs[i].va);
    reservation = bytes;
    ++group_reservations;
    return 0;
}

struct map_entry {
    void *address;
    int64_t physical;
    size_t length;
    uint8_t protection, memory_type;
    uint16_t reserved;
    uint32_t operation;
};
_Static_assert(sizeof(struct map_entry) == 32 && offsetof(struct map_entry, physical) == 8 &&
               offsetof(struct map_entry, length) == 16 && offsetof(struct map_entry, protection) == 24 &&
               offsetof(struct map_entry, operation) == 28, "PC5 direct mapping ABI");

int sceKernelBatchMap(void *raw, int n, int *processed)
{
    assert(raw && n >= 2 && n <= 16 && processed && *processed == -1 && reservation == n * unit);
    assert((mapped / unit) / 16 == (count - 1) / 16);
    *processed = 0;
    for (int i = 0; i < n; ++i) {
        struct map_entry e;
        memcpy(&e, (char *)raw + i * sizeof(e), sizeof(e));
        const unsigned index = mapped / unit;
        assert(index < count && !runs[index].va && runs[index].length == unit);
        assert((uintptr_t)e.address == RADV_PS5_REGION_BASE + mapped && e.length == unit);
        assert(e.physical == physical(index) && e.protection == 0x33 && e.memory_type == RADV_PS5_DIRECT_TYPE);
        assert(!e.operation && !e.reserved);
        runs[index].va = e.address;
        mapped += unit;
        ++*processed;
    }
    ++group_calls;
    group_parts += *processed;
    reservation = 0;
    return 0;
}

/* Production placement uses the verified mask. A per-page query would
 * add a syscall for every mapping. Only the startup probe needs one. */
int32_t sceKernelQueryMemoryProtection(void *at, void **lo, void **hi, uint32_t *prot)
{
    (void)at; (void)lo; (void)hi; (void)prot;
    abort();
}
#endif
#define mmap(...) (abort(), MAP_FAILED)
#define sceKernelMprotect(at, bytes, prot) ((void)(at), (void)(bytes), abort(), -1)
#include "blocks.inc"

#ifdef PC5_TEST_BATCH_MAP
static void batch(unsigned mib, unsigned pages, unsigned enabled)
{
    struct radv_ps5_memory mem = {0};
    mode = SINGLES;
    request = mib * MiB;
    unit = pages * PAGE;
    radv_ps5_batch_units = enabled;
    count = released = unmapped = queries = rejected = reserves = last_probe = mapped = 0;
    group_calls = group_parts = group_reservations = scalar_maps = 0;
    assert(!reservation && radv_ps5_memory_alloc_bo(request, 65536, false, true, true, &mem));
    assert(mem.bytes == request && mem.block_count == count && mapped == request && count == request / unit);
    assert(mem.blocks && mem.physical == -1 && (uintptr_t)mem.cpu == RADV_PS5_REGION_BASE);
    assert(reserves && !rejected && !reservation && group_reservations == group_calls);
    assert(group_parts + scalar_maps == count);
    if (enabled & pages) {
        assert(group_calls > 1 && group_parts > count / 2);
        assert(group_calls + group_reservations + scalar_maps < count / 2);
    } else assert(!group_calls && scalar_maps == count);
    for (unsigned i = 0; i < count; ++i) {
        assert(runs[i].va == mem.cpu + i * unit && mem.blocks[i].end == (i + 1) * unit);
        assert(mem.blocks[i].physical == physical(i));
    }
    radv_ps5_memory_free(&mem);
    assert(!mem.cpu && !mem.blocks && !radv_ps5_flex_bytes && !radv_ps5_flex_lock);
    assert(released == count && unmapped == count && radv_ps5_granules_free(&radv_ps5_region, 0, radv_ps5_region.count));
    printf("RADV batch %u MiB, %u KiB: %u groups, %u scalar, %u parts, mask=%u\n",
           mib, pages * 16, group_calls, scalar_maps, count, enabled);
}
#else
static void stress(enum scenario test, bool success, unsigned expected)
{
    struct radv_ps5_memory mem = {0};
    mode = test;
    request = mode >= MIXED ? 512 * MiB : mode == SMALL ? 256 * MiB : REQUEST;
    if (mode == DENSE || mode == DENSE_STOP || mode == DENSE_CAP) request = 128 * MiB;
    if (mode == SINGLES || mode == PAIRS || mode == DENSE_EARLY) request = 96 * MiB;
    count = released = unmapped = queries = rejected = reserves = last_probe = mapped = 0;
    tiny_probes = 0;
    assert(radv_ps5_memory_alloc_bo(request, 65536, false, mode != DIRECT,
                                   mode == NATIVE || mode == DIRECT || mode >= MIXED, &mem)
           == success);
    if (success) {
        assert(mem.bytes == request && mapped == request && mem.block_count == count);
        uint64_t end = 0;
        for (unsigned i = 0; i < count; ++i) {
            end += runs[i].length;
            assert(mem.blocks[i].physical == physical(i) && mem.blocks[i].end == end);
        }
        assert(end == request);
        radv_ps5_memory_free(&mem);
    }
    assert(!mem.cpu && !mem.blocks && !radv_ps5_flex_bytes && !radv_ps5_flex_lock);
    assert(count == expected && released == count && unmapped + (mode == LATE_MAP) == count);
    assert(radv_ps5_granules_free(&radv_ps5_region, 0, radv_ps5_region.count));
    if (mode >= DENSE) {
        assert(tiny_probes <= 2 + count / 128 && queries < 512 && rejected <= 2);
        if (success) {
            assert(reserves && dense_time() <= 750000000);
            printf("RADV R112 dense: %u probes, %u mappings, %u tiny probes, simulated %" PRIu64 " us\n",
                   queries, count, tiny_probes, dense_time() / 1000);
        }
    } else if (mode >= MIXED) {
        assert(queries < count / 4 && rejected > 16 && rejected <= 16 + count / 128);
        if (mode == QUERY_COST) assert(mixed_time() < 300000000);
        if (success)
            printf("RADV R111 mixed: %u probes, %u mappings, %u misses, simulated %" PRIu64 " us\n",
                   queries, count, rejected, mixed_time() / 1000);
    } else if (mode == SMALL) assert(queries >= count && !rejected);
    else assert(queries < count / 10);
    if (mode == NATIVE || mode == RESERVE_SHORT) assert(reserves && rejected == 2);
    if (mode == STEADY) {
        assert(rejected == 1);
        printf("RADV R108 split: %u probes, %u mappings, %u stale size, exact release passed\n",
               queries, count, rejected);
    }
}
#endif
int main(void)
{
    assert(radv_ps5_granules_init(&radv_ps5_region, RADV_PS5_REGION_BASE, 2048 * MiB, 2 * MiB));
#ifdef PC5_TEST_BATCH_MAP
    for (unsigned pages = 1; pages <= 4; pages *= 2) {
        batch(128, pages, 7);
        batch(512, pages, 7);
        batch(128, pages, 7 ^ pages);
    }
#else
    stress(STEADY, true, 8208);
    stress(NATIVE, true, 8207);
    stress(DIRECT, true, 8207);
    stress(RESERVE_SHORT, false, 8208);
    stress(STALLED, false, 4800);
    stress(SLOW, false, 4816);
    stress(EXPIRED, false, 8208);
    stress(HARD_ERROR, false, 4800);
    stress(LATE_MAP, false, 5003);
    stress(SMALL, false, 960);
    stress(EARLY, false, 960);
    stress(MIXED, true, 7929);
    stress(QUERY_COST, true, 7929);
    stress(DRIFT, false, 4864);
    stress(PAUSE, false, 3392);
    stress(DEPLETED, false, 4000);
    stress(PRIOR, true, 8806);
    stress(DENSE, true, 5710);
    stress(SINGLES, true, 6144);
    stress(PAIRS, true, 3072);
    stress(TAIL_A, true, 10804);
    stress(TAIL_B, true, 10544);
    stress(DENSE_STOP, false, 1808);
    stress(DENSE_EARLY, false, 1680);
    stress(DENSE_CAP, false, 5696);
#endif
    free(radv_ps5_region.used);
    return 0;
}
#else
/* No host pages needed. Every range must be unmapped once at the returned address,
 * and only real physical offsets may be released, including offset zero. */
enum fault { OK, NO_DIRECT, SPLIT_ONLY, MAP_ERROR, MAP_MOVED, QUERY_ERROR, NO_MMAP, WRONG_HINT,
             NO_GPU, PRESSURE, NO_METADATA };
static enum fault fault;
static struct mapping { void *at; size_t bytes; bool direct; } ranges[64];
static unsigned n, attempts, maps, grants;
static size_t direct, flexible, used, largest;
static int64_t sceKernelGetDirectMemorySize(void) { return 12 * 1024 * MiB; }
static int sceKernelAvailableDirectMemorySize(int64_t lo, int64_t hi, size_t alignment,
                                             int64_t *start, size_t *bytes)
{
    assert(!lo && hi == sceKernelGetDirectMemorySize() && alignment >= PS5_KERNEL_DIRECT_ALIGNMENT);
    *start = used;
    *bytes = direct < largest ? direct : largest;
    return 0;
}
static int sceKernelAllocateDirectMemory(int64_t lo, int64_t hi, size_t bytes,
                                        size_t alignment, int type, int64_t *physical)
{
    assert(!lo && hi == sceKernelGetDirectMemorySize() && type == RADV_PS5_DIRECT_TYPE);
    assert(bytes && !(bytes % RADV_PS5_PAGE_BYTES) && alignment >= PS5_KERNEL_DIRECT_ALIGNMENT && n < 64);
    attempts++;
    if (fault == NO_DIRECT || (fault == SPLIT_ONLY && attempts == 1) || bytes > direct || bytes > largest) return -1;
    *physical = n;
    ranges[n++] = (struct mapping){NULL, bytes, true};
    used += bytes;
    direct -= bytes;
    return 0;
}
static int sceKernelMapDirectMemory(void **at, size_t bytes, int prot, int flags,
                                    int64_t physical, size_t alignment)
{
    assert(prot == RADV_PS5_PROTECTION && !flags && !((uintptr_t)*at % alignment));
    assert(ranges[physical].bytes == bytes);
    if ((n == 3 || bytes == 2 * MiB) && fault == MAP_ERROR) return -1;
    if (n == 3 && fault == MAP_MOVED) *at = ranges;
    ranges[physical].at = *at;
    return 0;
}
static int sceKernelReleaseDirectMemory(int64_t physical, size_t bytes)
{
    assert(physical >= 0 && physical < n);
    struct mapping *r = &ranges[physical];
    assert(!r->at && r->direct && r->bytes == bytes);
    r->bytes = 0;
    used -= bytes;
    direct += bytes;
    return 0;
}
int sceKernelAvailableFlexibleMemorySize(size_t *bytes)
{
    *bytes = fault == PRESSURE && grants ? 95 * MiB : flexible;
    return fault == QUERY_ERROR ? -1 : 0;
}
static void *mock_mmap(void *at, size_t bytes, int prot, int flags, int fd, long offset)
{
    assert(prot == (PROT_READ | PROT_WRITE) && flags == (MAP_PRIVATE | MAP_ANON) && fd == -1 && !offset);
    assert(n < 64 && (uintptr_t)at == (n ? (uintptr_t)ranges[n-1].at + ranges[n-1].bytes : RADV_PS5_REGION_BASE));
    assert(flexible >= bytes + 96 * MiB);
    maps++;
    if (fault == NO_MMAP) return MAP_FAILED;
    if (fault == WRONG_HINT) at = ranges;
    ranges[n++] = (struct mapping){at, bytes, false};
    flexible -= bytes;
    return at;
}
static int sceKernelMprotect(void *at, size_t bytes, int prot)
{
    assert(prot == RADV_PS5_PROTECTION && at != ranges && ranges[n-1].at == at && ranges[n-1].bytes == bytes);
    grants++;
    return fault == NO_GPU ? -1 : 0;
}
static int sceKernelMunmap(void *at, size_t bytes)
{
    unsigned i = 0;
    while (i < n && ranges[i].at != at) i++;
    assert(at && i < n && ranges[i].bytes == bytes);
    ranges[i].at = NULL;
    if (!ranges[i].direct) {
        flexible += bytes;
        ranges[i].bytes = 0;
    }
    return 0;
}
#define mmap mock_mmap
#define malloc(bytes) (fault == NO_METADATA ? NULL : malloc(bytes))
#include "blocks.inc"
#undef malloc
#undef mmap

static void check_bytes(size_t bytes, size_t pool, size_t avail, enum fault fail, bool success,
                        unsigned expect_mmap, unsigned expect_gpu, size_t expected_flex)
{
    struct radv_ps5_memory mem = {0};
    n = attempts = maps = grants = 0;
    fault = fail;
    direct = pool;
    flexible = avail;
    /* With 16 MiB fragments, all 32 direct slots are occupied before the tail. */
    largest = pool == 512 * MiB ? 16 * MiB : 274 * MiB;
    assert(radv_ps5_memory_alloc(bytes, PS5_KERNEL_DIRECT_ALIGNMENT, false, &mem) == success);
    assert(attempts && maps == expect_mmap && grants == expect_gpu);
    if (success) {
        assert(mem.bytes == bytes && (uintptr_t)mem.cpu == RADV_PS5_REGION_BASE);
        assert(mem.granules == DIV_ROUND_UP(bytes, RADV_PS5_LARGE_BYTES));
        if (n == 1 && ranges[0].direct) {
            assert(!mem.blocks && mem.physical == 0 && attempts == 1 && !expected_flex);
        } else {
            assert(mem.block_count == n && mem.physical == -1);
            if (bytes == expected_flex) assert(n == 1 && !ranges[0].direct);
        }
        uintptr_t next = RADV_PS5_REGION_BASE;
        for (unsigned i = 0; i < n; i++) {
            assert((uintptr_t)ranges[i].at == next);
            if (mem.blocks) {
                assert(mem.blocks[i].end == next - RADV_PS5_REGION_BASE + ranges[i].bytes);
                assert(mem.blocks[i].physical == (ranges[i].direct ? (int64_t)i : -1));
            }
            next += ranges[i].bytes;
        }
        assert(next == RADV_PS5_REGION_BASE + mem.bytes);
        assert(radv_ps5_flex_bytes == expected_flex && flexible == avail - expected_flex);
        if (pool == 512 * MiB) {
            /* Even if libc releases more memory, two live buffers share the cap. */
            struct radv_ps5_memory second = {0};
            direct += 16 * MiB;
            flexible += 64 * MiB;
            assert(!radv_ps5_memory_alloc_blocks(48 * MiB, 2 * MiB, &second));
            assert(maps == 1 && direct == 16 * MiB && flexible == 160 * MiB);
            direct -= 16 * MiB;
            flexible -= 64 * MiB;
        }
        radv_ps5_memory_free(&mem);
    }
    assert(!mem.cpu && !mem.blocks && !used && !radv_ps5_flex_bytes && !radv_ps5_flex_lock);
    assert(direct == pool && flexible == avail);
    for (unsigned i = 0; i < n; i++) assert(!ranges[i].bytes && !ranges[i].at);
    assert(radv_ps5_granules_free(&radv_ps5_region, 0, radv_ps5_region.count));
}

static void check(unsigned request, unsigned pool, unsigned avail, enum fault fail, bool success,
                  unsigned expect_mmap, unsigned expect_gpu)
{
    check_bytes(request * MiB, pool * MiB, avail * MiB, fail, success,
                expect_mmap, expect_gpu, (request - pool) * MiB);
}

int main(void)
{
    assert(radv_ps5_granules_init(&radv_ps5_region, RADV_PS5_REGION_BASE, 1024 * MiB, 2 * MiB));
    struct radv_ps5_memory mem = {0};
    flexible = 256 * MiB;
    assert(!radv_ps5_memory_alloc_blocks(0, 2 * MiB, &mem));
    assert(!radv_ps5_memory_alloc_blocks(UINT64_MAX, 2 * MiB, &mem));
    assert(!radv_ps5_memory_alloc(65536, 65536, true, &mem)); /* 32-bit address window stays direct. */
    assert(!mem.cpu && !maps && !grants);

    /* A 2.5 MiB request after direct exhaustion, then one smaller than a granule. */
    check_bytes(2621440, 0, 196 * MiB, OK, true, 1, 1, 2621440);
    check_bytes(2621440, 2 * MiB, 196 * MiB, OK, true, 1, 1, 524288);
    check_bytes(2621440, 2621440, 196 * MiB, SPLIT_ONLY, true, 0, 0, 0);
    check_bytes(2621440, 2 * MiB, 196 * MiB, MAP_ERROR, false, 0, 0, 0);
    check_bytes(65536, 0, 96 * MiB + 65536, OK, true, 1, 1, 65536);
    check_bytes(65536, 0, 96 * MiB + 65535, OK, false, 0, 0, 0);
    check_bytes(65536, 65536, 196 * MiB, OK, true, 0, 0, 0);
    check_bytes(8 * MiB, 8 * MiB, 196 * MiB, NO_DIRECT, true, 1, 1, 8 * MiB);
    check_bytes(8 * MiB, MiB, 196 * MiB, OK, true, 1, 1, 8 * MiB);
    check_bytes(128 * MiB + RADV_PS5_PAGE_BYTES, 0, 300 * MiB, OK, false, 0, 0, 0);
    check(128,   0, 224, OK, true, 1, 1);
    check( 64,   0, 196, NO_METADATA, false, 1, 1);
    check(  2,   0, 196, NO_GPU, false, 1, 1);
    check(  2,   0, 196, WRONG_HINT, false, 1, 0);
    check( 32,  30, 196, OK, true, 1, 1);
    check( 30,  20, 196, OK, true, 1, 1);
    check(640, 640,   0, OK, true, 0, 0);
    check(640, 550, 196, OK, true, 1, 1);
    check(640, 512, 224, OK, true, 1, 1);  /* At the cap and exactly 96 MiB left. */
    check(640, 510, 300, OK, false, 0, 0);
    check(640, 550, 185, OK, false, 0, 0);
    check(640, 550,  32, OK, false, 0, 0);
    check(640, 640, 196, MAP_ERROR, false, 0, 0);
    check(640, 640, 196, MAP_MOVED, false, 0, 0);
    check(640, 550, 196, QUERY_ERROR, false, 0, 0);
    check(640, 550, 196, NO_MMAP, false, 1, 0);
    check(640, 550, 196, WRONG_HINT, false, 1, 0);
    check(640, 550, 196, NO_GPU, false, 1, 1);
    check(640, 550, 196, PRESSURE, false, 1, 1);
    check(640, 550, 196, NO_METADATA, false, 1, 1);
    free(radv_ps5_region.used);
    puts("RADV PS5 buffers: direct, split, flexible, reserve and rollback passed");
    return 0;
}
#endif
