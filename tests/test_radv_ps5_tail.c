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

static struct { void *va; size_t bytes; } ranges[193];
static unsigned count, released, moved, unmapped;
static size_t direct, fragment, flexible, committed;
static int64_t sceKernelGetDirectMemorySize(void) { return 12288 * MiB; }
static int sceKernelAvailableDirectMemorySize(int64_t lo, int64_t hi, size_t alignment,
                                              int64_t *at, size_t *bytes)
{
    assert(!lo && hi == sceKernelGetDirectMemorySize());
    *at = count ? (128 + count) * 8 * MiB + (count >= 15 ? PS5_KERNEL_DIRECT_ALIGNMENT : 0) : 0;
    if (alignment == 2 * MiB)
        *bytes = count == 0 ? 548 * MiB : count < 14 ? 8 * MiB : count == 14 ? 2 * MiB : 0;
    else {
        assert(alignment == PS5_KERNEL_DIRECT_ALIGNMENT);
        *bytes = direct < fragment ? direct : fragment;
    }
    return 0;
}
static int sceKernelAllocateDirectMemory(int64_t lo, int64_t hi, size_t bytes, size_t alignment,
                                         int type, int64_t *at)
{
    assert(!lo && hi == sceKernelGetDirectMemorySize() && type == RADV_PS5_DIRECT_TYPE);
    assert(count < 192 && bytes && !(bytes % alignment));
    assert(direct >= bytes);
    *at = count ? (128 + count) * 8 * MiB + (count >= 15 ? PS5_KERNEL_DIRECT_ALIGNMENT : 0) : 0;
    ranges[count++].bytes = bytes;
    direct -= bytes;
    return 0;
}
static int sceKernelMapDirectMemory(void **at, size_t bytes, int prot, int flags,
                                    int64_t physical, size_t alignment)
{
    assert(prot == RADV_PS5_PROTECTION && !flags && !(physical % alignment));
    assert((uintptr_t)*at == RADV_PS5_REGION_BASE + committed && !((uintptr_t)*at % alignment));
    if (count == moved) *at = ranges;
    ranges[count-1].va = *at;
    committed += bytes;
    return 0;
}
static int sceKernelReleaseDirectMemory(int64_t physical, size_t bytes)
{
    unsigned i = physical ? physical / (8 * MiB) - 128 : 0;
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
    unsigned i = 0;
    while (i < count && ranges[i].va != at) ++i;
    assert(at && i < count && ranges[i].bytes == bytes);
    ranges[i].va = NULL;
    ++unmapped;
    return 0;
}
#define mmap(at, bytes, ...) mock_mmap(at, bytes)
#define radv_ps5_memory_grant_gpu(at, bytes) ((at) == flex_at && (bytes))
#include "allocator.inc"
#undef mmap

static void pressure(size_t extra, size_t largest, unsigned wrong, bool success)
{
    struct radv_ps5_memory mem = {0};
    direct = 654 * MiB + extra;
    flexible = 203 * MiB;
    committed = count = released = unmapped = 0;
    fragment = largest;
    moved = wrong;
    assert(radv_ps5_memory_alloc_blocks(892 * MiB, 2 * MiB, &mem) == success);
    if (success) {
        assert(mem.blocks && mem.physical < 0 && mem.block_count == count + 1);
        assert((uintptr_t)mem.cpu == RADV_PS5_REGION_BASE && mem.bytes == 892 * MiB);
        assert(radv_ps5_flex_bytes == mem.bytes - committed && flexible >= 96 * MiB);
        radv_ps5_blocks_give(mem.cpu, mem.blocks, mem.block_count);
        radv_ps5_granules_give(&radv_ps5_region, mem.granule, mem.granules);
        free(mem.blocks);
    }
    assert(released == count && unmapped == count && !va_busy && !flex_at);
    assert(direct == 654 * MiB + extra && flexible == 203 * MiB && !radv_ps5_flex_bytes);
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
int main(void)
{
    pressure(0, MiB, 0, false);
    pressure(131 * MiB, 768 * 1024, 0, true);
    assert(count == 190);
    pressure(131 * MiB - 65536, 768 * 1024, 0, false);
    pressure(134 * MiB, 768 * 1024, 0, true);
    assert(count == 192);
    pressure(150 * MiB, 512 * 1024, 0, false);
    assert(count == 192);
    pressure(150 * MiB, 768 * 1024, 19, false);
    assert(count == 19);
    assert(failure() == -2 && callbacks == 1);
    puts("RADV 892 MiB split: reserve, 64 KiB tails, cap, rollback and failed callback passed");
}
