/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint64_t VkDeviceMemory, VkDeviceSize, VkBufferView;
typedef uint32_t UINT, D3D12_TILE_RANGE_FLAGS, D3D12_TILE_MAPPING_FLAGS, VkDescriptorSet, VkDescriptorType;
#define VKD3D_TILE_SIZE UINT64_C(65536)
#define VKD3D_INVALID_TILE_INDEX (~0u)
#define VK_NULL_HANDLE 0
#define VK_WHOLE_SIZE UINT64_MAX
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define min(a,b) ((a) < (b) ? (a) : (b))
#include "types.inc"
enum { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
       VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
       VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,
       VK_DESCRIPTOR_TYPE_MUTABLE_EXT, VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
typedef struct { uint64_t sampler, imageView; uint32_t imageLayout; } VkDescriptorImageInfo;
typedef struct { uint64_t buffer, offset, range; } VkDescriptorBufferInfo;
typedef struct {
    unsigned sType, descriptorType, dstSet, dstBinding, dstArrayElement, descriptorCount;
    const void *pNext;
    const VkBufferView *pTexelBufferView;
    const VkDescriptorImageInfo *pImageInfo;
    const VkDescriptorBufferInfo *pBufferInfo;
} VkWriteDescriptorSet;
struct vkd3d_vk_device_procs { int dummy; };
struct d3d12_device {
    struct vkd3d_vk_device_procs vk_procs;
    struct { bool amdgpu_broken_null_tile_mapping; } workarounds;
    int vk_device;
};
struct d3d12_descriptor_heap { struct d3d12_device *device; };
#define VK_CALL(expr) ((void)vk_procs, expr)
static unsigned covered, updates, allocations, denied;
static void *vkd3d_calloc(size_t count, size_t size) {
    assert(count * size <= 4096 * sizeof(VkDescriptorBufferInfo));
    ++allocations;
    return denied ? NULL : calloc(count, size);
}
#define vkd3d_free free
static void vkUpdateDescriptorSets(int d, unsigned n, VkWriteDescriptorSet *w, unsigned copies, void *list) {
    assert(d == 42 && n == 1 && !copies && !list && !w->pNext);
    assert(w->dstSet == 7 && w->dstBinding == 9 && w->dstArrayElement == covered);
    assert(w->descriptorCount && w->descriptorCount <= (denied ? 64u : 4096u));
    assert(!!w->pImageInfo + !!w->pBufferInfo + !!w->pTexelBufferView == 1);
    for (unsigned i = 0; i < w->descriptorCount; ++i) {
        if (w->descriptorType <= VK_DESCRIPTOR_TYPE_STORAGE_IMAGE) {
            const VkDescriptorImageInfo *p = w->pImageInfo + i;
            assert(!p->sampler && !p->imageView && !p->imageLayout);
        } else if (w->descriptorType <= VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
            const VkDescriptorBufferInfo *p = w->pBufferInfo + i;
            assert(!p->buffer && !p->offset && p->range == VK_WHOLE_SIZE);
        } else assert(!w->pTexelBufferView[i]);
    }
    covered += w->descriptorCount;
    ++updates;
}

enum { D3D12_TILE_RANGE_FLAG_NONE, D3D12_TILE_RANGE_FLAG_SKIP, D3D12_TILE_RANGE_FLAG_NULL,
       D3D12_TILE_RANGE_FLAG_REUSE_SINGLE_TILE, VKD3D_RESOURCE_RESERVED, VKD3D_SUBMISSION_BIND_SPARSE };
typedef struct { unsigned X,Y,Z,Subresource; } D3D12_TILED_RESOURCE_COORDINATE;
typedef struct { unsigned NumTiles, UseBox, Width, Height, Depth; } D3D12_TILE_REGION_SIZE;
struct d3d12_sparse_tile { VkDeviceMemory vk_memory; VkDeviceSize vk_offset; };
struct d3d12_sparse_info { unsigned tile_count; struct d3d12_sparse_tile *tiles; };
typedef struct d3d12_resource { struct d3d12_sparse_info sparse; unsigned flags; } ID3D12Resource;
typedef struct d3d12_command_queue { struct d3d12_device *device; } ID3D12CommandQueue;
typedef struct d3d12_heap {
    struct { VkDeviceSize SizeInBytes; } desc;
    struct { struct { VkDeviceMemory vk_memory; } device_allocation; VkDeviceSize offset; } allocation;
} ID3D12Heap;
struct d3d12_command_queue_submission {
    unsigned type;
    struct { unsigned mode, bind_count; struct vkd3d_sparse_memory_bind *bind_infos;
             ID3D12Resource *dst_resource, *src_resource; } bind_sparse;
};
#define STDMETHODCALLTYPE
#define TRACE(...) ((void)flags)
#define WARN(...) ((void)0)
#define ERR(...) ((void)0)
#define impl_from_ID3D12CommandQueue(x) (x)
#define impl_from_ID3D12Resource(x) (x)
#define impl_from_ID3D12Heap(x) (x)
#define d3d12_resource_incref(x) ((void)(x))
#define vkd3d_config_flags 0
#define VKD3D_CONFIG_FLAG_SKIP_NULL_SPARSE_TILES 1
static unsigned vkd3d_get_tile_index_from_region(struct d3d12_sparse_info *s,
        D3D12_TILED_RESOURCE_COORDINATE *c, D3D12_TILE_REGION_SIZE *r, unsigned i) {
    unsigned tile = c->X + (r->UseBox ? i % r->Width : i);
    return tile < s->tile_count ? tile : VKD3D_INVALID_TILE_INDEX;
}
static bool vkd3d_array_reserve(void **data, size_t *capacity, size_t n, size_t size) {
    if (n <= *capacity) return true;
    *capacity = n * 2;
    *data = realloc(*data, *capacity * size);
    return !!*data;
}
static unsigned submissions;
static void d3d12_command_queue_add_submission(ID3D12CommandQueue *q, struct d3d12_command_queue_submission *sub) {
    struct vkd3d_sparse_memory_bind *b = sub->bind_sparse.bind_infos;
    assert(q && sub->bind_sparse.bind_count == 2 && b[0].dst_tile == 0 && b[1].dst_tile == 1);
    assert(b[0].vk_memory == 27 && b[1].vk_memory == 27);
    assert(b[0].vk_offset == VKD3D_TILE_SIZE * (submissions ? 2 : 0));
    assert(b[1].vk_offset == VKD3D_TILE_SIZE * (submissions == 2 ? 3 : 1));
    free(b);
    ++submissions;
}
#include "functions.inc"

static void test_tiles(void) {
    struct d3d12_device dev = {0};
    ID3D12CommandQueue q = {&dev};
    ID3D12Resource res = {{1048576, NULL}, VKD3D_RESOURCE_RESERVED};
    ID3D12Heap heap = {{4 * VKD3D_TILE_SIZE}, {{27}, 0}};
    D3D12_TILE_REGION_SIZE sizes[] = {{.NumTiles = 2}, {.NumTiles = 1}};
    D3D12_TILED_RESOURCE_COORDINATE coords[2] = {{0}};
    allocations = denied = 0;
    d3d12_command_queue_UpdateTileMappings(&q, &res, 1, coords, sizes, &heap, 1, NULL, NULL, NULL, 0);
    assert(submissions == 1 && !allocations);
    res.sparse.tile_count = 4;
    d3d12_command_queue_UpdateTileMappings(&q, &res, 2, coords, sizes, &heap, 1, NULL, NULL, NULL, 0);
    sizes[0] = (D3D12_TILE_REGION_SIZE){.NumTiles = 4, .UseBox = 1, .Width = 2};
    d3d12_command_queue_UpdateTileMappings(&q, &res, 1, coords, sizes, &heap, 1, NULL, NULL, NULL, 0);
    assert(submissions == 3 && allocations == 2);
    denied = 1;
    d3d12_command_queue_UpdateTileMappings(&q, &res, 1, coords, sizes, &heap, 1, NULL, NULL, NULL, 0);
    assert(submissions == 3);
}

static void test_compact(void) {
    enum { N = 65536 };
    static struct vkd3d_sparse_memory_bind binds[N];
    static struct d3d12_sparse_tile tiles[N];
    ID3D12Resource src = {{N, tiles}, VKD3D_RESOURCE_RESERVED};
    assert(sizeof(*binds) == 24);
    for (unsigned mode = 0; mode < 2; ++mode) {
        for (unsigned i = 0; i < N; ++i) {
            unsigned j = N - i - 1;
            tiles[j].vk_memory = (i / 41) % 3;
            tiles[j].vk_offset = (uint64_t)(i % 73) * VKD3D_TILE_SIZE;
            binds[i].dst_tile = 2 * (i / 100) + i;
            binds[i].src_tile = j;
            binds[i].vk_memory = mode ? 0 : tiles[j].vk_memory;
            binds[i].vk_offset = mode ? 0 : tiles[j].vk_offset;
        }
        unsigned count = vkd3d_compact_sparse_bind_ranges(&src, binds, N, mode);
        unsigned index = 0;
        assert(count > 1 && count < N);
        for (unsigned i = 0; i < count; ++i) {
            for (unsigned j = 0; j < binds[i].tile_count; ++j, ++index) {
                assert(index < N && binds[i].dst_tile + j == 2 * (index / 100) + index);
                assert(binds[i].vk_memory == tiles[N - index - 1].vk_memory);
                assert(!binds[i].vk_memory || binds[i].vk_offset + j * VKD3D_TILE_SIZE == tiles[N - index - 1].vk_offset);
            }
        }
        assert(index == N);
    }
}

int main(void) {
    struct d3d12_device dev = {.vk_device = 42};
    struct d3d12_descriptor_heap heap = {&dev};
    const unsigned sizes[] = {0, 1, 64, 65, 4096, 4097, 1048577};
    test_tiles();
    test_compact();
    for (unsigned type = 0; type < VK_DESCRIPTOR_TYPE_MUTABLE_EXT; ++type)
        for (denied = 0; denied <= 1; ++denied)
            for (unsigned i = 0; i < ARRAY_SIZE(sizes); ++i) {
                covered = updates = allocations = 0;
                d3d12_descriptor_heap_zero_initialize(&heap, type, 7, 9, sizes[i]);
                unsigned step = denied ? 64 : 4096;
                assert(covered == sizes[i] && updates == (sizes[i] + step - 1) / step);
                assert(allocations == (sizes[i] > 64));
            }
    puts("VKD3D sparse update, copy, overlaps and bounded null descriptor writes passed");
}
