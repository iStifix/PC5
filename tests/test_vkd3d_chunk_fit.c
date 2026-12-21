/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MiB (UINT64_C(1) << 20)
#define VKD3D_VA_BLOCK_SIZE (2 * MiB)
#define align(x, a) (((x) + (a) - 1) & ~((a) - 1))
#define max(x, y) ((x) > (y) ? (x) : (y))
#define min(x, y) ((x) < (y) ? (x) : (y))
typedef uint64_t VkDeviceSize;
typedef int HRESULT;
enum { S_OK, E_OUTOFMEMORY = -1, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2 = 2,
       VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT = 3 };
typedef struct { VkDeviceSize size, alignment; } VkMemoryRequirements;
struct vkd3d_memory_allocation {
    struct { VkDeviceSize size; } resource;
    VkDeviceSize offset;
    struct vkd3d_memory_chunk *chunk;
};
struct vkd3d_vk_device_procs { int unused; };
struct d3d12_device {
    struct vkd3d_vk_device_procs vk_procs;
    struct { int EXT_memory_budget; } vk_info;
    int vk_physical_device;
};
typedef struct { int sType; VkDeviceSize heapBudget[2], heapUsage[2]; } VkPhysicalDeviceMemoryBudgetPropertiesEXT;
typedef struct {
    int sType;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT *pNext;
    struct { unsigned memoryTypeCount; struct { unsigned heapIndex; } memoryTypes[3]; } memoryProperties;
} VkPhysicalDeviceMemoryProperties2;
static unsigned queries, reserve_calls;
static bool deny;
static VkDeviceSize slack[2];
static void vkGetPhysicalDeviceMemoryProperties2(int device, VkPhysicalDeviceMemoryProperties2 *p)
{
    assert(!device && p->sType == 2 && p->pNext->sType == 3);
    ++queries;
    p->memoryProperties.memoryTypeCount = 3;
    p->memoryProperties.memoryTypes[2].heapIndex = 1;
    for (unsigned i = 0; i < 2; ++i) {
        p->pNext->heapBudget[i] = 512 * MiB;
        p->pNext->heapUsage[i] = 512 * MiB - slack[i];
    }
}
#define VK_CALL(expr) ((void)vk_procs, expr)
static bool vkd3d_array_reserve(void **ptr, size_t *cap, size_t n, size_t size)
{
    assert(n > *cap);
    ++reserve_calls;
    if (deny) return false;
    void *p = malloc(n * size);
    assert(p);
    if (*cap) memcpy(p, *ptr, *cap * size);
    free(*ptr);
    *ptr = p;
    *cap = n;
    return true;
}
static void vkd3d_memory_allocation_slice(struct vkd3d_memory_allocation *dst,
        const struct vkd3d_memory_allocation *src, VkDeviceSize offset, VkDeviceSize size)
{
    assert(offset + size <= src->resource.size);
    dst->resource.size = size;
    dst->offset = offset;
}
#include "chunks.inc"

static void sizing(void)
{
    struct d3d12_device dev = {0};
    assert(vkd3d_pc5_chunk_size(&dev, 1, 1, 16 * MiB) == 16 * MiB && !queries);
    dev.vk_info.EXT_memory_budget = 1;
    slack[0] = 5 * MiB;
    slack[1] = 260 * MiB;
    assert(vkd3d_pc5_chunk_size(&dev, 3, 1, 16 * MiB) == 2 * MiB);
    assert(vkd3d_pc5_chunk_size(&dev, 4, 3 * MiB, 32 * MiB) == 32 * MiB);
    slack[0] = slack[1] = 52 * MiB;
    assert(vkd3d_pc5_chunk_size(&dev, 7, 3 * MiB, 32 * MiB) == 10 * MiB);
    slack[1] = UINT64_MAX;
    assert(vkd3d_pc5_chunk_size(&dev, 4, 7 * MiB, 32 * MiB) == 8 * MiB && queries == 4);
}

enum { SPACE = 512, ACTIVE = 120 };
static void verify(struct vkd3d_memory_chunk *c, struct vkd3d_memory_allocation *live)
{
    unsigned char in_use[SPACE] = {0};
    unsigned count = 0;
    VkDeviceSize bytes = 0;
    for (unsigned i = 0; i < ACTIVE; ++i) {
        if (!live[i].chunk) continue;
        ++count;
        bytes += live[i].resource.size;
        assert(live[i].chunk == c && live[i].offset + live[i].resource.size <= SPACE);
        for (unsigned j = 0; j < live[i].resource.size; ++j) assert(!in_use[live[i].offset + j]++);
    }
    assert(count == c->live_slices && count + c->free_ranges_count <= c->free_ranges_size);
    assert(bytes == c->pc5_slice_bytes);
    for (size_t i = 0; i < c->free_ranges_count; ++i) {
        struct vkd3d_memory_free_range r = c->free_ranges[i];
        assert(r.length && r.offset + r.length <= SPACE && r.length <= c->largest_free_bound);
        if (i) assert(c->free_ranges[i-1].offset + c->free_ranges[i-1].length < r.offset);
        for (unsigned j = 0; j < r.length; ++j) assert(!in_use[r.offset + j]++);
    }
    for (unsigned i = 0; i < SPACE; ++i) assert(in_use[i] == 1);
}
int main(void)
{
    sizing();
    struct vkd3d_memory_chunk c = {0};
    struct vkd3d_memory_allocation live[ACTIVE] = {0};
    c.allocation.resource.size = c.largest_free_bound = SPACE;
    c.free_ranges = calloc(2, sizeof(*c.free_ranges));
    assert(c.free_ranges);
    c.free_ranges_size = 2;
    c.free_ranges_count = 1;
    c.free_ranges[0].length = SPACE;
    VkMemoryRequirements req = {3, 1};
    assert(!vkd3d_memory_chunk_allocate_range(&c, &req, &live[0]));
    req.alignment = 8;
    deny = true;
    assert(vkd3d_memory_chunk_allocate_range(&c, &req, &live[1]) == E_OUTOFMEMORY);
    verify(&c, live);
    deny = false;
    assert(!vkd3d_memory_chunk_allocate_range(&c, &req, &live[1]));
    req.alignment = 1;
    assert(!vkd3d_memory_chunk_allocate_range(&c, &req, &live[2]) && live[2].offset == 3);
    uint32_t state = 123;
    for (unsigned i = 0; i < 100000 + ACTIVE; ++i) {
        state = state * 1664525u + 1013904223u;
        unsigned j = i >= 100000 ? i - 100000 : (state >> 8) % ACTIVE;
        if (live[j].chunk) {
            unsigned before = reserve_calls;
            deny = true;
            vkd3d_memory_chunk_free_range(&c, &live[j]);
            assert(before == reserve_calls);
            live[j].chunk = NULL;
        } else if (i < 100000) {
            deny = (state & 31) == 0;
            req.size = 1 + (state >> 17) % 19;
            req.alignment = 1u << ((state >> 5) % 6);
            if (!vkd3d_memory_chunk_allocate_range(&c, &req, &live[j]))
                assert(!(live[j].offset & (req.alignment - 1)));
        }
        verify(&c, live);
    }
    assert(vkd3d_memory_chunk_is_free(&c) && !c.live_slices);
    free(c.free_ranges);
    puts("VKD3D budget sizing, disjoint ownership, metadata failures and 100000 allocation/free operations passed");
}
