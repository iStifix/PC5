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
#define PS5_KERNEL_DIRECT_ALIGNMENT UINT64_C(65536)
#define RADV_PS5_REGION_BASE UINT64_C(0x4000000000)
#define RADV_PS5_REGION_BYTES (UINT64_C(256) << 30)
#define RADV_PS5_DIRECT_TYPE 3
#define RADV_PS5_PROTECTION 15
typedef int simple_mtx_t;
#define SIMPLE_MTX_INITIALIZER 0
static void simple_mtx_lock(int *m) { assert(!*m); *m = 1; }
static void simple_mtx_unlock(int *m) { assert(*m); *m = 0; }
static int radv_ps5_region, va_busy;
static unsigned radv_ps5_granules_take(int *r, unsigned n, unsigned a)
{
    assert(r == &radv_ps5_region && !va_busy && n == 446 && a == 1);
    va_busy = 1;
    return 0;
}
static void radv_ps5_granules_give(int *r, unsigned i, unsigned n)
{
    assert(r == &radv_ps5_region && va_busy && !i && n == 446);
    va_busy = 0;
}

static struct { void *va; size_t bytes; uint64_t physical; } ranges[32768];
static unsigned count, released, moved, unmapped, cursor, groups, fail_group;
static unsigned adjacent, timeout_at, fail_growth, growth, first_mib, no_prefix, first_refused;
static unsigned deny_map, deny_unmap, partial;
static size_t direct, fragment, flexible, committed;
#define PC5_TEST_ALLOC_CLOCK
uint64_t radv_ps5_now_ns(void)
{
    return timeout_at && count >= timeout_at ? UINT64_C(250000000) : 0;
}
static uint64_t placement(void)
{
    if (!count) return 0;
    if (count < 15 && !no_prefix) return (128 + count) * 8 * MiB;
    if (adjacent && count > 15) return ranges[count-1].physical + ranges[count-1].bytes;
    return 2 * 1024 * MiB + (uint64_t)count *
           (fragment <= 256 * 1024 ? 256 * 1024 : 2 * MiB) + PS5_KERNEL_DIRECT_ALIGNMENT;
}
static int64_t sceKernelGetDirectMemorySize(void) { return 12288 * MiB; }
static int sceKernelAvailableDirectMemorySize(int64_t lo, int64_t hi, size_t alignment,
                                              int64_t *at, size_t *bytes)
{
    assert(!lo && hi == sceKernelGetDirectMemorySize());
    *at = placement();
    if (alignment == 2 * MiB && !no_prefix)
        *bytes = count == 0 ? first_mib * MiB : count < 14 ? 8 * MiB : count == 14 ? 2 * MiB : 0;
    else {
        assert(alignment == PS5_KERNEL_DIRECT_ALIGNMENT || (no_prefix && !count && alignment == 2 * MiB));
        *bytes = direct < fragment ? direct : fragment;
    }
    return 0;
}
static int sceKernelAllocateDirectMemory(int64_t lo, int64_t hi, size_t bytes, size_t alignment,
                                         int type, int64_t *at)
{
    assert(!lo && hi == sceKernelGetDirectMemorySize() && type == RADV_PS5_DIRECT_TYPE);
    assert(count < 32768 && bytes && !(bytes % RADV_PS5_PAGE_BYTES));
    assert(alignment >= PS5_KERNEL_DIRECT_ALIGNMENT);
    assert(direct >= bytes);
    if (first_refused && bytes < PS5_KERNEL_DIRECT_ALIGNMENT) return -1;
    *at = placement();
    assert((uint64_t)*at + bytes <= (uint64_t)hi && !(*at % alignment));
    ranges[count].physical = *at;
    ranges[count++].bytes = bytes;
    direct -= bytes;
    return 0;
}
static int sceKernelMapDirectMemory(void **at, size_t bytes, int prot, int flags,
                                    int64_t physical, size_t alignment)
{
    assert(prot == RADV_PS5_PROTECTION && !flags && !(physical % alignment));
    assert((uintptr_t)*at == RADV_PS5_REGION_BASE + committed && !((uintptr_t)*at % alignment));
    if (count == deny_map) return -1;
    if (count == moved) *at = ranges;
    ranges[count-1].va = *at;
    committed += bytes;
    return 0;
}
static int sceKernelReleaseDirectMemory(int64_t physical, size_t bytes)
{
    unsigned i = (moved || deny_map) ? (released ? released - 1 : count - 1) : released;
    assert(ranges[i].physical == (uint64_t)physical);
    assert(i < count && !ranges[i].va && ranges[i].bytes == bytes);
    ranges[i].bytes = 0;
    direct += bytes;
    ++released;
    return 0;
}
static int sceKernelAvailableFlexibleMemorySize(size_t *avail) { *avail = flexible; return 0; }
static void *flex_at;
static void *mock_mmap(void *at, size_t bytes)
{
    assert(!flex_at && (uintptr_t)at == RADV_PS5_REGION_BASE + committed);
    assert(flexible >= 96 * MiB + bytes);
    flexible -= bytes;
    return flex_at = at;
}
static int sceKernelMunmap(void *at, size_t bytes)
{
    if (at == flex_at) {
        flexible += bytes;
        flex_at = NULL;
        return 0;
    }
    unsigned i = at == ranges ? count - 1 : cursor;
    assert(at && i < count && ranges[i].va == at);
    if (bytes > ranges[i].bytes) {
        ++groups;
        if (partial) {
            assert(!i && bytes == 16 * ranges[0].bytes);
            /* The first mapping has already disappeared. A retry on its
             * address could now affect a new owner. */
            ranges[0].va = NULL;
            cursor = 16;
            return -1;
        }
        if (fail_group) return -1;
    }
    if (deny_unmap) { --deny_unmap; return -1; }
    while (bytes) {
        assert(i < count && ranges[i].bytes && bytes >= ranges[i].bytes);
        bytes -= ranges[i].bytes;
        ranges[i++].va = NULL;
        ++unmapped;
    }
    if (at != ranges) cursor = i;
    return 0;
}
static void *metadata(size_t bytes)
{
    assert(bytes && bytes <= 32769 * sizeof(struct radv_ps5_block));
    ++growth;
    return fail_growth == growth ? NULL : malloc(bytes);
}
#define malloc metadata
#define mmap(at, bytes, ...) mock_mmap(at, bytes)
#define radv_ps5_memory_grant_gpu(at, bytes) ((at) == flex_at && (bytes))
#include "allocator.inc"
#undef mmap
#undef malloc

static void pressure(size_t extra, size_t largest, unsigned wrong, bool success)
{
    struct radv_ps5_memory mem = {0};
    const size_t total = (no_prefix ? 0 : (first_mib + 106) * MiB) + extra;
    direct = total;
    flexible = 203 * MiB;
    committed = count = released = unmapped = cursor = growth = groups = 0;
    fragment = largest;
    moved = wrong;
    assert(radv_ps5_memory_alloc_blocks(892 * MiB, 2 * MiB, &mem) == success);
    if (success) {
        assert(mem.blocks && mem.physical < 0 && mem.block_count == count + !!radv_ps5_flex_bytes);
        assert((uintptr_t)mem.cpu == RADV_PS5_REGION_BASE && mem.bytes == 892 * MiB);
        assert(radv_ps5_flex_bytes == mem.bytes - committed && flexible >= 96 * MiB);
        assert(radv_ps5_blocks_give(mem.cpu, mem.blocks, mem.block_count));
        radv_ps5_granules_give(&radv_ps5_region, mem.granule, mem.granules);
        free(mem.blocks);
    }
    assert(released == count && unmapped + (deny_map == count) == count && !va_busy && !flex_at);
    assert(direct == total && flexible == 203 * MiB && !radv_ps5_flex_bytes);
}

struct radv_physical_device {
    struct { unsigned memoryTypeCount; struct { unsigned heapIndex; } memoryTypes[2]; } memory_properties;
};
static unsigned callbacks;
static const struct radv_physical_device pdev_fixture = {.memory_properties = {2, {{0}, {1}}}};
#define radv_device_physical(device) (&pdev_fixture)
static void vk_emit_device_memory_report(void *vk, unsigned event, uint64_t id, uint64_t size,
                                         unsigned type, uint64_t handle, unsigned heap)
{
    assert(vk && !id && !handle && event == 1 && type == 2 && size == 892 * MiB && heap == 1);
    ++callbacks;
}
static int failure(void)
{
    enum { VK_DEVICE_MEMORY_REPORT_EVENT_TYPE_ALLOCATION_FAILED_EXT = 1, VK_OBJECT_TYPE_DEVICE_MEMORY = 2 };
    struct device { struct { int memory_reports; } vk; } d = {{1}}, *device = &d;
    struct request { unsigned memoryTypeIndex; uint64_t allocationSize; } r = {1, 892 * MiB}, *pAllocateInfo = &r;
    int result = -2;
    void *mem = malloc(64);
    assert(mem);
#define radv_free_memory(device, pAllocator, mem) free(mem)
    goto fail;
#include "failure.inc"
}
static void test_uncertain_unmap(void)
{
    struct radv_ps5_block blocks[16];
    uint8_t *base = (uint8_t *)(uintptr_t)RADV_PS5_REGION_BASE;
    count = 16;
    cursor = released = groups = 0;
    for (unsigned j = 0; j < count; ++j) {
        ranges[j].bytes = RADV_PS5_PAGE_BYTES;
        ranges[j].va = base + j * RADV_PS5_PAGE_BYTES;
        ranges[j].physical = (31 - j) * 65536u;
        blocks[j] = (struct radv_ps5_block){ranges[j].physical, (j + 1) * RADV_PS5_PAGE_BYTES};
    }
    radv_ps5_batch_units = 7;
    partial = 1;
    assert(!radv_ps5_blocks_give(base, blocks, count));
    assert(groups == 1 && !released && radv_ps5_batch_units == 6);
    partial = 0;
}

int main(void)
{
    first_mib = 548;
    pressure(0, MiB, 0, false);
    pressure(131 * MiB, 768 * 1024, 0, true);
    assert(count == 190);
    pressure(131 * MiB - 65536, 768 * 1024, 0, false);
    pressure(134 * MiB, 768 * 1024, 0, true);
    assert(count == 194);
    pressure(150 * MiB, 512 * 1024, 0, true);
    assert(count == 315);
    pressure(150 * MiB, 768 * 1024, 19, false);
    assert(count == 19);
    /* Match the 314 MiB first extent and the 491.6875 MiB direct total.
     * The descriptor limit cannot create physical bytes. With another
     * 293.3125 MiB returned by the CPU, the same request fits exactly. */
    first_mib = 314;
    pressure(515571712 - 420 * MiB, 256 * 1024, 0, false);
    assert(committed == 515571712);
    pressure(365 * MiB, 256 * 1024, 0, true);
    assert(count == 1475 && growth == 3);
    pressure(365 * MiB, 16384, 0, true);
    assert(count == 23375 && growth == 5);
    const unsigned original = groups;
    for (unsigned n = 1; n <= 4; n *= 2) {
        radv_ps5_batch_units = 7 ^ n;
        pressure(365 * MiB, n * 16384, 0, true);
        assert(groups == original);
        radv_ps5_batch_units = n;
        pressure(365 * MiB, n * 16384, 0, true);
        assert(groups == original + (count - 15) / 16);
        assert(!radv_ps5_flex_bytes && !va_busy);
    }
    radv_ps5_batch_units = 0;
    pressure(365 * MiB - 16384, 16384, 0, false);
    first_refused = 1;
    pressure(365 * MiB, 16384, 0, false);
    assert(count == 15);
    first_refused = 0;
    timeout_at = 192;
    pressure(365 * MiB, 16384, 0, false);
    assert(count == 192);
    timeout_at = 0;
    for (fail_growth = 1; fail_growth <= 5; ++fail_growth)
        pressure(365 * MiB, 16384, 0, false);
    fail_growth = 0;
    deny_map = 508;
    pressure(365 * MiB, 65536, 0, false);
    deny_map = 0;
    adjacent = 1;
    deny_unmap = 1;
    pressure(365 * MiB, 65536, 0, true);
    assert(groups == 2 && !deny_unmap); /* adjacent 8 MiB prefix runs and the 64 KiB tail */
    fail_group = 1;
    pressure(365 * MiB, 65536, 0, true);
    assert(groups == 2);
    adjacent = fail_group = 0;
    no_prefix = 1;
    pressure(892 * MiB, 256 * 1024, 0, true);
    assert(count == 3568);
    pressure(892 * MiB, 16384, 0, false);
    assert(count == RADV_PS5_MAX_BLOCKS);
    assert(failure() == -2 && callbacks == 1);
    test_uncertain_unmap();
    puts("RADV 892 MiB split: 16 KiB tails, dynamic limits, aggregation, rollback, timeout and reports passed");
}
