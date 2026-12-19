/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _DEFAULT_SOURCE
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "radv_ps5_platform.h"

#define PC5_TEST_PAGE_EXTENTS
#define PC5_TEST_ALLOC_CLOCK
#define MAX2(a,b) ((a) > (b) ? (a) : (b))
#define DIV_ROUND_UP(a,b) (((a) + (b) - 1) / (b))
#define MiB (UINT64_C(1) << 20)
#define PAGE RADV_PS5_PAGE_BYTES
#define PS5_KERNEL_DIRECT_ALIGNMENT UINT64_C(65536)
#define RADV_PS5_REGION_BASE UINT64_C(0x4000000000)
#define RADV_PS5_REGION_BYTES (UINT64_C(256) << 30)
#define RADV_PS5_DIRECT_TYPE 12
#define RADV_PS5_PROTECTION 0x33
#define NO_MEMORY ((int32_t)0x8002000c)
typedef int simple_mtx_t;
#define SIMPLE_MTX_INITIALIZER 0
static void simple_mtx_lock(int *m) { assert(!*m); *m = 1; }
static void simple_mtx_unlock(int *m) { assert(*m); *m = 0; }

static int radv_ps5_region, va_busy;
static unsigned radv_ps5_granules_take(int *r, unsigned n, unsigned a)
{
    assert(r == &radv_ps5_region && !va_busy && n == 16 && a == 1);
    va_busy = 1;
    return 0;
}
static void radv_ps5_granules_give(int *r, unsigned i, unsigned n)
{
    assert(r == &radv_ps5_region && va_busy && !i && n == 16);
    va_busy = 0;
}

static struct mapping { uintptr_t va; int64_t pa; size_t len; } pieces[2049];
static unsigned count, released, unmapped, queries, page_calls, timed, flex_calls;
static unsigned aligned, first_pages, extra_pages, gaps, deny_map, move_map, no_gpu, forced;
static size_t flex_free, mapped, flex_len;
static uintptr_t flex_va;
static int64_t sceKernelGetDirectMemorySize(void) { return 12288 * MiB; }
uint64_t radv_ps5_now_ns(void) { return timed && count >= timed ? 250000000 : 0; }

/* The first 1038 or 988 aligned fragments account for the exact totals
 * of the two R88 refusals. The rest can only start on a 16 KiB boundary. */
static int64_t physical(unsigned index)
{
    if (index == 0) return 2 * MiB;
    return 32 * MiB + index * 4 * PAGE + (index >= aligned ? PAGE : 0);
}
static size_t length(unsigned index) { return (index < first_pages - aligned ? 2 : 1) * PAGE; }
static int sceKernelAvailableDirectMemorySize(int64_t lo, int64_t hi, size_t alignment,
                                             int64_t *at, size_t *bytes)
{
    ++queries;
    assert(lo >= 0 && hi <= sceKernelGetDirectMemorySize() && hi > lo);
    if (alignment == 2 * MiB && (!count ? forced : 1)) return NO_MEMORY;
    if (count >= aligned && alignment > PAGE) return NO_MEMORY;
    for (unsigned i = count; i < aligned + extra_pages; ++i) {
        if (physical(i) >= lo && physical(i) + (int64_t)length(i) <= hi) {
            *at = physical(i);
            *bytes = length(i);
            assert(!(*at % alignment));
            return 0;
        }
        if (physical(i) >= hi) break;
    }
    ++gaps;
    return NO_MEMORY;
}
static int sceKernelAllocateDirectMemory(int64_t lo, int64_t hi, size_t bytes, size_t alignment,
                                         int type, int64_t *at)
{
    assert(!lo && hi == sceKernelGetDirectMemorySize() && type == RADV_PS5_DIRECT_TYPE);
    assert(count < 2049 && bytes && !(bytes % PAGE));
    if (!count) assert(alignment == 2 * MiB);
    if (forced) return NO_MEMORY;
    if (count >= aligned && alignment > PAGE) return NO_MEMORY;
    if (count == aligned + extra_pages) return NO_MEMORY;
    if (alignment == PAGE) ++page_calls;
    assert(bytes <= length(count) && !(physical(count) % alignment));
    *at = physical(count);
    pieces[count++] = (struct mapping){0, *at, bytes};
    return 0;
}
static int sceKernelMapDirectMemory(void **at, size_t bytes, int prot, int flags,
                                    int64_t pa, size_t alignment)
{
    assert(prot == 0x33 && !flags && !(pa % alignment) && !((uintptr_t)*at % alignment));
    assert((uintptr_t)*at == RADV_PS5_REGION_BASE + mapped && pieces[count-1].pa == pa);
    if (count == deny_map) return -1;
    if (count == move_map) *at = pieces;
    pieces[count-1].va = (uintptr_t)*at;
    mapped += bytes;
    return 0;
}
static int sceKernelReleaseDirectMemory(int64_t pa, size_t bytes)
{
    unsigned i = 0;
    while (i < count && pieces[i].pa != pa) ++i;
    assert(i < count && !pieces[i].va && pieces[i].len == bytes);
    pieces[i].len = 0;
    ++released;
    return 0;
}
static int sceKernelAvailableFlexibleMemorySize(size_t *avail) { *avail = flex_free; return 0; }
static void *mock_mmap(void *at, size_t bytes)
{
    assert(!flex_va && (uintptr_t)at == RADV_PS5_REGION_BASE + mapped);
    assert(flex_free >= 96 * MiB + bytes);
    ++flex_calls;
    flex_free -= bytes;
    flex_va = (uintptr_t)at;
    flex_len = bytes;
    return at;
}
bool radv_ps5_memory_grant_gpu(void *at, uint64_t bytes)
{
    assert((uintptr_t)at == flex_va && bytes == flex_len);
    return !no_gpu;
}
static int sceKernelMunmap(void *at, size_t bytes)
{
    if ((uintptr_t)at == flex_va) {
        assert(flex_va && bytes == flex_len);
        flex_free += bytes;
        flex_va = 0;
        return 0;
    }
    unsigned i = 0;
    while (i < count && pieces[i].va != (uintptr_t)at) ++i;
    assert(at && i < count && pieces[i].len == bytes);
    pieces[i].va = 0;
    ++unmapped;
    return 0;
}
#define mmap(at,bytes,...) mock_mmap(at,bytes)
#include "page_extents.inc"

static void run(unsigned pages, unsigned blocks, unsigned extra, unsigned flexible, bool success)
{
    aligned = blocks;
    first_pages = pages;
    extra_pages = extra;
    assert(pages >= blocks && pages <= 2 * blocks);
    count = released = unmapped = queries = page_calls = gaps = flex_calls = 0;
    mapped = 0;
    flex_free = flexible * MiB;
    struct radv_ps5_memory mem = {0};
    assert(radv_ps5_memory_alloc_blocks(32 * MiB, 2 * MiB, &mem) == success);
    if (success) {
        assert(mem.bytes == 32 * MiB && mem.blocks && mem.physical < 0);
        assert((uintptr_t)mem.cpu == RADV_PS5_REGION_BASE && mem.block_count == count + !!flex_va);
        assert(mem.bytes == mapped + radv_ps5_flex_bytes);
        assert(radv_ps5_blocks_give(mem.cpu, mem.blocks, mem.block_count));
        radv_ps5_granules_give(&radv_ps5_region, mem.granule, mem.granules);
        free(mem.blocks);
    } else assert(!mem.cpu && !mem.blocks);
    assert(!va_busy && !flex_va && !radv_ps5_flex_bytes && flex_free == flexible * MiB);
    assert(count == released && unmapped + (count == deny_map && count != 0) == count);
    deny_map = move_map = no_gpu = forced = timed = 0;
}

int main(void)
{
    run(1375, 1038, 673+32, 86, true);
    assert(page_calls == 673 && queries < 500);
    run(1260, 988, 788+32, 86, true);
    assert(page_calls == 788 && queries < 500);
    run(1375, 1038, 673+31, 86, false);
    assert(gaps && page_calls == 673);
    run(1375, 1038, 672, 86, false);
    run(1375, 1038, 0, 86, false);
    assert(count == 1038 && !page_calls);
    forced = 1;
    run(1375, 1038, 1000, 86, false);
    assert(!count && !page_calls);
    timed = 1088;
    run(1375, 1038, 1000, 86, false);
    assert(count == 1088);
    deny_map = 1040;
    run(1375, 1038, 1000, 86, false);
    move_map = 1040;
    run(1375, 1038, 1000, 86, false);
    run(1375, 1038, 1000, 127, true);
    assert(flex_calls == 1 && count == 32 && mapped == MiB);
    no_gpu = 1;
    run(1375, 1038, 1000, 127, true);
    assert(flex_calls && page_calls == 673);
    puts("RADV 32 MiB: 16 KiB emergency extents, hybrid tails, reserve, bounded probes and exact cleanup passed");
}
