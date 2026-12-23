/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "radv_ps5_platform.h"

#define PC5_TEST_BATCH_MAP 1
#define MIN2(a,b) ((a) < (b) ? (a) : (b))
#define MAX2(a,b) ((a) > (b) ? (a) : (b))
#define align64(a,b) (((a) + (b) - 1) & ~((b) - 1))
#define PS5_KERNEL_DIRECT_ALIGNMENT UINT64_C(65536)
#define RADV_PS5_DIRECT_TYPE 12
#define RADV_PS5_PROTECTION 0x33
#define PS5_KERNEL_MAP_FIXED 16
#include "batch.inc"
#define simple_mtx_lock(p) abort()
#define simple_mtx_unlock(p) abort()
#define p_atomic_read(p) (*(p))
static uint64_t radv_ps5_flex_bytes;
static uint64_t radv_ps5_allocated_bytes;
static unsigned extent_reads;
uint64_t radv_ps5_memory_available_bytes(void) { ++extent_reads; return 65536; }
typedef enum { VK_ERROR_OUT_OF_HOST_MEMORY = -1, VK_ERROR_OUT_OF_DEVICE_MEMORY = -2 } VkResult;
static int radv_ps5_region, radv_ps5_window_replay;
static void radv_ps5_granules_give(int *region, unsigned index, unsigned count)
{
    assert(region == &radv_ps5_region && !index && !count);
}
static uint64_t util_next_power_of_two64(uint64_t x) { assert(x && !(x & (x-1))); return x; }
enum { REQUEST = 16777344, BYTES = 16793600, EXTENT = 4833280 };
enum mode { NORMAL, METADATA, RESERVE, OUTSIDE, UNALIGNED, EXHAUSTED, ALLOC, MAP, MOVED, TIMEOUT,
            R90_SPLIT, R90_START, R90_RETRY, R90_RESERVE, R90_SHORT, R90_LATE_MAP,
            R120_SCALAR, R120_BATCH, R120_PARTIAL, R120_GUARD, R120_CAP, R120_LARGER, R120_STRICT,
            R120_RACE, R120_REPEAT, R120_REPROBE_CAP, R120_LATE_GUARD, R120_CHANGED, R120_REORDER };
static enum mode mode;
static unsigned n, live, mapped, reserves, queries, native;
static size_t bound, largest;
static unsigned batch_calls, batch_pages, scalar, suffixes, guard_checks, native_queries;
static unsigned aborted_at, partial_live, races, refreshes;
static uint64_t elapsed;
static size_t span, required_alignment;
static uint64_t start;
static int fd;
static uint8_t *cpu;
static struct { int64_t phys; size_t bytes; void *va; } blocks[2048];

uint64_t radv_ps5_now_ns(void)
{
    if (mode == TIMEOUT && n >= 32) return UINT64_C(125000001);
    if (mode >= R120_SCALAR) return UINT64_C(1000000000) + elapsed;
    return 0;
}
static int64_t sceKernelGetDirectMemorySize(void) { return 12288LL << 20; }
static int sceKernelReserveVirtualRange(void **at, size_t size, int flags, size_t alignment)
{
    assert(!*at && !flags && size == span && alignment == required_alignment);
    assert(!reserves && !bound && !n);
    if (mode == RESERVE) return -1;
    start = RADV_PS5_WINDOW_BASE + (mode == UNALIGNED ? RADV_PS5_PAGE_BYTES : 0);
    if (mode == OUTSIDE) start += RADV_PS5_WINDOW_BYTES - (span > required_alignment ? required_alignment : 0);
    *at = (void *)(uintptr_t)start;
    ++reserves;
    return 0;
}
static int sceKernelAvailableDirectMemorySize(int64_t lo, int64_t hi, size_t alignment,
                                              int64_t *at, size_t *bytes)
{
    ++queries;
    if (bound == span) {
        assert(alignment == RADV_PS5_PAGE_BYTES && !reserves);
        if (lo || hi != sceKernelGetDirectMemorySize()) return -1;
        *at = 0;
        ++guard_checks;
        *bytes = (mode == R90_RESERVE || mode == R120_GUARD ? 31 : 32) * RADV_PS5_PAGE_BYTES;
        return 0;
    }
    assert(!lo && hi == sceKernelGetDirectMemorySize() && reserves == 1);
    if (mode == R120_STRICT && !n) assert(alignment == required_alignment);
    else assert(alignment == PS5_KERNEL_DIRECT_ALIGNMENT || alignment == RADV_PS5_PAGE_BYTES);
    if (alignment == RADV_PS5_PAGE_BYTES) {
        ++native_queries;
        if (races > refreshes) ++refreshes;
    }
    if (mode == EXHAUSTED && n == 2) return -1;
    if (mode >= R120_SCALAR) {
        /* One 16 KiB extent even at 64 KiB alignment. Permit longer
         * native extents only after a real query at the new alignment. */
        largest = (mode == R120_LARGER && alignment == RADV_PS5_PAGE_BYTES ? 4 : 1) * RADV_PS5_PAGE_BYTES;
    } else if (mode >= R90_SPLIT) {
        if (alignment == PS5_KERNEL_DIRECT_ALIGNMENT &&
            (mode == R90_START || (mode != R90_RETRY && n >= 105)))
            return (int32_t)0x8002000c;
        /* 397 pages in 105 extents mimic the measured 6504448-byte
         * prefix. The remaining 628 slots require 16 KiB alignment. */
        largest = alignment == RADV_PS5_PAGE_BYTES ? RADV_PS5_PAGE_BYTES :
                  n == 0 ? 128 * RADV_PS5_PAGE_BYTES :
                  n <= 61 ? 3 * RADV_PS5_PAGE_BYTES : 2 * RADV_PS5_PAGE_BYTES;
    }
    unsigned offset = mode == R120_REORDER && n < 1024 ? (n ^ 15u) : n;
    *at = ((int64_t)offset << 23) + (alignment == RADV_PS5_PAGE_BYTES ? RADV_PS5_PAGE_BYTES : 0);
    if (mode == R120_STRICT && !n) *at = required_alignment;
    *bytes = largest;
    return 0;
}
static int sceKernelAllocateDirectMemory(int64_t lo, int64_t hi, size_t size, size_t alignment,
                                         int type, int64_t *phys)
{
    assert(!lo && hi == sceKernelGetDirectMemorySize() && type == 12);
    if (mode == ALLOC && n == 1) return -1;
    if (mode == R90_RETRY && n == 105 && alignment == PS5_KERNEL_DIRECT_ALIGNMENT) return (int32_t)0x80020023;
    if (mode == R90_SHORT && n == 600) return (int32_t)0x8002000c;
    assert(n < 2048 && !blocks[n].bytes && !blocks[n].va);
    if (mode == R120_STRICT && !n) assert(alignment == required_alignment);
    if (mode >= R120_SCALAR && alignment == RADV_PS5_PAGE_BYTES) assert(native_queries);
    if ((mode == R120_RACE && n == 157 && !races) ||
        (mode == R120_REPEAT && n == 157) ||
        (mode == R120_REPROBE_CAP && n == 157 + 19 * races)) {
        assert(races == refreshes && alignment == RADV_PS5_PAGE_BYTES && races < 5);
        ++races;
        return (int32_t)0x80020023;
    }
    if (mode >= R120_RACE) assert(races == refreshes);
    /* Make adjacent VA blocks physically non-monotonic. The mapping
     * backend also completes the entries in reverse order. */
    unsigned offset = mode == R120_REORDER && n < 1024 ? (n ^ 15u) : n;
    *phys = (int64_t)offset << 23;
    if (mode == R120_STRICT && !n) *phys = required_alignment;
    if (alignment == RADV_PS5_PAGE_BYTES) {
        *phys += RADV_PS5_PAGE_BYTES;
        ++native;
    }
    assert(!(*phys % alignment) && size <= largest && !(size % RADV_PS5_PAGE_BYTES));
    blocks[n].phys = *phys;
    blocks[n++].bytes = size;
    ++live;
    return 0;
}
static int sceKernelMapDirectMemory(void **at, size_t size, int prot, int flags,
                                   int64_t phys, size_t alignment)
{
    assert(reserves && (uintptr_t)*at == start + bound && bound + size <= span);
    assert(prot == 0x33 && flags == PS5_KERNEL_MAP_FIXED && alignment == RADV_PS5_PAGE_BYTES);
    assert(blocks[n-1].phys == phys && blocks[n-1].bytes == size);
    ++scalar;
    if (mode >= R120_SCALAR) {
        elapsed += mode == R120_LATE_GUARD ? UINT64_C(475000) : UINT64_C(300000);
        if (mode == R120_LATE_GUARD && n == 1025) elapsed = UINT64_C(500000001);
        if (mode == R120_CAP && n >= 512) elapsed = UINT64_C(500000001);
    }
    if (mode == MAP && n == 2) return -1;
    if (mode == R90_LATE_MAP && n == 550) return -1;
    if (mode == MOVED && n == 2) *at = blocks;
    else {
        /* Keep simulated VA in the exact shader window. Linux aliases
         * use an arbitrary owned host arena, outside ASan shadow memory. */
        assert(mmap(cpu + bound, size, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_SHARED, fd, phys) == cpu + bound);
        bound += size;
        if (bound == span) --reserves;
    }
    blocks[n-1].va = *at;
    ++mapped;
    return 0;
}
/* Use the production descriptor builder. Model completion in reverse
 * order, including a failure with only the last two pages mapped. The
 * containing reservation is never dropped or reacquired for a batch. */
int sceKernelBatchMap(void *raw, int count, int *processed)
{
    struct radv_ps5_map_item *items = raw;
    assert(reserves == 1 && count == RADV_PS5_GROUP);
    assert(!aborted_at && *processed == -1 && n >= (unsigned)count);
    assert(mode == R120_BATCH || mode == R120_PARTIAL || mode == R120_GUARD || mode == R120_STRICT ||
           mode == R120_CHANGED || mode == R120_REORDER);
    assert(bound + count * RADV_PS5_PAGE_BYTES <= span);
    unsigned first = n - (unsigned)count;
    assert(!(first & (RADV_PS5_GROUP - 1)));
    assert(first * RADV_PS5_PAGE_BYTES == bound);
    ++batch_calls;
    elapsed += UINT64_C(300000);
    *processed = 0;
    for (int j = count; j-- > 0;) {
        struct radv_ps5_map_item *e = &items[j];
        unsigned i = first + j;
        size_t offset = bound + j * RADV_PS5_PAGE_BYTES;
        assert(!blocks[i].va && e->physical == blocks[i].phys && blocks[i].bytes == e->length);
        assert(e->address == (void *)(uintptr_t)(start + offset) && e->length == RADV_PS5_PAGE_BYTES);
        assert(e->protection == RADV_PS5_PROTECTION && e->type == RADV_PS5_DIRECT_TYPE);
        assert(!e->operation && !e->reserved);
        assert(mmap(cpu + offset, e->length, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_SHARED,
                    fd, e->physical) == cpu + offset);
        blocks[i].va = e->address;
        ++mapped;
        ++*processed;
        if ((mode == R120_PARTIAL || mode == R120_CHANGED) && batch_calls == 3 && *processed == 2) {
            assert(count > 2);
            aborted_at = first;
            partial_live = n;
            if (mode == R120_CHANGED) {
                items[0].physical = blocks[0].phys;
                items[1].address = (void *)(uintptr_t)start;
            }
            return -1;
        }
    }
    batch_pages += count;
    bound += count * RADV_PS5_PAGE_BYTES;
    if (bound == span) --reserves;
    return 0;
}
static int sceKernelMunmap(void *at, size_t bytes)
{
    if (reserves && (uintptr_t)at == start + bound) {
        assert(bytes == span - bound && !suffixes);
        ++suffixes;
        if (aborted_at) {
            assert(bound == aborted_at * RADV_PS5_PAGE_BYTES && partial_live == n && live == n);
            assert(mapped == aborted_at + 2 && !blocks[aborted_at].va);
            for (unsigned i = aborted_at; i < n; ++i) {
                if (blocks[i].va) {
                    --mapped;
                    blocks[i].va = NULL;
                }
            }
            assert(mapped == aborted_at && !munmap(cpu + bound, bytes));
        }
        --reserves;
        return 0;
    }
    for (unsigned i = 0; i < n; ++i) {
        if (blocks[i].va != at) continue;
        assert(blocks[i].bytes == bytes);
        if (at != blocks)
            assert(!munmap(cpu + ((uintptr_t)at - start), bytes));
        blocks[i].va = NULL;
        --mapped;
        return 0;
    }
    abort();
}
static int sceKernelReleaseDirectMemory(int64_t phys, size_t bytes)
{
    unsigned i = (unsigned)(phys >> 23);
    if (mode == R120_REORDER && i < 1024) i ^= 15;
    assert(i < n && !blocks[i].va && blocks[i].bytes == bytes && blocks[i].phys == phys);
    if (aborted_at && i >= aborted_at) assert(suffixes == 1);
    blocks[i].bytes = 0;
    --live;
    return 0;
}
#define malloc(size) (mode == METADATA ? NULL : malloc(size))
#include "window.inc"
#undef malloc

static bool request(unsigned flags, unsigned priority, unsigned domain, uint64_t size, uint64_t alignment,
                    bool ordinary, bool lost, struct radv_ps5_memory *result)
{
    struct queue { bool lost; } queue = {lost};
    struct ws { struct queue *queue; } state = {&queue}, *ws = &state;
    struct wrapper { struct radv_ps5_memory memory; } object = {0}, *bo = &object;
    bool allocated = false;
#include "gate.inc"
    *result = bo->memory;
    return allocated;
}

static void check_request(enum mode m, unsigned flags, unsigned priority, unsigned domain,
                          size_t size, size_t alignment, bool success)
{
    mode = m;
    n = bound = queries = native = 0;
    batch_calls = batch_pages = scalar = suffixes = guard_checks = native_queries = 0;
    aborted_at = partial_live = elapsed = races = refreshes = 0;
    radv_ps5_batch_units = m == R120_BATCH || m == R120_PARTIAL || m == R120_GUARD || m == R120_STRICT ||
                           m == R120_CHANGED || m == R120_REORDER ? 1 : 0;
    span = align64(size, RADV_PS5_PAGE_BYTES);
    if (size == REQUEST) assert(span == BYTES);
    required_alignment = MAX2(alignment, span >= RADV_PS5_LARGE_BYTES ?
                                         RADV_PS5_LARGE_BYTES : PS5_KERNEL_DIRECT_ALIGNMENT);
    largest = m == TIMEOUT ? 65536 : size == REQUEST ? EXTENT :
              m == EXHAUSTED ? 2 * RADV_PS5_PAGE_BYTES : RADV_PS5_PAGE_BYTES;
    struct radv_ps5_memory mem;
    cpu = mmap(NULL, span, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(cpu != MAP_FAILED);
    assert(request(flags, priority, domain, size, alignment, true, false, &mem) == success);
    if (success) {
        assert((uintptr_t)mem.cpu >> 32 == 2 && bound == span && mem.bytes == span);
        assert(!((uintptr_t)mem.cpu % required_alignment));
        assert(mem.physical < 0 && mem.block_count == n && !mem.granules);
        if (mode >= R120_SCALAR) {
            assert(guard_checks == 1 && !suffixes && native_queries && native);
            if (mode == R120_LARGER) assert(n <= 260 && scalar == n && !batch_calls);
            else {
                assert(n == 1025 && native >= 992 && batch_pages + scalar == n);
                if (mode == R120_SCALAR || mode == R120_RACE) {
                    assert(!batch_calls && scalar == 1025 && elapsed == UINT64_C(307500000));
                } else if (mode == R120_STRICT) {
                    assert(mem.blocks[0].physical == (4u << 20) && native == 1024);
                    assert(batch_calls == 63 && batch_pages == 1008 && scalar == 17);
                } else {
                    assert(batch_calls == 64 && batch_pages == 1024 && elapsed == UINT64_C(19500000));
                }
            }
        } else if (mode == R90_START) assert(n == 1025 && native == n && queries < 40);
        else if (mode >= R90_SPLIT) assert(n == 733 && native == 628 && queries < 140);
        else if (size == REQUEST) assert(n == 4);
        else assert(n == span / RADV_PS5_PAGE_BYTES);
        for (size_t i = 0; i < size; ++i) cpu[i] = (uint8_t)(i ^ (i >> 8));
        for (size_t at = 0, i = 0; i < n; ++i) {
            assert(mem.blocks[i].physical == blocks[i].phys && mem.blocks[i].end == at + blocks[i].bytes);
            uint8_t *alias = mmap(NULL, blocks[i].bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, blocks[i].phys);
            assert(alias != MAP_FAILED);
            assert(alias[0] == cpu[at] && alias[31] == cpu[at + 31]);
            alias[9] = 0x42;
            assert(cpu[at + 9] == 0x42);
            assert(!munmap(alias, blocks[i].bytes));
            at += blocks[i].bytes;
        }
        radv_ps5_memory_free(&mem);
        assert(!mem.cpu && !mem.blocks && mem.physical == -1 && !mem.block_count);
        radv_ps5_memory_free(&mem); /* no second release */
    } else assert(!mem.cpu && !mem.blocks);
    if (m == R120_CHANGED) {
        /* Quarantine the 16 original owners, never the changed list.
         * Drop only this simulated quarantine after inspecting it. */
        assert(aborted_at == 32 && n == 48 && !mapped && live == RADV_PS5_GROUP && suffixes == 1);
        assert(!(radv_ps5_batch_units & 1) && batch_calls == 3);
        for (unsigned i = 0; i < n; ++i)
            assert(blocks[i].bytes == (i < aborted_at ? 0 : RADV_PS5_PAGE_BYTES));
        memset(blocks, 0, sizeof(blocks));
        live = 0;
    }
    assert(!reserves && !live && !mapped && !radv_ps5_flex_bytes);
    if (m == R120_LATE_GUARD)
        assert(n == 1025 && elapsed >= UINT64_C(500000000) && !guard_checks && !suffixes);
    if (m == R120_PARTIAL)
        assert(batch_calls == 3 && aborted_at == 32 && suffixes == 1 && !guard_checks && !(radv_ps5_batch_units & 1));
    if (m == R120_RACE) assert(races == 1 && refreshes == 1);
    if (m == R120_REPEAT) assert(races == 2 && refreshes == 1 && n == 157 && suffixes == 1);
    if (m == R120_REPROBE_CAP) assert(races == 5 && refreshes == 4 && n == 233 && suffixes == 1);
    if (m == R120_GUARD) assert(n == 1025 && batch_pages >= 960 && guard_checks == 1 && !suffixes);
    if (m == R120_CAP) assert(n == 512 && elapsed >= UINT64_C(500000000) && !guard_checks && suffixes == 1);
    if (m >= R120_SCALAR)
        printf("RADV window model case=%u blocks=%u native=%u scalar=%u batches=%u batch_pages=%u us=%" PRIu64
               " suffix=%u guards=%u\n", m, n, native, scalar, batch_calls, batch_pages, elapsed / 1000, suffixes, guard_checks);
    assert(!munmap(cpu, span));
}
static void check(enum mode m, unsigned flags, bool success)
{
    check_request(m, flags, 14, RADEON_DOMAIN_VRAM, REQUEST, 65536, success);
}
static void private_layouts(void)
{
    /* Upload and descriptor priorities coincide. Shader and scratch also
     * share a priority. The domain and exact flags must agree. */
    for (unsigned domain = 0; domain < 9; ++domain) {
        for (unsigned prio = 0; prio <= 32; ++prio) {
            for (unsigned flags = 0; flags < 0x800; ++flags) {
                unsigned f = flags & ~0x400u;
                bool ok = f == 0x342 ||
                          (prio == 30 && domain == 2 && f == 0x143) ||
                          (prio == 30 && domain == 4 && f == 0x1c0) ||
                          (prio == 31 && domain == 4 && (f == 0x140 || f == 0x1c0));
                assert(radv_ps5_window_private(flags, prio, domain) == ok);
                if (ok) {
                    for (unsigned bit = 0x800; bit; bit <<= 1)
                        assert(!radv_ps5_window_private(flags | bit, prio, domain));
                }
            }
        }
    }

    const struct { unsigned flags, priority, domain, size, alignment; } cases[] = {
        {0x143, 30, 2, 32768, 4096},
        {0x143, 30, 2, 2u << 20, 4096},
        {0x1c0, 30, 4, 16385, 32},
        {0x5c0, 30, 4, 14u << 20, 32},
        {0x140, 31, 4, 256u << 10, 256},
        {0x1c0, 31, 4, 8u << 20, 256},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const unsigned f = cases[i].flags, p = cases[i].priority, d = cases[i].domain;
        struct radv_ps5_memory mem;
        assert(!request(f, p, d, RADV_PS5_PAGE_BYTES, 4096, true, false, &mem));
        assert(!request(f, p, d, REQUEST, 4096, false, false, &mem));
        assert(!request(f, p, d, REQUEST, 4096, true, true, &mem));
        for (unsigned m = NORMAL; m <= MOVED; ++m) {
            if (m == EXHAUSTED && cases[i].size <= 2 * RADV_PS5_PAGE_BYTES) continue;
            check_request(m, f, p, d, cases[i].size, cases[i].alignment, m == NORMAL);
        }
    }
}
static void report_limits(void)
{
    for (unsigned i = 0; i < 20; ++i) {
        assert(radv_ps5_bo_failure("object", VK_ERROR_OUT_OF_HOST_MEMORY, 8, 4, 4, 0x1c0, 31, 0) ==
               VK_ERROR_OUT_OF_HOST_MEMORY);
        assert(radv_ps5_bo_failure("sparse_va", VK_ERROR_OUT_OF_DEVICE_MEMORY, 65536, 4096, 0, 8, 0, 2) ==
               VK_ERROR_OUT_OF_DEVICE_MEMORY);
        assert(radv_ps5_bo_failure("window", VK_ERROR_OUT_OF_DEVICE_MEMORY, 32768, 4096, 2, 0x143, 30, 2) ==
               VK_ERROR_OUT_OF_DEVICE_MEMORY);
        assert(radv_ps5_bo_failure("backing", VK_ERROR_OUT_OF_DEVICE_MEMORY, 16384, 4096, 4, 0x244, 10, 2) ==
               VK_ERROR_OUT_OF_DEVICE_MEMORY);
    }
    assert(extent_reads == 64);
}
int main(void)
{
    fd = memfd_create("window", 0);
    assert(fd >= 0 && !ftruncate(fd, (off_t)1026 << 23));
    for (unsigned i = 0; i <= TIMEOUT; ++i) check(i, 0x342, !i);
    for (unsigned i = R90_SPLIT; i <= R90_LATE_MAP; ++i) check(i, 0x342, i <= R90_RETRY);
    for (unsigned i = R120_SCALAR; i <= R120_LARGER; ++i)
        check(i, 0x342, i == R120_SCALAR || i == R120_BATCH || i == R120_LARGER);
    check_request(R120_STRICT, 0x342, 14, RADEON_DOMAIN_VRAM, REQUEST, 4u << 20, true);
    check(R120_RACE, 0x342, true);
    check(R120_REPEAT, 0x342, false);
    check(R120_REPROBE_CAP, 0x342, false);
    check(R120_CHANGED, 0x342, false);
    check(R120_REORDER, 0x342, true);
    check(R120_LATE_GUARD, 0x342, false);
    check(NORMAL, 0x742, true);
    check_request(NORMAL, 0x342, 31, RADEON_DOMAIN_VRAM, REQUEST, 65536, true);
    check_request(NORMAL, 0x742, UINT32_MAX, RADEON_DOMAIN_GTT, REQUEST, 65536, true);
    for (unsigned bit = 1; bit <= 0x20000; bit <<= 1)
        if (!(bit & 0x400)) check(NORMAL, 0x342 ^ bit, false);
    private_layouts();
    report_limits();
    assert(!close(fd));
    puts("RADV window: CPU, command, descriptor and shader layouts, aliases, release and BO failure limits passed");
}
