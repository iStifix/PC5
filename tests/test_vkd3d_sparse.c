/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Use the driver's memory masks and the actual VKD3D heap and chunk selection
 * code. Only allocation, command submission and the platform API are modeled. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int HRESULT;
typedef uint32_t D3D12_HEAP_TYPE, D3D12_HEAP_FLAGS, VkMemoryPropertyFlags;
typedef uint64_t VkDeviceSize, VkBufferUsageFlags2KHR;
typedef struct { uint32_t Type, CPUPageProperty, MemoryPoolPreference; } D3D12_HEAP_PROPERTIES;
typedef struct { D3D12_HEAP_PROPERTIES Properties; D3D12_HEAP_FLAGS Flags; uint64_t SizeInBytes, Alignment; } D3D12_HEAP_DESC;
typedef struct { uint64_t size, alignment; uint32_t memoryTypeBits; } VkMemoryRequirements;
enum {
    S_OK = 0, E_OUTOFMEMORY = -1,
    D3D12_HEAP_TYPE_DEFAULT = 1, D3D12_HEAP_TYPE_UPLOAD, D3D12_HEAP_TYPE_READBACK,
    D3D12_HEAP_TYPE_CUSTOM, D3D12_HEAP_TYPE_GPU_UPLOAD,
    D3D12_CPU_PAGE_PROPERTY_WRITE_COMBINE = 2, D3D12_CPU_PAGE_PROPERTY_WRITE_BACK,
    D3D12_MEMORY_POOL_L0 = 1,
    D3D12_RESOURCE_HEAP_TIER_2 = 2, D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT = 4 << 20,
    D3D12_HEAP_FLAG_DENY_BUFFERS = 4, D3D12_HEAP_FLAG_ALLOW_DISPLAY = 8,
    D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS = 0xc0, D3D12_HEAP_FLAG_ALLOW_WRITE_WATCH = 0x200,
    D3D12_HEAP_FLAG_ALLOW_SHADER_ATOMICS = 0x400, D3D12_HEAP_FLAG_CREATE_NOT_RESIDENT = 0x800,
    D3D12_HEAP_FLAG_CREATE_NOT_ZEROED = 0x1000,
    D3D12_TILE_RANGE_FLAG_NONE = 0, D3D12_TILE_RANGE_FLAG_NULL = 1,
    D3D12_TILE_RANGE_FLAG_SKIP = 2, D3D12_TILE_RANGE_FLAG_REUSE_SINGLE_TILE = 4,
    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT = 1, VK_BUFFER_USAGE_TRANSFER_DST_BIT = 2,
    VK_BUFFER_CREATE_SPARSE_BINDING_BIT = 1,
    VKD3D_CONFIG_FLAG_DEBUG_UTILS = 1, VKD3D_CONFIG_FLAG_SKIP_NULL_SPARSE_TILES = 2
};
#define VKD3D_VA_BLOCK_SIZE (2ull << 20)
#define align(x, a) (((x) + (a) - 1) & ~((a) - 1))
#define FAILED(hr) ((hr) < 0)
#define SUCCEEDED(hr) ((hr) >= 0)
#define INFO(...) ((void)0)
#define ERR(...) ((void)0)
#define VK_CALL(x) (x)
#define vkd3d_config_flags 0
#define vkd3d_convert_to_vk_prio(x) 0.f
#define vkd3d_set_vk_object_name(...) ((void)0)
#include "types.inc"

struct vkd3d_memory_info { uint32_t sparse_heap_type_mask; };
struct d3d12_device {
    struct { struct { struct { bool sparseBinding; } features; } features2; } device_info;
    struct { struct { unsigned ResourceHeapTier; } options; } d3d12_caps;
    struct { bool amdgpu_broken_null_tile_mapping; } workarounds;
    struct vkd3d_memory_info memory_info;
    uint32_t vk_device;
};
struct vkd3d_memory_allocation {
    struct { uint32_t vk_memory_type, vk_memory; } device_allocation;
    struct { struct { unsigned index; } cookie; } resource;
    VkBufferUsageFlags2KHR explicit_global_buffer_usage;
    D3D12_HEAP_TYPE heap_type;
    bool chunk;
};
struct vkd3d_memory_chunk { struct vkd3d_memory_allocation allocation; };
struct vkd3d_memory_allocator {
    struct vkd3d_memory_chunk *chunks[6];
    size_t chunks_count, chunks_size;
    unsigned mutex;
};
struct d3d12_heap { D3D12_HEAP_DESC desc; struct vkd3d_memory_allocation allocation; };
struct buffer { uint32_t flags, usage; };
struct requirements { VkMemoryRequirements memoryRequirements; };

static unsigned calls, sparse_bits;
static void vkGetDeviceBufferMemoryRequirements(uint32_t dev, struct buffer **info, struct requirements *out)
{
    (void)dev;
    assert((*info)->flags == VK_BUFFER_CREATE_SPARSE_BINDING_BIT && (*info)->usage == VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    ++calls;
    out->memoryRequirements.memoryTypeBits = sparse_bits;
}

static uint32_t probe(struct d3d12_device *device, uint32_t buffer_type_mask)
{
    struct vkd3d_memory_info *info = &device->memory_info;
    struct buffer buffer_info = {0}, *buffer_requirement_info = &buffer_info;
    struct requirements memory_requirements = {0};
#include "probe.inc"
    return info->sparse_heap_type_mask;
}

static struct vkd3d_allocate_heap_memory_info explicit_info(struct d3d12_device *device,
        struct d3d12_heap *heap, void *host_address)
{
    struct vkd3d_allocate_heap_memory_info alloc_info;
#include "explicit.inc"
    return alloc_info;
}

static bool valid_ranges(struct d3d12_device *device, struct d3d12_heap *memory_heap,
        const unsigned *range_flags, unsigned count)
{
    struct { struct d3d12_device *device; } queue = {device}, *command_queue = &queue;
    const unsigned *range_tile_counts = NULL, *heap_range_offsets = NULL;
    unsigned range_flag = D3D12_TILE_RANGE_FLAG_NONE, range_tile = 0, range_size = 0, range_offset = 0;
    for (unsigned range_idx = 0; range_idx < count; range_idx++) {
#include "ranges.inc"
    }
    (void)range_size;
    (void)range_offset;
    return true;
fail:
    return false;
}

/* Types 0/1 use the device heap, 2/3 the host heap. Only 1 and 3 can be
 * remapped into a sparse range. */
#define pthread_mutex_lock(p) do { assert(!*(p)); *(p) = 1; } while (0)
#define pthread_mutex_unlock(p) do { assert(*(p)); *(p) = 0; } while (0)
#define vkd3d_normalize_heap_type(props) ((props)->Type)
#define vkd3d_array_reserve(ptr, capacity, count, size) ((count) <= 6)
#define vkd3d_select_memory_flags(dev, props, dst) (*(dst) = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, S_OK)
#define vkd3d_find_memory_types_with_flags(dev, flags) ((flags) ? 3u : 15u)
static unsigned attempts, succeed_at, masks[4], deferrals, requested_mask;
static uint64_t sizes[4];
static struct vkd3d_memory_chunk created;

/* No EXT_memory_budget in this device. The separate chunk_fit fixture
 * exercises the real sizing policy with measured heap usage. */
static VkDeviceSize vkd3d_pc5_chunk_size(struct d3d12_device *device, uint32_t mask,
        VkDeviceSize minimum, VkDeviceSize preferred)
{
    assert(device && mask && minimum && minimum <= preferred);
    return preferred;
}

static HRESULT vkd3d_memory_chunk_create(struct d3d12_device *device, struct vkd3d_memory_allocator *allocator,
        const struct vkd3d_allocate_memory_info *info, struct vkd3d_memory_chunk **out)
{
    (void)device;
    assert(allocator->mutex && attempts < 4 && (info->flags & VKD3D_ALLOCATION_FLAG_NO_FALLBACK));
    masks[attempts] = info->memory_requirements.memoryTypeBits;
    sizes[attempts] = info->memory_requirements.size;
    if (++attempts != succeed_at) return E_OUTOFMEMORY;
    assert(masks[attempts - 1] == 8);
    created.allocation.device_allocation.vk_memory_type = 3;
    created.allocation.device_allocation.vk_memory = 123;
    created.allocation.heap_type = info->heap_properties.Type;
    created.allocation.explicit_global_buffer_usage = info->explicit_global_buffer_usage;
    *out = &created;
    return S_OK;
}

static HRESULT vkd3d_memory_chunk_allocate_range(struct vkd3d_memory_chunk *chunk,
        const VkMemoryRequirements *req, struct vkd3d_memory_allocation *out)
{
    assert(req->memoryTypeBits & (1u << chunk->allocation.device_allocation.vk_memory_type));
    *out = chunk->allocation;
    out->chunk = true;
    return S_OK;
}

#include "chunk.inc"

static HRESULT vkd3d_allocate_memory(struct d3d12_device *device, struct vkd3d_memory_allocator *allocator,
        const struct vkd3d_allocate_memory_info *info, struct vkd3d_memory_allocation *out)
{
    requested_mask = info->memory_requirements.memoryTypeBits;
    if (vkd3d_memory_info_allow_suballocate(device, info))
        return vkd3d_suballocate_memory(device, allocator, info, out);
    return E_OUTOFMEMORY;
}

#define vkd3d_heap_allocation_accept_deferred_resource_placements(...) (++deferrals, true)
#include "heap.inc"

int main(void)
{
    struct d3d12_device device = {0};
    struct d3d12_heap heap = {0};
    struct vkd3d_memory_allocator pool = {0};
    struct vkd3d_memory_chunk mixed = {0};
    struct vkd3d_memory_allocation out = {0};
    struct vkd3d_allocate_heap_memory_info info;
    device.d3d12_caps.options.ResourceHeapTier = D3D12_RESOURCE_HEAP_TIER_2;
    sparse_bits = 10;
    assert(!probe(&device, 15) && !calls);
    device.device_info.features2.features.sparseBinding = true;
    assert(!probe(&device, 10) && calls == 1);
    assert(!probe(&device, 5) && calls == 2);
    sparse_bits |= 16;
    assert(probe(&device, 15) == 10 && calls == 3);

    heap.desc.Properties.Type = D3D12_HEAP_TYPE_UPLOAD;
    heap.desc.SizeInBytes = heap.desc.Alignment = 65536;
    assert(explicit_info(&device, &heap, NULL).sparse_type_mask == 10);
    assert(!explicit_info(&device, &heap, &heap).sparse_type_mask);
    heap.desc.Flags = D3D12_HEAP_FLAG_ALLOW_WRITE_WATCH;
    assert(!explicit_info(&device, &heap, NULL).sparse_type_mask);
    heap.desc.Flags = D3D12_HEAP_FLAG_DENY_BUFFERS;
    info = explicit_info(&device, &heap, NULL);
    assert(!info.sparse_type_mask);
    assert(vkd3d_allocate_heap_memory(&device, &pool, &info, &out) == S_OK && !out.device_allocation.vk_memory);

    /* A device-local mixed chunk of the correct usage already exists.
     * Ordinary and reduced sizes fail, then the host-only retry succeeds. */
    heap.desc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    info = explicit_info(&device, &heap, NULL);
    assert(info.sparse_type_mask == 10 && (info.extra_allocation_flags & VKD3D_ALLOCATION_FLAG_ALLOW_IMAGE_SUBALLOCATION));
    mixed.allocation.device_allocation.vk_memory = 88;
    mixed.allocation.heap_type = D3D12_HEAP_TYPE_DEFAULT;
    mixed.allocation.explicit_global_buffer_usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    pool.chunks[pool.chunks_count++] = &mixed;
    succeed_at = 4;
    assert(vkd3d_allocate_heap_memory(&device, &pool, &info, &out) == S_OK && !pool.mutex);
    assert(requested_mask == 10 && attempts == 4 && out.device_allocation.vk_memory == 123);
    assert(masks[0] == 2 && masks[1] == 2 && masks[2] == 8 && masks[3] == 8);
    assert(sizes[0] == (16u << 20) && sizes[1] == (2u << 20) && sizes[2] == sizes[0] && sizes[3] == sizes[1]);

    /* A compatible chunk can be reused. Other uses can still use mixed chunks. */
    created.allocation.device_allocation.vk_memory_type = 1;
    assert(vkd3d_allocate_heap_memory(&device, &pool, &info, &out) == S_OK);
    assert(out.device_allocation.vk_memory == 123 && attempts == 4);
    info.sparse_type_mask = 0;
    assert(vkd3d_allocate_heap_memory(&device, &pool, &info, &out) == S_OK);
    assert(out.device_allocation.vk_memory == 88 && requested_mask == ~0u);

    /* No empty success for sparse-capable heaps at either size. */
    pool.chunks_count = 1;
    attempts = succeed_at = 0;
    info = explicit_info(&device, &heap, NULL);
    assert(vkd3d_allocate_heap_memory(&device, &pool, &info, &out) == E_OUTOFMEMORY);
    assert(!pool.mutex && attempts == 4 && !deferrals);
    info.heap_desc.SizeInBytes = 16u << 20;
    assert(vkd3d_allocate_heap_memory(&device, &pool, &info, &out) == E_OUTOFMEMORY);
    assert(requested_mask == 10 && !deferrals);
    info.sparse_type_mask = 0;
    assert(vkd3d_allocate_heap_memory(&device, &pool, &info, &out) == S_OK && deferrals == 1);

    const unsigned ranges[] = {D3D12_TILE_RANGE_FLAG_NULL, D3D12_TILE_RANGE_FLAG_SKIP,
                               D3D12_TILE_RANGE_FLAG_REUSE_SINGLE_TILE, D3D12_TILE_RANGE_FLAG_NONE};
    assert(valid_ranges(&device, NULL, ranges, 2));
    assert(!valid_ranges(&device, NULL, ranges, 3));
    assert(!valid_ranges(&device, &heap, NULL, 1));
    heap.allocation = mixed.allocation;
    assert(valid_ranges(&device, &heap, ranges, 4));
    assert(valid_ranges(&device, &heap, NULL, 1));
    puts("VKD3D sparse heap types: explicit, CPU, chunk reuse, reduced size, fallback, deferral and tile ranges passed");
    return 0;
}
