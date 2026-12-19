/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "radv_ps5_platform.h"

#define MiB (UINT64_C(1) << 20)
#define MIN2(x,y) ((x) < (y) ? (x) : (y))
#define MAX2(x,y) ((x) > (y) ? (x) : (y))
#define DIV_ROUND_UP(x,y) (((x)+(y)-1)/(y))
#define align(x,y) (DIV_ROUND_UP(x,y)*(y))
typedef uint64_t ULONGLONG;
static size_t pool;
static size_t sceKernelGetDirectMemorySize(void) { return pool; }
#include "budget.inc"

#define VKD3D_VA_BLOCK_SIZE (2 * MiB)
#define VKD3D_MEMORY_IMAGE_HEAP_SUBALLOCATE_THRESHOLD (8 * MiB)
#define E_OUTOFMEMORY (-1)
#define FAILED(hr) ((hr) < 0)
struct request { struct { size_t size; } memory_requirements; };
static unsigned calls;
static int error;
static size_t capacity;
static int request_chunk(struct request *info)
{
    ++calls;
    return info->memory_requirements.size <= capacity ? 0 : error;
}
#define vkd3d_memory_chunk_create(d,a,info,o) request_chunk(info)
static int allocate(size_t minimum_size)
{
    struct request alloc_info = {{minimum_size < 2 * MiB ? 16 * MiB : 32 * MiB}};
    int hr;
    calls = 0;
#include "chunk.inc"
    return 0;
}

static size_t extents[32], live, flex, mappings;
static bool reserved;
#define RADV_PS5_PROTECTION 0
#define RADV_PS5_DIRECT_TYPE 0
#define PS5_KERNEL_DIRECT_ALIGNMENT (64u << 10)
#define RADV_PS5_REGION_BASE (1ull << 36)
#define RADV_PS5_REGION_BYTES (1ull << 30)
typedef bool simple_mtx_t;
#define SIMPLE_MTX_INITIALIZER false
#define simple_mtx_lock(m) assert(!*(m)); *(m) = true
#define simple_mtx_unlock(m) assert(*(m)); *(m) = false
#define radv_ps5_granules_take(g,n,a) (assert(!reserved), reserved = true, 0u)
#define radv_ps5_granules_give(g,i,n) do { assert(reserved); reserved = false; } while (0)
#define sceKernelAvailableFlexibleMemorySize(p) (*(p) = flex, 0)
#define mmap(p,n,...) (flex -= (n), (p))
#define MAP_FAILED ((void *)-1)
#define radv_ps5_memory_grant_gpu(p,n) true
#define sceKernelMunmap(p,n) unmap(p,n)
static int unmap(void *p, size_t n)
{
    assert(p && n && mappings);
    mappings--;
    return 0;
}

static int available(int64_t *start, size_t *size)
{
    *start = 0;
    for (unsigned i = 1; i < 32; i++) if (extents[i] > extents[*start]) *start = i;
    *size = extents[*start];
    return 0;
}
#define sceKernelAvailableDirectMemorySize(l,h,a,p,n) available(p,n)
static int take(size_t n, int64_t *p)
{
    size_t size;
    available(p, &size);
    if (n > size) return -1;
    extents[*p] -= n;
    live += n;
    return 0;
}
#define sceKernelAllocateDirectMemory(l,h,n,a,t,p) take(n,p)
#define sceKernelMapDirectMemory(p,n,pr,f,o,a) (assert((a) >= RADV_PS5_PAGE_BYTES), mappings++,0)
static int sceKernelReleaseDirectMemory(int64_t o, size_t n)
{
    assert(o >= 0 && o < 32 && live >= n);
    live -= n;
    extents[o] += n;
    return 0;
}
#include "split.inc"

int main(void)
{
    pool = 12288 * MiB;
    assert(ps5_total_memory() == 16384 * MiB && ps5_direct_capacity() == pool);
    assert(radv_ps5_budget_usage(pool, pool, 0) == pool);
    assert(radv_ps5_budget_usage(pool, pool, UINT64_MAX) == 1024 * MiB);
    for (size_t i = 1, prev = pool; i <= pool / MiB; i++) {
        size_t charged = radv_ps5_budget_usage(pool, pool, i * MiB);
        assert(charged <= prev && pool - charged <= i * MiB && charged >= 1024 * MiB);
        prev = charged;
    }
    pool = 0;
    assert(ps5_total_memory() == 16384 * MiB && !ps5_direct_capacity());
    pool = SIZE_MAX;
    assert(!ps5_direct_capacity());
    pool = 12288 * MiB;
    capacity = 2 * MiB;
    error = E_OUTOFMEMORY;
    assert(!allocate(65536) && calls == 2);
    assert(allocate(capacity + 1) == E_OUTOFMEMORY && calls == 2);
    capacity = 8 * MiB;
    assert(!allocate(capacity - 1) && calls == 2);
    error = -2;
    assert(allocate(65536) == -2 && calls == 1);
    capacity = 32 * MiB;
    assert(!allocate(65536) && calls == 1);

    struct radv_ps5_memory mem = {0};
    extents[0] = 66 * MiB;
    for (unsigned i = 1; i < 32; ++i) extents[i] = 2 * MiB;
    assert(radv_ps5_memory_alloc_blocks(128 * MiB, 2 * MiB, &mem));
    assert(mem.block_count == 32 && live == 128 * MiB && reserved);
    radv_ps5_blocks_give(mem.cpu, mem.blocks, mem.block_count);
    free(mem.blocks);
    reserved = false;
    memset(extents, 0, sizeof(extents));
    /* A real request with a synthetic distribution matching the logged
     * 324 MiB direct prefix in 19 pieces. A failed retry cannot leak it. */
    extents[0] = 36 * MiB;
    for (unsigned i = 1; i < 19; ++i) extents[i] = 16 * MiB;
    flex = 203 * MiB;
    assert(!radv_ps5_memory_alloc_blocks(892 * MiB, 2 * MiB, &mem));
    assert(!live && !reserved && !mappings && flex == 203 * MiB);
    extents[19] = 568 * MiB;
    assert(radv_ps5_memory_alloc_blocks(892 * MiB, 2 * MiB, &mem));
    assert(live == 892 * MiB);
    radv_ps5_blocks_give(mem.cpu, mem.blocks, mem.block_count);
    free(mem.blocks);
    assert(!live && !mappings);
    puts("PC5 UMA pool, budget, bounded chunk growth, 32 extents and 892 MiB rollback passed");
    return 0;
}
