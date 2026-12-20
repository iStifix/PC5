/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
#include "radv_ps5_platform.h"

#define __PROSPERO__
#define RADV_PS5 1
#define MIN2(a,b) ((a) < (b) ? (a) : (b))
#define MAX2(a,b) ((a) > (b) ? (a) : (b))
#define ROUND_DOWN_TO(a,b) ((a) / (b) * (b))
#define p_atomic_read(p) __atomic_load_n((p), __ATOMIC_RELAXED)
#define VK_FROM_HANDLE(type, var, handle) struct type *var = (struct type *)(handle)
#define PAGE RADV_PS5_PAGE_BYTES
#define MiB (UINT64_C(1) << 20)
#define POOL (12288 * MiB)

static unsigned u_bit_scan(unsigned *mask)
{
    unsigned bit = __builtin_ctz(*mask);
    *mask &= *mask - 1;
    return bit;
}
typedef pthread_mutex_t simple_mtx_t;
#define SIMPLE_MTX_INITIALIZER PTHREAD_MUTEX_INITIALIZER
#define simple_mtx_lock(lock) assert(!pthread_mutex_lock(lock))
#define simple_mtx_unlock(lock) assert(!pthread_mutex_unlock(lock))
static uint64_t radv_ps5_allocated_bytes;
struct radv_ps5_winsys {
    uint64_t allocated_vram, allocated_gtt;
    struct radv_ps5_winsys *budget_next;
};
enum { RADV_HEAP_GTT = 1, RADV_HEAP_VRAM = 2, RADV_HEAP_VRAM_VIS = 4 };
struct radv_physical_device {
    VkPhysicalDeviceMemoryProperties memory_properties;
    unsigned heaps;
    struct { bool has_dedicated_vram, all_vram_visible; unsigned gart_page_size; } info;
};
static struct radv_instance {
    struct {
        struct { bool enable_unified_heap_on_apu; } performance;
        struct { bool hide_rebar_on_dgpu; } debug;
    } drirc;
} instance_data;
#define radv_physical_device_instance(p) (&instance_data)

/* Return the largest fully contained hole. Failures and invalid output must
 * never make the caller count the same bytes in a sibling interval. */
static struct hole { int64_t start; size_t bytes; } holes[128];
static unsigned count, calls, bad, fail;
static uint64_t now = 1, delay;
uint64_t radv_ps5_now_ns(void) { return now; }
uint64_t radv_ps5_memory_pool_bytes(void) { return POOL; }
static int sceKernelAvailableDirectMemorySize(int64_t low, int64_t high, size_t alignment,
                                             int64_t *start, size_t *length)
{
    assert(low >= 0 && high <= (int64_t)POOL && high > low && alignment == PAGE);
    ++calls;
    now += delay;
    if (calls == fail) return -1;
    if (calls == bad) { *start = low; *length = high - low + PAGE; return 0; }
    *length = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (holes[i].start >= low && holes[i].start + (int64_t)holes[i].bytes <= high &&
            holes[i].bytes > *length) {
            *start = holes[i].start;
            *length = holes[i].bytes;
        }
    }
    return *length ? 0 : -1;
}

#include "budget.inc"

static void reset(void)
{
    calls = fail = bad = delay = 0;
    now += UINT64_C(200000000);
}

static void test_ranges(void)
{
    holes[0] = (struct hole){80 * MiB, 5 * MiB};
    holes[1] = (struct hole){0, 4 * MiB};
    holes[2] = (struct hole){POOL - 3 * MiB, 3 * MiB};
    count = 3;
    reset();
    assert(radv_ps5_memory_budget_bytes(POOL, 64 * MiB) == 12 * MiB);
    assert(calls == 5);
    calls = 0;
    assert(radv_ps5_memory_budget_bytes(POOL, 66 * MiB) == 10 * MiB && calls == 1);
    assert(radv_ps5_memory_budget_bytes(POOL, 32 * MiB) == 12 * MiB && calls == 2);
    assert(radv_ps5_memory_budget_bytes(POOL, 72 * MiB) == 5 * MiB && calls == 3);
    holes[0].start += PAGE;
    assert(radv_ps5_memory_budget_bytes(POOL, 64 * MiB) == 5 * MiB && calls == 4);
    reset();
    bad = 1;
    assert(!radv_ps5_memory_budget_bytes(POOL, 0) && calls == 1);
    reset();
    fail = 1;
    assert(!radv_ps5_memory_budget_bytes(POOL, 0) && calls == 1);
    reset();
    bad = 2;
    assert(radv_ps5_memory_budget_bytes(POOL, 0) == 8 * MiB);
    reset();
    fail = 3;
    assert(radv_ps5_memory_budget_bytes(POOL, 0) == 9 * MiB);
    reset();
    delay = 250000;
    assert(radv_ps5_memory_budget_bytes(POOL, 0) == 9 * MiB && calls == 2);
    reset();
    count = 128;
    for (unsigned i = 0; i < count; ++i) holes[i] = (struct hole){i * 2 * PAGE, PAGE};
    uint64_t available = radv_ps5_memory_budget_bytes(POOL, 0);
    assert(calls == 32 && available > PAGE && available <= calls * PAGE);
    reset();
    count = 1;
    holes[0] = (struct hole){0, POOL / 2};
    assert(radv_ps5_memory_budget_bytes(POOL, 0) == POOL / 2 && calls == 1);
}

static void test_heaps(void)
{
    struct radv_ps5_winsys a = {.allocated_vram = 3000 * MiB, .allocated_gtt = 400 * MiB};
    struct radv_ps5_winsys b = {.allocated_vram = 2000 * MiB, .allocated_gtt = 600 * MiB};
    struct radv_physical_device dev = {.heaps = RADV_HEAP_GTT | RADV_HEAP_VRAM_VIS, .info.gart_page_size = PAGE};
    VkPhysicalDeviceMemoryProperties *p = &dev.memory_properties;
    p->memoryHeapCount = 2;
    p->memoryHeaps[0].size = POOL / 3;
    p->memoryHeaps[1] = (VkMemoryHeap){2 * POOL / 3, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT};
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget = {0};
    radv_ps5_allocated_bytes = 6100 * MiB; /* Includes 100 MiB of retired or idle backing. */
    radv_ps5_budget_register(&a);
    radv_ps5_budget_register(&b);
    reset();
    count = 3;
    for (unsigned i = 0; i < count; ++i) holes[i] = (struct hole){i * 8 * MiB, 5 * MiB};
    radv_get_memory_budget_properties((VkPhysicalDevice)&dev, &budget);
    assert(budget.heapUsage[0] == 1000 * MiB && budget.heapUsage[1] == 5000 * MiB);
    assert(budget.heapBudget[0] - budget.heapUsage[0] == 5 * MiB / 2);
    assert(budget.heapBudget[1] - budget.heapUsage[1] == 5 * MiB);
    instance_data.drirc.performance.enable_unified_heap_on_apu = true;
    dev.heaps = RADV_HEAP_VRAM_VIS;
    p->memoryHeapCount = 1;
    p->memoryHeaps[0] = (VkMemoryHeap){POOL, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT};
    radv_get_memory_budget_properties((VkPhysicalDevice)&dev, &budget);
    assert(!budget.heapUsage[1] && !budget.heapBudget[1]);
    assert(budget.heapUsage[0] == 6000 * MiB && budget.heapBudget[0] == 6000 * MiB + 15 * MiB / 2);
    radv_ps5_budget_unregister(&a);
    count = 0;
    radv_get_memory_budget_properties((VkPhysicalDevice)&dev, &budget);
    assert(budget.heapUsage[0] == 2600 * MiB && budget.heapBudget[0] == budget.heapUsage[0]);
    radv_ps5_budget_unregister(&b);
    radv_get_memory_budget_properties((VkPhysicalDevice)&dev, &budget);
    assert(!budget.heapUsage[0] && budget.heapBudget[0] == 1);
}

static void *churn(void *arg)
{
    for (unsigned i = 0; i < 10000; ++i) {
        struct radv_ps5_winsys *ws = calloc(1, sizeof(*ws));
        assert(ws);
        ws->allocated_gtt = PAGE;
        ws->allocated_vram = 3 * PAGE;
        radv_ps5_budget_register(ws);
        radv_ps5_budget_unregister(ws);
        free(ws);
    }
    return arg;
}

int main(void)
{
    test_ranges();
    test_heaps();
    pthread_t worker;
    assert(!pthread_create(&worker, NULL, churn, NULL));
    for (unsigned i = 0; i < 10000; ++i) {
        uint64_t pool, available, vram, gtt;
        radv_ps5_winsys_budget(&pool, &available, &vram, &gtt);
        assert(pool == POOL && !available && (gtt == 0 || gtt == PAGE) && vram == 3 * gtt);
    }
    assert(!pthread_join(worker, NULL));
    assert(!radv_ps5_budget_list);
    puts("PS5 budget: fragmented UMA, bounded queries, live GTT/VRAM and concurrent teardown passed");
}
