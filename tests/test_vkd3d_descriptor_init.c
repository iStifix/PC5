/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int32_t HRESULT, VkResult;
typedef uint32_t VkMemoryPropertyFlags, VkBufferUsageFlags2KHR;
typedef uint64_t VkDeviceSize;
typedef struct { unsigned Type, NumDescriptors, Flags; } D3D12_DESCRIPTOR_HEAP_DESC;
enum {
    S_OK = 0, E_OUTOFMEMORY = -2, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV = 0,
    D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER = 1, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE = 1,
    VKD3D_MAX_BINDLESS_DESCRIPTOR_SETS = 4, VKD3D_DESCRIPTOR_DEBUG_NUM_PAD_DESCRIPTORS = 8,
    VKD3D_BINDLESS_MUTABLE_EMBEDDED_PACKED_METADATA = 1, VK_DESCRIPTOR_TYPE_MUTABLE_EXT = 2,
    VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER,
    VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT = 1, VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT = 2,
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT = 4, VK_BUFFER_USAGE_PUSH_DESCRIPTORS_DESCRIPTOR_BUFFER_BIT_EXT = 8,
    VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT = 16, VK_NULL_HANDLE = 0,
};
struct vkd3d_bindless_set_info {
    unsigned heap_type, host_mapping_offset, host_mapping_descriptor_size, vk_descriptor_type;
};
struct vkd3d_vk_device_procs {
    void (*vkDestroyBuffer)(unsigned, unsigned, const void *);
    int (*vkMapMemory)(unsigned, unsigned, unsigned, uint64_t, unsigned, void **);
};
struct d3d12_device {
    struct vkd3d_vk_device_procs vk_procs;
    unsigned vk_device;
    struct {
        unsigned flags, set_count, descriptor_buffer_packed_raw_buffer_offset;
        struct vkd3d_bindless_set_info set_info[4];
    } bindless_state;
    struct {
        struct { unsigned descriptorBufferOffsetAlignment, bufferlessPushDescriptors; } descriptor_buffer_properties;
        struct { struct { struct { unsigned nonCoherentAtomSize; } limits; } properties; } properties2;
    } device_info;
    struct { unsigned descriptor_heap_memory_properties; } memory_info;
};
struct allocation { unsigned vk_memory; uint64_t size; };
struct d3d12_descriptor_heap {
    struct d3d12_device *device;
    D3D12_DESCRIPTOR_HEAP_DESC desc;
    struct {
        uint64_t offsets[4], va;
        unsigned vk_buffer;
        struct allocation device_allocation;
        uint8_t *host_allocation;
    } descriptor_buffer;
};
#include <limits.h>
#define FAILED(hr) ((hr) < 0)
#define VK_CALL(expr) vk_procs->expr
#define VK_WHOLE_SIZE UINT64_MAX
#define max(a,b) ((a) > (b) ? (a) : (b))
#define align64(v,a) (((v) + (a) - 1) / (a) * (a))
#define d3d12_descriptor_heap_require_padding_descriptors(d) false
#define d3d12_device_use_embedded_mutable_descriptors(d) true
#define vkd3d_bindless_state_get_null_descriptor_payload(s,t) pattern
#define vkd3d_log2i_ceil(v) 0
#define vkd3d_get_buffer_device_address(d,b) 4096
#define vkd3d_atomic_uint32_load_explicit(p,o) __atomic_load_n(p,__ATOMIC_RELAXED)
#define vkd3d_atomic_uint32_increment(p,o) __atomic_add_fetch(p,1,__ATOMIC_RELAXED)
#define hresult_from_vk_result(vr) (vr)
#define ERR(...) ((void)0)
static uint8_t pattern[160];
static char line[320];
static unsigned logs, clocks, destroyed, freed, failure;
static uint64_t allocated;
static uint64_t vkd3d_get_current_time_ns(void) { return ++clocks * 7000ull; }
#define INFO(...) do { ++logs; snprintf(line, sizeof(line), __VA_ARGS__); } while (0)
static int vkd3d_create_buffer_explicit_usage(struct d3d12_device *d, unsigned usage,
        uint64_t bytes, const char *name, unsigned *buffer)
{
    assert(d && !strcmp(name, "descriptor-buffer") && (usage == 15 || usage == 17));
    allocated = bytes;
    *buffer = 17;
    return failure == 1 ? -1 : 0;
}
static int vkd3d_allocate_internal_buffer_memory(struct d3d12_device *d, unsigned buffer,
        unsigned flags, struct allocation *a)
{
    assert(d && buffer == 17 && flags == 7);
    a->vk_memory = 25;
    a->size = failure == 2 ? 0 : allocated;
    if (failure == 5) return E_OUTOFMEMORY; /* bind after successful allocation */
    return failure == 2 ? E_OUTOFMEMORY : 0;
}
static void vkd3d_free_device_memory(struct d3d12_device *d, struct allocation *a)
{
    assert(d && a->vk_memory == 25);
    ++freed;
}
static void destroy(unsigned d, unsigned buffer, const void *unused)
{
    assert(d == 9 && buffer == 17 && !unused);
    ++destroyed;
}
static uint8_t *arena(size_t bytes)
{
    uint8_t *p = malloc(bytes + 1);
    assert(p);
    memset(p, 0xaa, bytes + 1);
    return p;
}
static int map(unsigned d, unsigned memory, unsigned offset, uint64_t bytes, unsigned flags, void **ptr)
{
    assert(d == 9 && memory == 25 && !offset && bytes == VK_WHOLE_SIZE && !flags);
    if (failure == 3) return -3;
    *ptr = arena(allocated);
    return 0;
}
static void *vkd3d_malloc_aligned(size_t bytes, size_t alignment)
{
    assert(alignment == 64);
    return failure == 4 ? NULL : arena(bytes);
}

#include "descriptor.inc"

int main(void)
{
    struct d3d12_device dev = {
        .vk_device = 9, .vk_procs = {destroy, map},
        .memory_info.descriptor_heap_memory_properties = 7,
        .device_info.descriptor_buffer_properties.descriptorBufferOffsetAlignment = 4,
        .device_info.properties2.properties.limits.nonCoherentAtomSize = 64,
        .bindless_state = {1, 2, 16, {{0, 64, 64, 2}, {0, 0, 32, 2}}},
    };
    struct d3d12_descriptor_heap heap = {.device = &dev, .desc = {0, 262144, 1}};
    uint8_t out[16384], expected[16384], *data;
    for (unsigned i = 0; i < sizeof(pattern); ++i) pattern[i] = (uint8_t)(i * 7 + 11);
    for (unsigned stride = 1; stride <= 144; ++stride)
        for (unsigned n = 0; n <= 65; n += n < 3 ? 1 : 2) {
            unsigned offset = 1 + n % 16;
            memset(out, 0x55, sizeof(out));
            memset(expected, 0x55, sizeof(expected));
            for (unsigned j = 0; j < n; ++j) memcpy(expected + offset + j * stride, pattern + 3, stride);
            vkd3d_pc5_fill_descriptors(out + offset, pattern + 3, stride, n);
            assert(!memcmp(out, expected, sizeof(out)));
        }
    assert(!d3d12_descriptor_heap_create_descriptor_buffer(&heap));
    data = heap.descriptor_buffer.host_allocation;
    assert(allocated == 16777344 && logs == 1 && clocks == 2);
    assert(strstr(line, "class=0 flags=0x1 count=262144 padded=262145 sets=2 stride=64 offset=64"));
    assert(strstr(line, "bytes=16777344 stage=fill status=0 init_us=7"));
    assert(strstr(line, "live_bytes=16777344"));
    for (unsigned i = 0; i < 64; ++i) assert(data[i] == 0xaa);
    for (unsigned i = 0; i < 262145; ++i) assert(!memcmp(data + 64 + i * 64, pattern, 64));
    assert(data[allocated] == 0xaa);
    free(data);
    vkd3d_pc5_release_descriptor_buffer(&heap, true);
    assert(!vkd3d_pc5_descriptor_live && destroyed == 1 && freed == 1);
    vkd3d_pc5_release_descriptor_buffer(&heap, true);
    assert(destroyed == 1 && freed == 1);
    dev.bindless_state.set_count = 1;
    dev.bindless_state.set_info[0].heap_type = heap.desc.Type = 1;
    dev.bindless_state.set_info[0].vk_descriptor_type = VK_DESCRIPTOR_TYPE_SAMPLER;
    heap.desc.NumDescriptors = 3;
    assert(!d3d12_descriptor_heap_create_descriptor_buffer(&heap) && logs == 1 && clocks == 2);
    data = heap.descriptor_buffer.host_allocation;
    for (size_t i = 0; i <= allocated; ++i) assert(data[i] == 0xaa);
    free(data);
    vkd3d_pc5_release_descriptor_buffer(&heap, true);
    assert(!vkd3d_pc5_descriptor_live && destroyed == 2 && freed == 2);
    for (unsigned i = 0; i < 50; ++i)
        vkd3d_pc5_descriptor_report(&heap.desc, 3, 16777344, 1, 64, 64, 0, "fill", 1);
    assert(logs == 32 && !vkd3d_pc5_descriptor_begin(16777344));
    for (failure = 1; failure <= 4; ++failure) {
        const char *stages[] = {"", "stage=create", "stage=allocate", "stage=map", "stage=host"};
        heap.desc.Flags = failure == 4 ? 0 : 1;
        assert(d3d12_descriptor_heap_create_descriptor_buffer(&heap) == (failure == 4 ? -2 : -(int)failure));
        assert(logs == 32 + failure && strstr(line, stages[failure]) && strstr(line, "init_us=0"));
        assert(!heap.descriptor_buffer.vk_buffer && !heap.descriptor_buffer.device_allocation.vk_memory);
        assert(!heap.descriptor_buffer.host_allocation && !vkd3d_pc5_descriptor_live);
        vkd3d_pc5_release_descriptor_buffer(&heap, true);
    }
    assert(destroyed == 4 && freed == 3);
    heap.desc.Flags = 1;
    assert(d3d12_descriptor_heap_create_descriptor_buffer(&heap) == E_OUTOFMEMORY);
    vkd3d_pc5_release_descriptor_buffer(&heap, true);
    assert(destroyed == 5 && freed == 4 && !vkd3d_pc5_descriptor_live);
    for (unsigned i = 0; i < 50; ++i)
        vkd3d_pc5_descriptor_report(&heap.desc, 3, 256, 1, 64, 64, E_OUTOFMEMORY, "host", 0);
    assert(logs == 64);
    puts("VKD3D descriptor initialization passed exact bytes, aliases, 16 MiB + 128, cleanup and log quotas");
    return 0;
}
