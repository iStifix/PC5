#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check VKD3D scratch age, pressure, transfer, contention and retry decisions."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    src = Path(sys.argv[1]) / "libs/vkd3d"
    mem = (src / "memory.c").read_text()
    header = (src / "vkd3d_private.h").read_text()
    device = (src / "device.c").read_text()
    start = header.index("#define VKD3D_PC5_SCRATCH_KEEP ")
    changed = header[start:header.index("\n}", start) + 2]
    start = header.index("static inline bool is_cpu_accessible_heap(")
    access = header[start:header.index("\n}", start) + 2]
    start = mem.index("        tmp_info = *info;", mem.index("HRESULT vkd3d_allocate_memory("))
    strip = mem[start:mem.index("        info = &tmp_info;", start)]
    start = mem.index("static __attribute__((noinline)) VkDeviceSize vkd3d_pc5_trim_idle_scratch(")
    trim = mem[start:mem.index("static bool vkd3d_is_imported_allocation(", start)]
    start = mem.index("if (memory_requirements.size >= VKD3D_VA_BLOCK_SIZE &&")
    pressure = mem[start:mem.index(";", start) + 1]
    assert mem.rindex("else if (info->flags & VKD3D_ALLOCATION_FLAG_NO_FALLBACK)", 0, start)
    assert mem.index("hr = vkd3d_allocate_device_memory(", start) < mem.index("/* budget_lock", start)
    get = device.index("            *scratch = *candidate;")
    take = device[get:device.index("            pthread_mutex_unlock(", get)]
    ret = device.index("        pool->scratch_buffers[pool->scratch_buffer_count++] = *scratch;")
    put = device[ret:device.index("        if (pool->scratch_buffer_count > pool->high_water_mark)", ret)]
    start = mem.index("if (hr == E_OUTOFMEMORY &&", mem.index("/* budget_lock", start))
    oversize = mem.index('ERR("Allocation size %')
    assert "if (rebar_budget && respect_budget)\n                pthread_mutex_unlock(&memory_info->budget_lock);" in mem[oversize-180:oversize]
    retry = mem[start:mem.index(";", start) + 1]
    program = (FIXTURE.replace("@CHANGED@", changed).replace("@TRIM@", trim).replace("@RETRY@", retry)
               .replace("@ACCESS@", access).replace("@STRIP@", strip)
               .replace("@PRESSURE@", pressure).replace("@TAKE@", take).replace("@PUT@", put))
    with tempfile.TemporaryDirectory(prefix="pc5-vkd3d-scratch-") as folder:
        exe = Path(folder) / "test"
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        for variant in ([], ["-D_WIN32"]):
            subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            *flags, *variant, "-UNDEBUG", "-x", "c", "-", "-o", exe],
                           input=program, text=True, check=True)
            subprocess.run([exe], check=True, timeout=10)


FIXTURE = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <inttypes.h>
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define MIB (UINT64_C(1) << 20)
#define VKD3D_VA_BLOCK_SIZE (2 * MIB)
#define VKD3D_SCRATCH_BUFFER_SIZE_DEFAULT MIB
#define VKD3D_PC5_LARGE_BYTES (128ull << 20)
#define VKD3D_SCRATCH_POOL_KIND_COUNT 3
#define VKD3D_ALLOCATION_FLAG_INTERNAL_SCRATCH 64
#define VKD3D_ALLOCATION_FLAG_GLOBAL_BUFFER 1
#define VKD3D_ALLOCATION_FLAG_DEDICATED 32
#define VKD3D_ALLOCATION_FLAG_ALLOW_IMAGE_SUBALLOCATION 128
#define VKD3D_MEMORY_IMAGE_HEAP_SUBALLOCATE_THRESHOLD (8 * MIB)
#define VK_NULL_HANDLE 0
#define E_OUTOFMEMORY (-1)
#define max(a,b) ((a) > (b) ? (a) : (b))
#define vkd3d_atomic_uint32_load_explicit(p,o) __atomic_load_n(p, __ATOMIC_RELAXED)
#define vkd3d_atomic_uint32_store_explicit(p,v,o) __atomic_store_n(p, v, __ATOMIC_RELAXED)
#define vkd3d_atomic_uint32_increment(p,o) __atomic_add_fetch(p, 1, __ATOMIC_RELAXED)
enum { VKD3D_ALLOCATION_FLAG_NO_FALLBACK = 16, VKD3D_ALLOCATION_FLAG_ALLOW_WRITE_WATCH = 8,
       D3D12_HEAP_FLAG_SHARED = 1, D3D12_HEAP_FLAG_SHARED_CROSS_ADAPTER = 0x20, D3D12_HEAP_FLAG_ALLOW_WRITE_WATCH = 0x200,
       D3D12_HEAP_FLAG_CREATE_NOT_ZEROED = 0x1000, D3D12_HEAP_FLAG_DENY_BUFFERS = 4,
       D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES = 0x44, D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES = 0x84,
       D3D12_HEAP_TYPE_DEFAULT = 1, D3D12_HEAP_TYPE_CUSTOM = 4,
       D3D12_CPU_PAGE_PROPERTY_WRITE_COMBINE = 2, D3D12_CPU_PAGE_PROPERTY_WRITE_BACK = 3,
       VKD3D_CONFIG_FLAG_LOG_MEMORY_BUDGET = 1, VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO = 5,
       VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2 = 2,
       VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT = 3 };
typedef uint64_t VkDeviceSize;
typedef struct VkBaseInStructure { unsigned sType; const struct VkBaseInStructure *pNext; } VkBaseInStructure;
typedef struct { unsigned sType; const VkBaseInStructure *pNext; uint64_t image, buffer; } VkMemoryDedicatedAllocateInfo;
typedef struct { unsigned sType; VkDeviceSize heapBudget[2], heapUsage[2]; } VkPhysicalDeviceMemoryBudgetPropertiesEXT;
typedef struct {
    unsigned sType;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT *pNext;
    struct {
        unsigned memoryTypeCount, memoryHeapCount;
        struct { unsigned heapIndex; } memoryTypes[3];
        struct { VkDeviceSize size; } memoryHeaps[2];
    } memoryProperties;
} VkPhysicalDeviceMemoryProperties2;
typedef unsigned D3D12_HEAP_FLAGS;
typedef struct { unsigned Type, CPUPageProperty; } D3D12_HEAP_PROPERTIES;
struct vkd3d_allocate_memory_info {
    unsigned flags, heap_flags;
    void *host_ptr;
    const void *pNext;
    D3D12_HEAP_PROPERTIES heap_properties;
    struct { unsigned memoryTypeBits; } memory_requirements;
    uint64_t explicit_global_buffer_usage;
};
@ACCESS@
static const unsigned external_flags[] = {
    D3D12_HEAP_FLAG_SHARED, D3D12_HEAP_FLAG_SHARED_CROSS_ADAPTER, D3D12_HEAP_FLAG_ALLOW_WRITE_WATCH
};
struct vkd3d_vk_device_procs { int dummy; };
struct vkd3d_memory_allocation {
    struct { unsigned vk_memory, size, vk_memory_type; } device_allocation;
    unsigned flags, chunk, clear_semaphore_value;
    struct { int view_map; } resource;
};
struct vkd3d_scratch_buffer { struct vkd3d_memory_allocation allocation; unsigned offset; };
struct d3d12_device_scratch_pool {
    struct vkd3d_scratch_buffer scratch_buffers[128];
    size_t scratch_buffer_count;
    unsigned pc5_idle_prefix;
};
struct d3d12_device {
    struct { unsigned lock; } mutex;
    struct d3d12_device_scratch_pool scratch_pools[3];
    int memory_allocator;
    uint64_t pc5_scratch_next_ns;
    uint32_t pc5_scratch_mask;
    struct vkd3d_vk_device_procs vk_procs;
    struct { int EXT_memory_budget; } vk_info;
    struct { uint32_t rebar_budget_mask; } memory_info;
    unsigned address_binding_tracker;
    struct d3d12_device *vk_physical_device;
};
@CHANGED@
static unsigned locks, retries, freed, reported, next_id, replenish;
static unsigned seen[512];
static int acquire(unsigned *lock) {
    ++locks;
    if (*lock) return 0;
    return *lock = 1;
}
#define TryAcquireSRWLockExclusive(p) acquire(p)
#define pthread_mutex_trylock(m) (!acquire(&(m)->lock))
#define pthread_mutex_unlock(m) do { assert((m)->lock); (m)->lock = 0; } while (0)
#define vkd3d_allocate_device_memory(...) (++retries, 0)
static void vkd3d_pc5_large_memory(const char *kind, VkDeviceSize size, int m, int t, int f, int s) {
    assert(!strcmp(kind, "scratch_return") && !m && !t && !f && !s);
    reported += size;
}
static void push(struct d3d12_device *device, unsigned kind) {
    struct d3d12_device_scratch_pool *pool = &device->scratch_pools[kind];
    struct vkd3d_scratch_buffer item = {.allocation = {.device_allocation = {++next_id, 1u << 20, 0}, .flags = 64}};
    struct vkd3d_scratch_buffer *scratch = &item;
    assert(pool->scratch_buffer_count < 128);
    @PUT@
}
static void take(struct d3d12_device *device, unsigned kind, size_t i) {
    struct d3d12_device_scratch_pool *pool = &device->scratch_pools[kind];
    assert(i && i <= pool->scratch_buffer_count);
    struct vkd3d_scratch_buffer *candidate = &pool->scratch_buffers[i - 1], item, *scratch = &item;
    @TAKE@
}
static void vkd3d_free_memory(struct d3d12_device *d, int *allocator, struct vkd3d_memory_allocation *a) {
    assert(!d->mutex.lock && allocator == &d->memory_allocator);
    assert(a->flags == 64 && !a->chunk && !a->clear_semaphore_value);
    assert(a->device_allocation.vk_memory && !seen[a->device_allocation.vk_memory]++);
    ++freed;
    if (replenish) push(d, 0);
}
static uint64_t now;
static unsigned queries, clocks, raced, vkd3d_config_flags, growth_reports;
static VkDeviceSize slack[2];
static uint64_t vkd3d_get_current_time_ns(void) { ++clocks; return now; }
#define vkd3d_address_binding_tracker_active(p) (*(p))
#define VK_CALL(expr) ((void)vk_procs, expr)
#define INFO(fmt, ...) do { if (0) printf(fmt, __VA_ARGS__); ++growth_reports; } while (0)
static void vkGetPhysicalDeviceMemoryProperties2(struct d3d12_device *d, VkPhysicalDeviceMemoryProperties2 *props)
{
    assert(!d->mutex.lock && props->sType == 2 && props->pNext->sType == 3);
    ++queries;
    props->memoryProperties.memoryTypeCount = 3;
    props->memoryProperties.memoryHeapCount = 2;
    props->memoryProperties.memoryTypes[2].heapIndex = 1;
    for (unsigned i = 0; i < 2; ++i) {
        props->memoryProperties.memoryHeaps[i].size = 1024 * MIB;
        props->pNext->heapBudget[i] = 512 * MIB;
        props->pNext->heapUsage[i] = 512 * MIB - slack[i];
    }
    if (raced == 1) {
        take(d, 0, 1);
        push(d, 0);
    }
    if (raced == 2) now += 100000001;
    if (raced == 3) d->mutex.lock = 1;
    if (raced == 4) ++d->pc5_scratch_next_ns;
    if (raced == 5) {
        props->pNext->heapBudget[0] = 0;
        props->pNext->heapBudget[1] = 1025 * MIB;
    }
}
@TRIM@
static void growth(struct d3d12_device *device, struct vkd3d_allocate_memory_info *info, VkDeviceSize bytes,
                   uint32_t type_mask) {
    struct { VkDeviceSize size; } memory_requirements = {bytes};
    @PRESSURE@
}
static int try_request(struct d3d12_device *device, int hr, VkDeviceSize bytes, struct vkd3d_allocate_memory_info *info) {
    struct { VkDeviceSize size; } memory_requirements = {bytes};
    @RETRY@
    return hr;
}
static int request(struct d3d12_device *device, int hr, VkDeviceSize bytes, unsigned flags, int external) {
    VkBaseInStructure ext = {6, NULL};
    struct vkd3d_allocate_memory_info info = {.flags = flags, .pNext = external ? &ext : NULL};
    return try_request(device, hr, bytes, &info);
}
static void test_private(void) {
    struct d3d12_device d = {0};
    VkBaseInStructure ext = {6, NULL};
    VkMemoryDedicatedAllocateInfo node = {5, NULL, 42, 0};
    struct vkd3d_allocate_memory_info info = {.flags = 32, .pNext = &node};
    replenish = locks = retries = next_id = freed = 0;
    memset(seen, 0, sizeof(seen));
    for (unsigned i = 0; i < 4; ++i) push(&d, 0);
    assert(!d.pc5_scratch_mask);
    assert(try_request(&d, -1, 2*MIB-1, &info) == -1);
    assert(try_request(&d, -2, 2*MIB, &info) == -2);
    assert(!try_request(&d, 0, 2*MIB, &info));
    for (unsigned f = 0; f < ARRAY_SIZE(external_flags); ++f) {
        info.heap_flags = external_flags[f];
        assert(try_request(&d, -1, 2*MIB, &info) == -1);
    }
    info.heap_flags = 0;
    info.host_ptr = &d;
    assert(try_request(&d, -1, 2*MIB, &info) == -1);
    info.host_ptr = NULL;
    node.pNext = &ext;
    assert(try_request(&d, -1, 2*MIB, &info) == -1);
    node.pNext = NULL;
    node.buffer = 1;
    assert(try_request(&d, -1, 2*MIB, &info) == -1);
    node.buffer = node.image = 0;
    assert(try_request(&d, -1, 2*MIB, &info) == -1);
    node.image = 42;
    for (unsigned f = 8; f <= 64; f *= 2) {
        if (f == 32) continue;
        info.flags = 32 | f;
        assert(try_request(&d, -1, 2*MIB, &info) == -1);
    }
    info.flags = 32;
    assert(!locks && !retries && !freed);
    d.mutex.lock = 1;
    assert(try_request(&d, -1, 2*MIB, &info) == -1 && !freed && !retries && d.mutex.lock);
    d.mutex.lock = 0;
    assert(!try_request(&d, -1, 2*MIB, &info) && freed == 4 && retries == 1);
    assert(try_request(&d, -1, 2*MIB, &info) == -1 && retries == 1);
    for (unsigned i = 0; i < 32; ++i) push(&d, 1);
    struct vkd3d_scratch_buffer *b = d.scratch_pools[1].scratch_buffers;
    b[31].allocation.resource.view_map = 1;
    b[30].allocation.device_allocation.vk_memory_type = 1;
    b[29].allocation.device_allocation.vk_memory_type = 32;
    b[28].allocation.chunk = 1;
    b[27].allocation.clear_semaphore_value = 1;
    b[26].allocation.device_allocation.size = 2*MIB;
    d.memory_info.rebar_budget_mask = 2;
    assert(!request(&d, -1, 8*MIB, 1, 0) && retries == 2 && freed == 20);
    assert(d.scratch_pools[1].scratch_buffer_count == 16 && !d.mutex.lock);
    for (unsigned i = 31; i <= 36; ++i) assert(!seen[i]);
    puts("VKD3D private OOM passed dedicated image, private buffer, ownership and one-batch retry");
}
static void test_texture_heap(void) {
    struct d3d12_device d = {0};
    struct vkd3d_allocate_memory_info original = {
        .flags = VKD3D_ALLOCATION_FLAG_GLOBAL_BUFFER | VKD3D_ALLOCATION_FLAG_ALLOW_IMAGE_SUBALLOCATION,
        .heap_flags = 0x1044, .heap_properties.Type = D3D12_HEAP_TYPE_DEFAULT,
        .memory_requirements.memoryTypeBits = 0x252, .explicit_global_buffer_usage = 2,
    };
    struct vkd3d_allocate_memory_info *info = &original, tmp_info;
    const unsigned ok[] = {0x1044, 0x44, 0x4, 0x84, 0x1004, 0x1084};
    const unsigned skip[] = {0, 1, 0x40, 0x80, 0xc0, 0xc4, 0x45, 0x64, 0x244,
                             0x144, 0x844, 0x444, 0x4c, 0x2044};
    @STRIP@
    assert(tmp_info.flags == 128 && !tmp_info.explicit_global_buffer_usage);
    info = &tmp_info;
    replenish = locks = retries = next_id = freed = 0;
    memset(seen, 0, sizeof(seen));
    push(&d, 0);
    assert(try_request(&d, -1, 8*MIB - 1, info) == -1);
    assert(try_request(&d, -2, 64*MIB, info) == -2);
    assert(!try_request(&d, 0, 64*MIB, info));
    info->memory_requirements.memoryTypeBits = 0;
    assert(try_request(&d, -1, 64*MIB, info) == -1);
    info->memory_requirements.memoryTypeBits = 0x252;
    info->explicit_global_buffer_usage = 2;
    assert(try_request(&d, -1, 64*MIB, info) == -1);
    info->explicit_global_buffer_usage = 0;
    info->heap_properties.Type = D3D12_HEAP_TYPE_CUSTOM;
    info->heap_properties.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_WRITE_BACK;
    assert(try_request(&d, -1, 64*MIB, info) == -1);
    info->heap_properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    info->host_ptr = &d;
    assert(try_request(&d, -1, 64*MIB, info) == -1);
    info->host_ptr = NULL;
    info->flags |= VKD3D_ALLOCATION_FLAG_DEDICATED;
    assert(try_request(&d, -1, 64*MIB, info) == -1);
    info->flags = VKD3D_ALLOCATION_FLAG_ALLOW_IMAGE_SUBALLOCATION;
    for (unsigned i = 0; i < ARRAY_SIZE(skip); ++i) {
        info->heap_flags = skip[i];
        assert(try_request(&d, -1, 64*MIB, info) == -1);
    }
    assert(!locks && !retries && !freed);
    for (unsigned i = 0; i < ARRAY_SIZE(ok); ++i) {
        if (i) push(&d, 0);
        info->heap_flags = ok[i];
        assert(!try_request(&d, -1, i ? 8*MIB : 64*MIB, info));
        assert(info->heap_flags == ok[i] && info->memory_requirements.memoryTypeBits == 0x252);
        assert(freed == i + 1 && retries == i + 1 && !d.mutex.lock);
    }
    assert(try_request(&d, -1, 64*MIB, info) == -1 && retries == ARRAY_SIZE(ok));
    puts("VKD3D texture heap retry passed 64 MiB 0x1044, preserved 0x252, external and forbidden combinations");
}
static void test_growth(void) {
    struct d3d12_device d = {0};
    struct vkd3d_allocate_memory_info info = {0};
    const VkDeviceSize request = 53084160;
    VkBaseInStructure dedicated = {5, NULL}, external = {6, NULL};
    d.vk_physical_device = &d;
    d.vk_info.EXT_memory_budget = 1;
    replenish = locks = retries = next_id = freed = 0;
    memset(seen, 0, sizeof(seen));
    now = 1000000000;
    growth(&d, &info, request, 7);
    for (unsigned i = 0; i < 4; ++i) push(&d, 0);
    growth(&d, &info, request, 7);
    assert(!d.pc5_scratch_mask && !queries && !clocks && !locks);
    for (unsigned i = 0; i < 28; ++i) push(&d, 0);
    assert(d.pc5_scratch_mask == 1);
    growth(&d, &info, MIB, 7);
    growth(&d, &info, request, 0);
    d.vk_info.EXT_memory_budget = 0;
    growth(&d, &info, request, 7);
    d.vk_info.EXT_memory_budget = 1;
    d.address_binding_tracker = 1;
    growth(&d, &info, request, 7);
    d.address_binding_tracker = 0;
    vkd3d_config_flags = 1;
    growth(&d, &info, request, 7);
    vkd3d_config_flags = 0;
    info.host_ptr = &d;
    growth(&d, &info, request, 7);
    info.host_ptr = NULL;
    for (unsigned i = 0; i < ARRAY_SIZE(external_flags); ++i) {
        info.heap_flags = external_flags[i];
        growth(&d, &info, request, 7);
    }
    info.heap_flags = 0;
    info.flags = 16;
    growth(&d, &info, request, 7);
    info.flags = 64;
    growth(&d, &info, request, 7);
    info.flags = 0;
    info.pNext = &external;
    growth(&d, &info, request, 7);
    info.pNext = &dedicated;
    dedicated.pNext = &external;
    growth(&d, &info, request, 7);
    dedicated.pNext = NULL;
    assert(!queries && !clocks && !locks);

    d.mutex.lock = 1;
    growth(&d, &info, request, 7);
    assert(locks == 1 && d.mutex.lock && !queries);
    d.mutex.lock = 0;
    growth(&d, &info, request, 7);
    now += 249999999;
    growth(&d, &info, request, 7);
    assert(!queries && !freed && !d.mutex.lock);
    ++now;
    slack[0] = 10 * MIB;
    slack[1] = 64 * MIB;
    growth(&d, &info, request, 7);
    assert(queries == 1 && !freed);
    slack[0] = 49 * MIB;
    now += 250000000;
    growth(&d, &info, request, 3);
    assert(queries == 2 && freed == 2 && seen[1] && seen[2] && !seen[3]);
    assert(d.scratch_pools[0].scratch_buffers[0].allocation.device_allocation.vk_memory == 3);
    assert(d.scratch_pools[0].scratch_buffer_count == 30 && growth_reports == 1);
    now += 999999999;
    growth(&d, &info, request, 3);
    assert(queries == 2 && freed == 2);
    ++now;
    slack[0] = slack[1] = 0;
    info.pNext = NULL;
    growth(&d, &info, request, 7);
    assert(freed == 18 && growth_reports == 2 && !retries && !d.mutex.lock);
    assert(d.scratch_pools[0].scratch_buffer_count == 14);
    now += 1000000000;
    for (raced = 1; raced <= 5; ++raced) {
        growth(&d, &info, request, 7);
        assert(freed == 18 && !retries);
        assert(d.mutex.lock == (raced == 3));
        d.mutex.lock = 0;
        now += 250000000;
    }
    raced = 0;
    struct vkd3d_scratch_buffer *b = d.scratch_pools[0].scratch_buffers;
    b[0].allocation.chunk = 1;
    b[1].allocation.clear_semaphore_value = 1;
    b[2].allocation.flags = 0;
    b[3].allocation.flags |= 8;
    b[4].allocation.resource.view_map = 1;
    b[5].allocation.device_allocation.vk_memory_type = 1;
    b[6].allocation.device_allocation.vk_memory_type = 32;
    b[7].allocation.device_allocation.size = 2 * MIB;
    b[8].allocation.device_allocation.vk_memory = 0;
    d.memory_info.rebar_budget_mask = 2;
    growth(&d, &info, request, 7);
    assert(freed == 19 && seen[28] && growth_reports == 3 && !retries);
    assert(d.scratch_pools[0].scratch_buffer_count == 13);
    for (unsigned i = 13; i > 4; --i) take(&d, 0, i);
    assert(!d.pc5_scratch_mask && !d.mutex.lock);
    for (unsigned i = 0; i < 8; ++i) push(&d, 2);
    assert(d.pc5_scratch_mask == 4);
    now += 1000000000;
    growth(&d, &info, request, 7);
    assert(freed == 19);
    now += 250000000;
    growth(&d, &info, request, 7);
    assert(freed == 23 && !d.pc5_scratch_mask && !retries);
    assert(d.scratch_pools[2].scratch_buffer_count == 4);
    for (unsigned i = 38; i <= 41; ++i) assert(!seen[i]);
    puts("VKD3D scratch growth passed pressure, age, revalidation, hot tail and lock exclusion");
}
int main(void) {
    struct d3d12_device d = {0};
    const VkDeviceSize size = VKD3D_PC5_LARGE_BYTES;
    for (unsigned i = 0; i < 6; ++i) push(&d, 0);
    struct vkd3d_scratch_buffer *b = d.scratch_pools[0].scratch_buffers;
    b[0].allocation.chunk = 1;
    b[2].allocation.clear_semaphore_value = 1;
    b[4].allocation.flags = 0;
    b[5].allocation.device_allocation.vk_memory = 0;
    assert(request(&d, 0, size, 0, 0) == 0);
    assert(request(&d, -2, size, 0, 0) == -2);
    assert(request(&d, -1, size-1, 0, 0) == -1);
    assert(request(&d, -1, size, 64, 0) == -1);
    assert(request(&d, -1, size, 0, 1) == -1 && !locks);
    d.mutex.lock = 1;
    assert(request(&d, -1, size, 0, 0) == -1 && d.mutex.lock && locks == 1 && !freed && !retries);
    d.mutex.lock = 0;
    assert(request(&d, -1, size, 0, 0) == 0 && retries == 1 && freed == 2);
    assert(seen[2] && seen[4] && d.scratch_pools[0].scratch_buffer_count == 4);
    assert(request(&d, -1, size, 0, 0) == -1 && retries == 1 && freed == 2);
    for (unsigned i = 0; i < 128; ++i) push(&d, 1);
    for (unsigned i = 0; i < 32; ++i) push(&d, 2);
    assert(request(&d, -1, size, 0, 0) == 0 && retries == 2 && freed == 162);
    assert(!d.scratch_pools[1].scratch_buffer_count && !d.scratch_pools[2].scratch_buffer_count);
    for (unsigned i = 0; i < 16; ++i) push(&d, 0);
    replenish = 1;
    locks = 0;
    assert(request(&d, -1, size, 0, 0) == 0 && locks == 12 && freed == 354 && retries == 3);
    assert(d.scratch_pools[0].scratch_buffer_count == 20 && !d.mutex.lock && reported == freed << 20);
    puts("VKD3D scratch: contention, ownership, pending clear, bounded work and retry passed");
    test_growth();
    test_private();
    test_texture_heap();
}
"""


if __name__ == "__main__":
    main()
