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
#define TRY_AGAIN ((int32_t)0x80020023)
typedef int simple_mtx_t;
#define SIMPLE_MTX_INITIALIZER 0
static void simple_mtx_lock(int *m) { assert(!*m); *m = 1; }
static void simple_mtx_unlock(int *m) { assert(*m); *m = 0; }

static int radv_ps5_region, va_busy;
static unsigned requested_mib = 32;
static unsigned radv_ps5_granules_take(int *r, unsigned n, unsigned a)
{
    assert(r == &radv_ps5_region && !va_busy && n == (requested_mib + 1) / 2 && a == 1);
    va_busy = 1;
    return 0;
}
static void radv_ps5_granules_give(int *r, unsigned i, unsigned n)
{
    assert(r == &radv_ps5_region && va_busy && !i && n == (requested_mib + 1) / 2);
    va_busy = 0;
}

static struct mapping { uintptr_t va; int64_t pa; size_t len; } pieces[2049];
static unsigned count, released, unmapped, queries, page_calls, timed, flex_calls;
static unsigned aligned, first_pages, extra_pages, gaps, deny_map, move_map, no_gpu, forced;
static unsigned first_alignment, short_attempts, first_pages_r89, reject_after;
static unsigned flex_queries, split_r93, flex_pressure;
static unsigned fail_probe, replay_r101, large_prefix;
static size_t consume_after_probe;
static int32_t reject_status;
static size_t flex_free, mapped, flex_len;
static uintptr_t flex_va;
enum collision { OFF, ONCE, REDUCE, STUCK, QUERY, QUERY_STUCK, HARD, EXPIRED, STORM, BAD_REPLY, SHORTER };
static struct {
    enum collision mode;
    unsigned boundary, stock, rejected, probed, refresh, query_failures, skipped, last_count;
    size_t attempts[40];
} race;
static int64_t sceKernelGetDirectMemorySize(void) { return 12288 * MiB; }
uint64_t radv_ps5_now_ns(void)
{
    return ((timed && count >= timed) || (race.mode == EXPIRED && race.rejected)) ? 250000000 : 0;
}

/* Both control points are exact R102 byte and block counts. The
 * physical geometry between them is synthetic. The second sequence
 * reaches the race after a one-page query armed a 31-page skip. */
static unsigned race_extent(void)
{
    if (!count) return 12;
    if (count < race.boundary) {
        if (race.boundary == 212) return count <= 104 ? 4 : 3;
        return count <= 317 ? 2 : 1;
    }
    if (race.mode == SHORTER && race.rejected && count == race.boundary) return 2;
    if (race.boundary == 325 || race.mode == STORM) return 1;
    return 12;
}
static int64_t race_physical(void)
{
    return 2 * MiB + count * MiB + (count ? PAGE : 0);
}
static int race_query(int64_t lo, int64_t hi, size_t align, int64_t *at, size_t *bytes)
{
    if (align == 2 * MiB) {
        assert(!count);
        *at = race_physical();
        *bytes = 196608;
        return 0;
    }
    if (align > PAGE) return NO_MEMORY;
    if (mapped == 16 * MiB) {
        if (lo || hi != sceKernelGetDirectMemorySize()) return NO_MEMORY;
        *at = race_physical();
        *bytes = race.stock * PAGE;
        return 0;
    }
    assert(!lo && hi == sceKernelGetDirectMemorySize());
    if (count == race.boundary &&
        (race.mode == QUERY_STUCK || (race.mode == QUERY && !race.query_failures))) {
        ++race.query_failures;
        return TRY_AGAIN;
    }
    if (race.refresh) {
        ++race.probed;
        race.refresh = 0;
    }
    race.last_count = count;
    *at = race_physical();
    *bytes = race_extent() * PAGE;
    if (race.mode == BAD_REPLY && race.rejected) ++*at;
    return 0;
}

static int race_allocate(size_t bytes, size_t alignment, int64_t *at)
{
    assert(alignment == PAGE && !race.refresh);
    assert(bytes <= race_extent() * PAGE && bytes <= race.stock * PAGE);
    if (count == race.boundary)
        assert(mapped == (race.boundary == 212 ? 12271616 : 10698752));
    if ((count == race.boundary && race.mode != QUERY &&
         (!race.rejected || race.mode == STUCK || (race.mode == REDUCE && bytes > PAGE))) ||
        (race.mode == STORM && count == race.boundary + race.rejected)) {
        assert(race.rejected < 40);
        race.attempts[race.rejected++] = bytes;
        if (race.last_count != count) ++race.skipped;
        race.refresh = 1;
        return race.mode == HARD ? (int32_t)0x80020016u : TRY_AGAIN;
    }
    if (count == race.boundary && race.mode == ONCE)
        assert(bytes == (race.boundary == 212 ? 6 : 1) * PAGE);
    if (count == race.boundary && race.mode == REDUCE) assert(bytes == PAGE);
    if (count == race.boundary && race.mode == SHORTER) assert(bytes == 2 * PAGE);
    if (count == race.boundary + 1 && race.mode == REDUCE) assert(bytes == 12 * PAGE);
    *at = race_physical();
    race.stock -= bytes / PAGE;
    pieces[count++] = (struct mapping){0, *at, bytes};
    return 0;
}

/* The first 1038 or 988 aligned fragments account for the exact totals
 * of the two R88 refusals. The rest can only start on a 16 KiB boundary. */
static int64_t physical(unsigned index)
{
    /* Every extent starts between 2 MiB boundaries. The end cannot
     * extend to the next boundary except for the single-span case. */
    if (large_prefix && !index) return 2 * MiB;
    if (requested_mib == 1 || requested_mib == 2 || requested_mib == 8 || requested_mib == 16)
        return 2 * MiB + PS5_KERNEL_DIRECT_ALIGNMENT + 16 * MiB * index + (index >= aligned ? PAGE : 0);
    if (index == 0) return 2 * MiB;
    return 32 * MiB + index * 4 * PAGE + (index >= aligned ? PAGE : 0);
}
static size_t length(unsigned index)
{
    if (large_prefix) return (index ? first_pages_r89 - 128 : 128) * PAGE;
    if (requested_mib == 2) return index < 2 ? MiB : PAGE;
    if (requested_mib == 1 || requested_mib == 8) return (index ? 1 : first_pages_r89) * PAGE;
    if (requested_mib == 16) return (index < 23 ? 26 : index < 32 ? 25 : 1) * PAGE;
    return (index < first_pages - aligned ? 2 : 1) * PAGE;
}
static int sceKernelAvailableDirectMemorySize(int64_t lo, int64_t hi, size_t alignment,
                                             int64_t *at, size_t *bytes)
{
    ++queries;
    assert(lo >= 0 && hi <= sceKernelGetDirectMemorySize() && hi > lo);
    if (race.mode) return race_query(lo, hi, alignment, at, bytes);
    if (large_prefix && !count && alignment == 2 * MiB) {
        *at = physical(0);
        *bytes = length(0);
        return 0;
    }
    /* No manufactured reserve. The unused suffix of the first extent
     * remains available to a 16 KiB headroom probe. */
    if (replay_r101 && count && alignment == PAGE && pieces[count-1].len < length(count-1)) {
        const int64_t start = physical(count-1) + (int64_t)pieces[count-1].len;
        if (start >= lo && physical(count-1) + (int64_t)length(count-1) <= hi) {
            *at = start;
            *bytes = length(count-1) - pieces[count-1].len;
            return 0;
        }
    }
    if ((requested_mib == 2 || requested_mib == 8 || requested_mib == 16) && alignment == 2 * MiB)
        return NO_MEMORY;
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
    if (race.mode) return race_allocate(bytes, alignment, at);
    if (split_r93) {
        assert(alignment != 2 * MiB);
        if (alignment == PS5_KERNEL_DIRECT_ALIGNMENT && count == reject_after) {
            ++short_attempts;
            return TRY_AGAIN;
        }
        if (!count) first_alignment = alignment;
    } else if (requested_mib == 1 || requested_mib == 2 || requested_mib == 8 || requested_mib == 16) {
        if (alignment == 2 * MiB && (!large_prefix || count)) return NO_MEMORY;
        if (alignment == PS5_KERNEL_DIRECT_ALIGNMENT && count == reject_after && reject_status) {
            ++short_attempts;
            return reject_status;
        }
        if (!count) first_alignment = alignment;
    } else if (!count) assert(alignment == 2 * MiB);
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
static int sceKernelAvailableFlexibleMemorySize(size_t *avail)
{
    ++flex_queries;
    if (fail_probe && flex_queries == 1) return -1;
    if (consume_after_probe && flex_queries == 2) flex_free -= consume_after_probe;
    *avail = flex_pressure && flex_va ? 96 * MiB - PAGE : flex_free;
    return 0;
}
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

/* R89 refused an 8 MiB block with a 10 MiB lower bound on total free
 * space, an extent of at most 192 KiB and no eligible 2 MiB start.
 * Replay these bounds with both 64 KiB and 16 KiB physical layouts. */
static void fragmented_start(unsigned flags, unsigned first, unsigned available, unsigned aligned_blocks,
                             unsigned fail_after, int32_t failure, bool success)
{
    requested_mib = 8;
    assert(available >= first && first && aligned_blocks <= available - first + 1);
    aligned = aligned_blocks;
    first_pages_r89 = first;
    extra_pages = available - first + 1 - aligned;
    count = released = unmapped = queries = page_calls = gaps = flex_calls = 0;
    short_attempts = first_alignment = 0;
    reject_after = fail_after;
    reject_status = failure;
    flex_free = 96 * MiB;
    mapped = 0;
    struct radv_ps5_memory mem = {0};
    const bool allow = radv_ps5_private_page_layout(flags);
    assert(radv_ps5_memory_alloc_split(8 * MiB, 2 * MiB, allow, false, &mem) == success);
    if (success) {
        assert(allow && count && !flex_calls && mem.bytes == 8 * MiB && mapped == mem.bytes);
        assert(mem.physical < 0 && mem.blocks && mem.block_count == count && mem.granules == 4);
        assert((uintptr_t)mem.cpu == RADV_PS5_REGION_BASE && !((uintptr_t)mem.cpu % (2 * MiB)));
        assert(first_alignment == ((!aligned || (!fail_after && failure)) ? PAGE : PS5_KERNEL_DIRECT_ALIGNMENT));
        assert(radv_ps5_blocks_give(mem.cpu, mem.blocks, mem.block_count));
        radv_ps5_granules_give(&radv_ps5_region, mem.granule, mem.granules);
        free(mem.blocks);
    } else assert(!mem.cpu && !mem.blocks);
    assert(!va_busy && !flex_va && !radv_ps5_flex_bytes && count == released);
    assert(unmapped + (count == deny_map && count != 0) == count);
    assert(short_attempts == !!failure);
    deny_map = move_map = timed = 0;
}

static void test_first_page(void)
{
    const unsigned flags = 0x643;
    assert(radv_ps5_private_page_layout(flags) && radv_ps5_private_page_layout(0x644));
    assert(radv_ps5_private_page_layout(0x644 | RADEON_FLAG_PS5_REQUIRE_DIRECT));
    assert(radv_ps5_private_page_layout(0x242) && radv_ps5_private_page_layout(0x243));
    const unsigned special[] = {
        flags & ~RADEON_FLAG_NO_INTERPROCESS_SHARING, flags | RADEON_FLAG_VIRTUAL,
        flags | RADEON_FLAG_32BIT, flags | RADEON_FLAG_GL2_BYPASS, flags | RADEON_FLAG_REPLAYABLE,
        flags | RADEON_FLAG_IMPLICIT_SYNC, flags | RADEON_FLAG_ENCRYPTED,
        flags | RADEON_FLAG_EMULATE_SPARSE_RESIDENCY, flags | RADEON_FLAG_VM_PAD_1PAGE,
        flags | RADEON_FLAG_NO_CPU_ACCESS, flags | (1u << 30),
    };
    for (unsigned i = 0; i < sizeof(special)/sizeof(*special); ++i) {
        assert(!radv_ps5_private_page_layout(special[i]));
        assert(!radv_ps5_private_page_layout(special[i] | RADEON_FLAG_PS5_REQUIRE_DIRECT));
        fragmented_start(special[i], 12, 640, 629, 0, 0, false);
        assert(!count && !first_alignment);
    }
    fragmented_start(flags, 12, 640, 629, 0, 0, true);
    assert(count == 501 && !page_calls && queries < 100);
    fragmented_start(flags, 12, 640, 0, 0, 0, true);
    assert(page_calls == 501 && queries < 100);
    fragmented_start(flags, 12, 640, 200, 0, 0, true);
    assert(page_calls == 301);
    fragmented_start(flags, 12, 640, 629, 0, TRY_AGAIN, true);
    fragmented_start(flags, 12, 640, 629, 0, NO_MEMORY, true);
    fragmented_start(flags, 12, 640, 629, 37, TRY_AGAIN, true);
    assert(page_calls == 464);
    fragmented_start(flags, 12, 640, 629, 0, -1, false);
    fragmented_start(flags, 512, 640, 129, 0, 0, true);
    assert(count == 1);
    fragmented_start(flags, 12, 544, 533, 0, 0, true);
    fragmented_start(flags, 12, 543, 532, 0, 0, false);
    fragmented_start(flags, 12, 543, 0, 0, 0, false);
    fragmented_start(flags, 12, 511, 0, 0, 0, false);
    deny_map = 1;
    fragmented_start(flags, 12, 640, 629, 0, 0, false);
    move_map = 1;
    fragmented_start(flags, 12, 640, 0, 0, 0, false);
    timed = 192;
    fragmented_start(flags, 12, 640, 0, 0, 0, false);
    assert(count == 192);
    puts("RADV private VA: R89 8 MiB request, 192 KiB holes, relaxed physical starts and CPU reserve passed");
}

/* Reproduce the direct prefix reported on R93. Of 662 descriptors,
 * one held the flexible suffix. The first successful 64 KiB query
 * races with the allocation and the allocator must change alignment.
 * A 32 MiB allocation using all 830 pages leaves no 32-page reserve. */
static void r93(unsigned available_pages, unsigned runs, unsigned before_failure,
                size_t free_flex, size_t prior_flex, size_t suffix, bool success)
{
    assert(available_pages >= runs && available_pages <= 2 * runs && runs <= 2048);
    requested_mib = 32;
    aligned = runs;
    first_pages = available_pages;
    extra_pages = 0;
    split_r93 = 1;
    /* A failed advisory probe cannot disable the original direct-first
     * search. Repeat all R93 fallback scenarios with that failure. */
    fail_probe = 1;
    reject_after = before_failure;
    count = released = unmapped = queries = page_calls = gaps = flex_calls = 0;
    short_attempts = first_alignment = flex_queries = 0;
    flex_free = free_flex;
    radv_ps5_flex_bytes = prior_flex;
    mapped = 0;
    struct radv_ps5_memory mem = {0};
    assert(radv_ps5_memory_alloc_split(32 * MiB, 2 * MiB, radv_ps5_private_page_layout(0x644), false, &mem)
           == success);
    assert(short_attempts == (before_failure < runs && before_failure < 32));
    if (success) {
        assert(mem.bytes == 32 * MiB && mem.granules == 16 && mem.blocks);
        assert((uintptr_t)mem.cpu == RADV_PS5_REGION_BASE && mem.block_count == count + 1);
        assert(mem.blocks[count].physical == -1 && mem.blocks[count].end == mem.bytes);
        assert(mem.blocks[count].end - (count ? mem.blocks[count - 1].end : 0) == suffix);
        assert(mapped + suffix == mem.bytes && flex_free == free_flex - suffix);
        assert(flex_free >= 96 * MiB && radv_ps5_flex_bytes == prior_flex + suffix);
        assert(radv_ps5_flex_bytes <= 128 * MiB && flex_calls == 1);
        assert(radv_ps5_blocks_give(mem.cpu, mem.blocks, mem.block_count));
        radv_ps5_granules_give(&radv_ps5_region, mem.granule, mem.granules);
        free(mem.blocks);
    } else assert(!mem.cpu && !mem.blocks);
    assert(!va_busy && !flex_va && radv_ps5_flex_bytes == prior_flex && flex_free == free_flex);
    assert(count == released && unmapped == count);
    radv_ps5_flex_bytes = 0;
    split_r93 = no_gpu = flex_pressure = timed = fail_probe = 0;
}

static void test_r93_flex(void)
{
    const size_t observed = 23855104;
    /* A transition before any data was mapped can use flexible memory
     * directly. This leaves all 830 direct pages available for the CPU. */
    r93(830, 661, 0, 192 * MiB, 0, 32 * MiB, true);
    assert(!count && !mapped && !page_calls && flex_queries == 3);
    r93(830, 661, 7, 192 * MiB, 0, 32 * MiB - 14 * PAGE, true);
    assert(count == 7 && !page_calls && flex_queries == 3);
    r93(830, 661, 661, 192 * MiB, 0, 31 * MiB, true);
    assert(count == 32 && !page_calls && flex_queries == 3);

    /* Only recheck a rejected size once enough direct backing exists.
     * Exercise the kernel reserve and the independent per-driver cap. */
    r93(830, 661, 0, 96 * MiB + observed, 0, observed, true);
    assert(count == 423 && page_calls == count && flex_queries == 4);
    r93(830, 661, 0, 192 * MiB, 128 * MiB - observed, observed, true);
    assert(count == 423 && page_calls == count && flex_queries == 3);
    r93(830, 661, 0, 96 * MiB, 0, 0, false);
    assert(mapped == 13598720 && count == 661 && !flex_calls && flex_queries == 2);
    r93(830, 661, 0, 192 * MiB, 128 * MiB, 0, false);
    assert(count == 661 && !flex_calls && !flex_queries);
    r93(32, 32, 0, 128 * MiB, 0, 32 * MiB, true);
    r93(31, 31, 0, 128 * MiB, 0, 0, false);
    assert(!count && flex_calls == 1);
    no_gpu = 1;
    r93(830, 661, 0, 192 * MiB, 0, 0, false);
    assert(count == 661 && flex_calls == 2);
    flex_pressure = 1;
    r93(830, 661, 0, 192 * MiB, 0, 0, false);
    assert(count == 661 && flex_calls == 2 && flex_queries == 5);
    timed = 192;
    r93(830, 661, 0, 96 * MiB + observed, 0, 0, false);
    assert(count == 192 && !flex_calls && flex_queries == 2);
    puts("RADV R93: native allocation refusal, adaptive flexible suffix, quota, pressure and rollback passed");
}

/* R95's 16 MiB BO ended with 3,293,184 flexible bytes after 32 direct
 * allocations. Model their observed total with 23 runs of 26 pages and
 * nine of 25, then offer one-page extents and ample flexible memory. */
static void r95(bool require_direct, unsigned tail_pages, bool success)
{
    const size_t prefix = 13484032, suffix = 3293184;
    struct radv_ps5_memory mem = {0};
    requested_mib = 16;
    aligned = 32;
    extra_pages = tail_pages;
    count = released = unmapped = queries = page_calls = gaps = flex_calls = flex_queries = 0;
    mapped = 0;
    const size_t initial = require_direct ? 192 * MiB : 96 * MiB + suffix;
    flex_free = initial;
    reject_status = 0;
    const unsigned flags = 0x644 | (require_direct ? RADEON_FLAG_PS5_REQUIRE_DIRECT : 0);
    assert(radv_ps5_memory_alloc_split(16 * MiB, 2 * MiB, radv_ps5_private_page_layout(flags),
                                      require_direct, &mem) == success);
    assert(count == 32 + page_calls);
    assert(mapped == prefix + page_calls * PAGE);
    if (require_direct) {
        assert(!flex_calls && !flex_queries && !flex_va && !radv_ps5_flex_bytes);
        assert(page_calls == (tail_pages < 201 ? tail_pages : 201));
    } else {
        assert(!page_calls && flex_calls == 1 && flex_len == suffix);
        assert(flex_va == RADV_PS5_REGION_BASE + prefix && radv_ps5_flex_bytes == suffix);
    }
    if (success) {
        assert(mem.bytes == 16 * MiB && mem.granules == 8 && mem.physical < 0 && mem.blocks);
        assert((uintptr_t)mem.cpu == RADV_PS5_REGION_BASE && mem.block_count == count + !require_direct);
        assert(mem.blocks[31].end == prefix && mem.blocks[mem.block_count - 1].end == mem.bytes);
        if (!require_direct) assert(mem.blocks[32].physical == -1);
        for (unsigned i = 0; i < count; ++i) {
            assert(mem.blocks[i].physical == physical(i));
            assert(mem.blocks[i].end == (i ? mem.blocks[i - 1].end : 0) + length(i));
        }
        assert(radv_ps5_blocks_give(mem.cpu, mem.blocks, mem.block_count));
        radv_ps5_granules_give(&radv_ps5_region, mem.granule, mem.granules);
        free(mem.blocks);
    } else assert(!mem.cpu && !mem.blocks && !mem.block_count);
    assert(count == released && count == unmapped && !va_busy);
    assert(!flex_va && !radv_ps5_flex_bytes && flex_free == initial);
}

/* R101 assembled 1,015,808 direct bytes plus a 7,372,800-byte suffix,
 * then lost the 32-page headroom test. Reproduce that failed transaction
 * and the full and mixed plans on the same physical interval layout. */
static void r101(unsigned first, unsigned extra, size_t slack, size_t prior,
                 unsigned direct, bool require_direct, bool success)
{
    struct radv_ps5_memory mem = {0};
    replay_r101 = 1;
    requested_mib = 8;
    first_pages_r89 = first;
    aligned = large_prefix ? 2 : 1;
    extra_pages = extra;
    count = released = unmapped = queries = page_calls = gaps = flex_calls = flex_queries = 0;
    reject_status = 0;
    mapped = 0;
    flex_free = 96 * MiB + slack;
    radv_ps5_flex_bytes = prior;
    const unsigned flags = 0x643 | (require_direct ? RADEON_FLAG_PS5_REQUIRE_DIRECT : 0);
    assert(radv_ps5_memory_alloc_split(8 * MiB, 2 * MiB, radv_ps5_private_page_layout(flags),
                                      require_direct, &mem) == success);
    assert(mapped == direct * PAGE);
    if (require_direct) assert(!flex_queries && !flex_calls && !flex_va);
    if (success) {
        assert(mem.bytes == 8 * MiB && mem.physical < 0 && mem.blocks && mem.granules == 4);
        assert(mem.block_count == count + !!flex_va && mem.blocks[mem.block_count-1].end == mem.bytes);
        assert(mem.bytes == mapped + radv_ps5_flex_bytes - prior);
        assert((first + extra) * PAGE - mapped >= 32 * PAGE);
        assert(flex_free >= 96 * MiB && radv_ps5_flex_bytes <= 128 * MiB);
        if (flex_va) {
            assert(flex_calls == 1 && flex_va == RADV_PS5_REGION_BASE + mapped);
            assert(mem.blocks[count].physical == -1 && flex_len == mem.bytes - mapped);
        }
        if (count) assert(mem.blocks[count-1].end == mapped);
        assert(radv_ps5_blocks_give(mem.cpu, mem.blocks, mem.block_count));
        radv_ps5_granules_give(&radv_ps5_region, mem.granule, mem.granules);
        free(mem.blocks);
    } else assert(!mem.cpu && !mem.blocks && !mem.block_count);
    assert(!va_busy && !flex_va && radv_ps5_flex_bytes == prior);
    assert(flex_free + consume_after_probe == 96 * MiB + slack && count == released && count == unmapped);
    assert(flex_queries <= 5 && queries < 110);
    replay_r101 = fail_probe = consume_after_probe = large_prefix = no_gpu = flex_pressure = 0;
    radv_ps5_flex_bytes = 0;
}

static void test_flex_plan(void)
{
    fail_probe = 1;
    r101(62, 24, 8 * MiB, 0, 62, false, false);
    assert(count == 1 && mapped == 1015808 && flex_calls == 1 && flex_len == 7372800);
    /* If only the exact original suffix fits, a plan cannot manufacture
     * extra bytes. A retry needs eight more direct pages or flexible space. */
    r101(62, 24, 450 * PAGE, 0, 62, false, false);
    r101(62, 32, 450 * PAGE, 0, 62, false, true);
    r101(62, 24, 8 * MiB, 0, 0, false, true);
    assert(!count && flex_len == 8 * MiB && flex_queries == 3);
    r101(62, 24, 458 * PAGE + PAGE - 1, 0, 54, false, true);
    assert(count == 1 && flex_len == 458 * PAGE);
    r101(62, 24, 200 * MiB, 128 * MiB - 458 * PAGE, 54, false, true);
    r101(62, 23, 458 * PAGE, 0, 54, false, false);
    assert(count == 1 && flex_calls == 1);
    consume_after_probe = 54 * PAGE;
    r101(62, 24, 8 * MiB, 0, 54, false, true);
    no_gpu = 1;
    r101(62, 24, 8 * MiB, 0, 86, false, false);
    flex_pressure = 1;
    r101(62, 24, 8 * MiB, 0, 86, false, false);
    r101(62, 24, 8 * MiB, 0, 86, true, false);
    r101(544, 0, 8 * MiB, 0, 512, false, true);
    assert(!flex_calls && count == 1);
    large_prefix = 1;
    r101(223, 0, 5 * MiB + PAGE, 0, 191, false, true);
    assert(flex_len == 5 * MiB + PAGE);
    flex_free = SIZE_MAX;
    assert(!radv_ps5_flex_capacity());
    flex_free = 96 * MiB + PAGE - 1;
    assert(!radv_ps5_flex_capacity());
    flex_free = 96 * MiB + 2 * PAGE - 1;
    assert(radv_ps5_flex_capacity() == PAGE);
    puts("RADV R101 reserve rejection, exact mixed prefix, full flex, direct-only, quotas and rollback passed");
}

static void collision_test(unsigned boundary, enum collision mode, bool direct_only, unsigned spare, bool success)
{
    requested_mib = 16;
    struct radv_ps5_memory mem = {0};
    const unsigned flags = 0x643 | (direct_only ? RADEON_FLAG_PS5_REQUIRE_DIRECT : 0);
    memset(&race, 0, sizeof(race));
    race.mode = mode;
    race.boundary = boundary;
    race.stock = 1024 + spare;
    count = released = unmapped = queries = flex_queries = flex_calls = 0;
    mapped = 0;
    flex_free = (direct_only ? 192 : 96) * MiB;
    assert(radv_ps5_memory_alloc_split(16 * MiB, 2 * MiB, radv_ps5_private_page_layout(flags),
                                      direct_only, &mem) == success);
    assert(!flex_calls && !radv_ps5_flex_bytes && !flex_va && (!direct_only || !flex_queries));
    if (success) {
        assert(mem.block_count == count && mem.bytes == 16 * MiB && mapped == mem.bytes);
        assert(mem.blocks && mem.physical == -1 && race.stock == spare);
        for (unsigned i = 0; i < count; ++i) {
            assert(mem.blocks[i].physical == pieces[i].pa && pieces[i].pa >= 0);
            assert(mem.blocks[i].end == (i ? mem.blocks[i-1].end : 0) + pieces[i].len);
        }
        assert(radv_ps5_blocks_give(mem.cpu, mem.blocks, mem.block_count));
        radv_ps5_granules_give(&radv_ps5_region, mem.granule, mem.granules);
        free(mem.blocks);
    } else assert(!mem.cpu && !mem.blocks);
    assert(!va_busy && count == released && unmapped == count);
    assert(queries <= count + 40 && race.probed <= 32);
    race.mode = OFF;
}

static void test_r102(void)
{
    collision_test(212, ONCE, false, 128, true);
    assert(race.rejected == 1 && race.probed == 1 && !race.skipped);
    collision_test(325, ONCE, false, 128, true);
    assert(race.rejected == 1 && race.probed == 1 && race.skipped == 1);
    collision_test(212, SHORTER, false, 128, true);
    assert(race.rejected == 1 && race.probed == 1);
    collision_test(212, REDUCE, true, 32, true);
    assert(race.rejected == 3 && race.probed == 3);
    assert(race.attempts[0] == 12 * PAGE && race.attempts[1] == 6 * PAGE && race.attempts[2] == 3 * PAGE);
    collision_test(212, REDUCE, true, 31, false);
    assert(mapped == 16 * MiB && race.stock == 31);
    collision_test(212, STUCK, false, 128, false);
    assert(count == 212 && race.rejected == 5 && race.probed == 4);
    collision_test(325, STUCK, false, 128, false);
    assert(count == 325 && race.rejected == 2 && race.probed == 1 && race.skipped == 1);
    collision_test(212, QUERY, false, 128, true);
    assert(race.query_failures == 1 && !race.rejected);
    collision_test(212, QUERY_STUCK, false, 128, false);
    assert(count == 212 && race.query_failures == 2 && !race.rejected);
    collision_test(212, HARD, false, 128, false);
    assert(count == 212 && race.rejected == 1 && !race.probed);
    collision_test(212, BAD_REPLY, false, 128, false);
    assert(count == 212 && race.rejected == 1 && race.probed == 1);
    collision_test(212, EXPIRED, false, 128, false);
    assert(count == 212 && race.rejected == 1 && !race.probed);
    collision_test(212, STORM, false, 128, false);
    assert(count == 244 && race.rejected == 33 && race.probed == 32);
    puts("RADV R102 native allocation race, skipped hint, probe contention, deadline and 32-reprobe ceiling passed");
}

/* R103 reported a 999424-byte first run and 3227648 free bytes when
 * two 1 MiB private allocations failed. Model the unseen remainder as
 * disjoint hardware pages and cover both observed domain flag sets. */
static void subgranule(unsigned flags, unsigned pages, unsigned first, unsigned aligned_blocks,
                      unsigned spare, size_t flex_slack, bool success)
{
    struct radv_ps5_memory mem = {0};
    const bool direct = !!(flags & RADEON_FLAG_PS5_REQUIRE_DIRECT);
    const bool allow = radv_ps5_private_page_layout(flags);
    assert(first && first <= pages && aligned_blocks <= pages + spare - first + 1);
    requested_mib = 1;
    aligned = aligned_blocks;
    first_pages_r89 = first;
    extra_pages = pages + spare - first + 1 - aligned;
    count = released = unmapped = queries = page_calls = gaps = flex_calls = flex_queries = 0;
    short_attempts = first_alignment = reject_status = 0;
    mapped = 0;
    flex_free = 96 * MiB + flex_slack;
    assert(radv_ps5_memory_alloc_split(pages * PAGE, PS5_KERNEL_DIRECT_ALIGNMENT, allow, direct, &mem)
           == success);
    if (direct) assert(!flex_queries && !flex_va && !flex_calls);
    if (success) {
        assert(allow && mem.granules == 1 && mem.physical == -1 && mem.blocks);
        assert((uintptr_t)mem.cpu == RADV_PS5_REGION_BASE && mem.bytes == pages * PAGE);
        assert(mem.block_count == count + !!flex_va && mem.blocks[mem.block_count-1].end == mem.bytes);
        assert(mapped + radv_ps5_flex_bytes == mem.bytes && (pages + spare) * PAGE >= mapped + 32 * PAGE);
        for (unsigned i = 0; i < count; ++i) {
            assert(mem.blocks[i].physical == physical(i));
            assert(mem.blocks[i].end == (i ? mem.blocks[i-1].end : 0) + pieces[i].len);
        }
        if (flex_va) assert(mem.blocks[count].physical == -1 && flex_va == RADV_PS5_REGION_BASE + mapped);
        assert(radv_ps5_blocks_give(mem.cpu, mem.blocks, mem.block_count));
        radv_ps5_granules_give(&radv_ps5_region, mem.granule, mem.granules);
        free(mem.blocks);
    } else assert(!mem.cpu && !mem.blocks && !mem.block_count);
    assert(!va_busy && !flex_va && !radv_ps5_flex_bytes && flex_free == 96 * MiB + flex_slack);
    assert(count == released && unmapped + (count == deny_map && count != 0) == count);
    deny_map = move_map = 0;
}

static void test_r103(void)
{
    subgranule(0x244, 64, 61, 1, 133, 0, true);
    assert(count == 4 && page_calls == 3 && first_alignment == 65536);
    subgranule(0x243, 64, 61, 1, 133, 0, true);
    assert(count == 4 && page_calls == 3 && first_alignment == 65536);
    subgranule(0x244, 64, 61, 4, 32, 0, true);
    assert(count == 4 && !page_calls);
    subgranule(0x244, 64, 61, 0, 32, 0, true);
    assert(count == 4 && page_calls == 4 && first_alignment == PAGE);
    subgranule(0x244, 64, 64, 1, 32, 0, true);
    assert(count == 1 && !page_calls);
    subgranule(0x243, 64, 61, 1, 31, 0, false);
    assert(mapped == MiB && count == 4);
    subgranule(0x243, 64, 61, 1, 32, 3 * PAGE, true);
    assert(count == 1 && mapped == 999424 && flex_len == 3 * PAGE);
    subgranule(0x243, 64, 61, 1, 32, MiB, true);
    assert(!count && !queries && flex_len == MiB);
    subgranule(0x243 | RADEON_FLAG_PS5_REQUIRE_DIRECT, 64, 61, 1, 32, MiB, true);
    assert(count == 4 && mapped == MiB);
    subgranule(0x243 | RADEON_FLAG_32BIT, 64, 61, 1, 133, 0, false);
    assert(!count && !first_alignment);
    subgranule(0x244, 1, 1, 1, 32, 0, false);
    assert(!count);
    subgranule(0x244, 17, 12, 1, 32, 0, true);
    subgranule(0x244, 127, 61, 1, 32, 0, true);
    deny_map = 2;
    subgranule(0x244, 64, 61, 1, 133, 0, false);
    assert(count == 2 && released == 2 && unmapped == 1);
    move_map = 2;
    subgranule(0x244, 64, 61, 1, 133, 0, false);
    assert(count == 2 && released == 2 && unmapped == 2);
    puts("RADV R103 private sub-granule placement, 999424-byte extent, CPU reserve and exact cleanup passed");
}

/* R106 mapped two runs for the whole 2 MiB image, then failed stage 6.
 * Model the two physical runs as equal and move just the last free page
 * across the reserve threshold. Both placements must unwind exactly. */
static void test_r106(void)
{
    const unsigned flags[] = {0x644, 0x643};
    for (unsigned i = 0; i < sizeof(flags)/sizeof(*flags); ++i) {
        for (unsigned spare = 31; spare <= 32; ++spare) {
            struct radv_ps5_memory mem = {0};
            const bool allow = radv_ps5_private_page_layout(flags[i]);
            requested_mib = 2;
            aligned = 2;
            extra_pages = spare;
            count = released = unmapped = queries = page_calls = gaps = flex_calls = flex_queries = 0;
            mapped = 0;
            flex_free = 96 * MiB;
            assert(allow && radv_ps5_memory_alloc_split(2 * MiB, 2 * MiB, allow, false, &mem) == (spare == 32));
            assert(count == 2 && mapped == 2 * MiB && !flex_calls && !radv_ps5_flex_bytes);
            if (spare == 32) {
                assert(mem.bytes == mapped && mem.block_count == 2 && mem.granules == 1);
                assert(mem.blocks[0].end == MiB && mem.blocks[1].end == mapped);
                assert(radv_ps5_blocks_give(mem.cpu, mem.blocks, mem.block_count));
                radv_ps5_granules_give(&radv_ps5_region, mem.granule, mem.granules);
                free(mem.blocks);
            } else assert(!mem.cpu && !mem.blocks && !mem.block_count);
            assert(!va_busy && !flex_va && released == 2 && unmapped == 2);
        }
    }
    puts("RADV R106 2 MiB image in two runs passed stage 6 rejection at 31 pages and acceptance at 32");
}

int main(void)
{
    test_r106();
    test_r103();
    test_flex_plan();
    test_r102();
    requested_mib = 32;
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
    test_first_page();
    test_r93_flex();
    r95(false, 201 + 32, true);
    r95(true, 201 + 32, true);
    r95(true, 201 + 31, false);
    r95(true, 200, false);
    puts("RADV R95: 16 MiB split, flexible control, direct-only tail, reserve and rollback passed");
    puts("RADV 32 MiB: 16 KiB emergency extents, hybrid tails, reserve, bounded probes and exact cleanup passed");
}
