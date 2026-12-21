/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
typedef uint64_t VkDeviceSize, VkDeviceMemory;
typedef struct VkBaseInStructure { unsigned sType; const struct VkBaseInStructure *pNext; } VkBaseInStructure;
enum { VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT = 1, VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
       VKD3D_RESOURCE_PC5_ACCOUNTED = 2048, VKD3D_RESOURCE_LINEAR_STAGING_COPY = 16, VKD3D_RESOURCE_PLACED = 2 };
#include "stats.inc"
struct vkd3d_memory_info { struct vkd3d_pc5_memory_stats pc5; uint32_t sparse_heap_type_mask; };
struct vkd3d_memory_chunk {
    struct { struct vkd3d_device_memory_allocation device_allocation; } allocation;
    uint64_t pc5_slice_bytes;
};
struct vkd3d_memory_allocator { pthread_mutex_t mutex; size_t chunks_count; struct vkd3d_memory_chunk *chunks[2]; };
struct d3d12_device { struct vkd3d_memory_info memory_info; struct vkd3d_memory_allocator memory_allocator; };
struct d3d12_resource {
    struct d3d12_device *device;
    unsigned flags, texture;
    struct { struct { uint64_t size; } resource; } mem, private_mem;
};
#define d3d12_resource_is_texture(r) ((r)->texture)
static uint64_t now = 1;
static uint64_t vkd3d_get_current_time_ns(void) { return now; }
static char line[3][512];
static unsigned logs;
#define INFO(...) do { int n = snprintf(line[logs++ % 3], 512, __VA_ARGS__); assert(n > 0 && n < 512); } while (0)
#include "account.inc"
static struct d3d12_device d = {.memory_info.sparse_heap_type_mask = 0x252,
        .memory_allocator.mutex = PTHREAD_MUTEX_INITIALIZER};
static void *churn(void *arg)
{
    struct vkd3d_device_memory_allocation a = {.vk_memory_type = (uintptr_t)arg, .size = 16384};
    for (unsigned i = 0; i < 50000; ++i) {
        vkd3d_pc5_charge(&d.memory_info, &a, true);
        vkd3d_pc5_charge(&d.memory_info, &a, false);
    }
    return NULL;
}
int main(void)
{
    const uint64_t mib = 1ull << 20;
    struct vkd3d_pc5_memory_stats *stats = &d.memory_info.pc5;
    struct vkd3d_memory_chunk chunk = {.pc5_slice_bytes = 127};
    struct vkd3d_device_memory_allocation a = {.size = 64 * mib, .vk_memory_type = 1};
    VkBaseInStructure host = {1, NULL}, flags = {55, &host};
    pthread_t threads[4];
    const unsigned sizes[] = {1,2,8,16,32,48,64,17,128};
    for (unsigned i = 0; i < 9; ++i) assert(vkd3d_pc5_size_bin(sizes[i]*mib) == i);
    assert(vkd3d_pc5_size_bin(64*mib+128) == 7 && vkd3d_pc5_size_bin(128*mib-1) == 7);
    assert(!vkd3d_pc5_import(NULL) && vkd3d_pc5_import(&flags));
    chunk.allocation.device_allocation.size = 32 * mib;
    d.memory_allocator.chunks[0] = &chunk;
    d.memory_allocator.chunks_count = 1;
    vkd3d_pc5_charge(&d.memory_info, &a, true);
    a.vk_memory_type = 0;
    vkd3d_pc5_charge(&d.memory_info, &a, true);
    a.pc5_import = 1;
    vkd3d_pc5_charge(&d.memory_info, &a, true);
    assert(stats->allocated == 128*mib && stats->imports == 64*mib);
    assert(stats->sizes[0][6] == 64*mib && stats->sizes[1][6] == 64*mib);
    struct d3d12_resource r = {.device = &d, .texture = 1, .mem.resource.size = 117,
            .private_mem.resource.size = 120, .flags = VKD3D_RESOURCE_LINEAR_STAGING_COPY};
    vkd3d_pc5_resource_use(&r, false);
    vkd3d_pc5_resource_use(&r, true);
    assert(stats->staged == 117 && stats->mirror == 120 && !stats->images);
    vkd3d_pc5_memory_report(&d, false);
    assert(logs == 3 && strstr(line[0], "bytes=134217728 chunks=33554432 slices=127 pool_valid=1"));
    assert(strstr(line[0], "staged=117 mirror=120 placed_mirror=0 imports=67108864"));
    assert(strstr(line[1], "sparse=0") && strstr(line[2], "sparse=1") && strstr(line[2], "s64=67108864"));
    vkd3d_pc5_memory_report(&d, false);
    assert(logs == 3);
    vkd3d_pc5_resource_use(&r, false);
    r.flags |= VKD3D_RESOURCE_PLACED;
    vkd3d_pc5_resource_use(&r, true);
    assert(!stats->staged && !stats->mirror && stats->placed_mirror == 120);
    vkd3d_pc5_resource_use(&r, false);
    vkd3d_pc5_resource_use(&r, false);
    assert(!stats->placed_mirror);
    for (unsigned i = 0; i < 2; ++i) {
        r.flags = 0;
        r.texture = i;
        vkd3d_pc5_resource_use(&r, true);
        assert((i ? stats->images : stats->buffers) == 117);
        vkd3d_pc5_resource_use(&r, false);
    }
    vkd3d_pc5_charge(&d.memory_info, &a, false);
    a.pc5_import = 0;
    vkd3d_pc5_charge(&d.memory_info, &a, false);
    a.vk_memory_type = 1;
    vkd3d_pc5_charge(&d.memory_info, &a, false);
    for (uintptr_t i = 0; i < 4; ++i) assert(!pthread_create(&threads[i], NULL, churn, (void *)i));
    for (unsigned i = 0; i < 4; ++i) assert(!pthread_join(threads[i], NULL));
    assert(!stats->imports && stats->allocated == stats->freed && stats->freed == 128*mib + UINT64_C(200000)*16384);
    assert(!pthread_mutex_lock(&d.memory_allocator.mutex));
    for (unsigned i = 0; i < 20; ++i) vkd3d_pc5_memory_report(&d, true);
    assert(logs == 51 && strstr(line[0], "bytes=0 chunks=0 slices=0 pool_valid=0") && strstr(line[0], "balanced=1"));
    assert(!pthread_mutex_unlock(&d.memory_allocator.mutex));
    puts("VKD3D memory accounting passed sparse types, aliases, staging mirrors, contention and 200000 lifetimes");
}
