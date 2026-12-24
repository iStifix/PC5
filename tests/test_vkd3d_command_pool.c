/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

typedef unsigned VkQueueFlags, VkCommandPool;
typedef uintptr_t VkCommandBuffer;
typedef int VkResult, HRESULT;
enum { S_OK, VK_SUCCESS = 0, VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, VK_COMMAND_BUFFER_LEVEL_PRIMARY };
#define min(a,b) ((a) < (b) ? (a) : (b))
#define max(a,b) ((a) > (b) ? (a) : (b))
#define VK_NULL_HANDLE 0
#define WARN(...) ((void)0)
#define TRACE(...) ((void)0)
#define VK_CALL(call) ((void)vk_procs, call)
#define vkd3d_free free
#define hresult_from_vk_result(v) (v)
#include "pool.inc"
typedef struct d3d12_command_allocator_command_pool Pool;
typedef struct {
    unsigned sType, commandPool, commandBufferCount, level;
    const void *pNext;
} VkCommandBufferAllocateInfo;
struct d3d12_command_list { int is_recording; };
struct d3d12_command_allocator {
    struct d3d12_command_list *current_command_list;
    Pool primary_pool, fallback_pool;
    struct d3d12_device *device;
    int internal_refcount;
    int private_store;
};
typedef struct d3d12_command_allocator ID3D12CommandAllocator;
typedef int LONG;
#define STDMETHODCALLTYPE
#define impl_from_ID3D12CommandAllocator(a) (a)
#define vkd3d_atomic_uint32_load_explicit(p,order) (*(p))
#define d3d12_command_allocator_free_resources(a) ((void)(a))
#define vkd3d_queue_timeline_trace_register_instantaneous(...) ((void)0)
#define FAILED(hr) ((hr) < 0)
#define E_FAIL (-4)
#define E_OUTOFMEMORY ((HRESULT)0x8007000e)
typedef int D3D12_RESOURCE_DESC1;
#include "pc5_api.h"
static unsigned failures;
bool vkd3d_pc5_terminal_oom(void) { return true; }
void vkd3d_pc5_api_failure(const char *method, const char *stage, HRESULT hr, const struct pc5_api_args *args)
{
    assert(!strcmp(method, "d3d12_command_allocator_Reset") && hr == E_OUTOFMEMORY);
    assert(!strcmp(stage, failures ? "fallback" : "primary") && args->count == 1);
    ++failures;
}
#define ERR(...) ((void)0)
struct vkd3d_vk_device_procs { int unused; };
struct d3d12_device {
    struct vkd3d_vk_device_procs vk_procs;
    unsigned vk_device, cached_command_allocator_count;
    struct { uint32_t vk_family_index; VkCommandPool vk_command_pool; } cached_command_allocators[2];
};
static struct d3d12_device device = {.vk_device = 42};
static unsigned owner[50000], issued[50000], allocated, freed, resets, reserves, destroyed;
/* Mesa recycles the storage behind freed handles until a trim or pool
 * destruction. Track driver objects separately from application handles. */
static unsigned cached[16], created[16], trims[16], reset_pool, stores_freed;
enum { VKD3D_CONFIG_FLAG_RECYCLE_COMMAND_POOLS = 1 };
static unsigned vkd3d_config_flags = VKD3D_CONFIG_FLAG_RECYCLE_COMMAND_POOLS;
static int fail_reserve, fail_allocate, fail_reset;
static VkCommandPool failed_pool;
static void *vkd3d_realloc(void *p, size_t size)
{
    ++reserves;
    return fail_reserve ? NULL : realloc(p, size);
}
static int vkAllocateCommandBuffers(unsigned dev, VkCommandBufferAllocateInfo *a, VkCommandBuffer *cmd)
{
    assert(dev == 42 && a->sType == VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO && !a->pNext);
    assert(a->level == VK_COMMAND_BUFFER_LEVEL_PRIMARY && a->commandBufferCount == 1 && a->commandPool);
    if (fail_allocate) { *cmd = 0; return fail_allocate; }
    assert(allocated + 1 < 50000);
    if (cached[a->commandPool]) --cached[a->commandPool];
    else ++created[a->commandPool];
    owner[++allocated] = a->commandPool;
    *cmd = allocated;
    return 0;
}
static int vkResetCommandPool(unsigned dev, VkCommandPool pool, unsigned flags)
{
    assert(dev == 42 && pool && !flags);
    ++resets;
    reset_pool = 0;
    if (failed_pool == pool && fail_reset == 2) return E_OUTOFMEMORY;
    if (fail_reset == 1 || failed_pool == pool) return -3;
    reset_pool = pool;
    for (unsigned i = 1; i <= allocated; ++i) if (owner[i] == pool) issued[i] = 0;
    return 0;
}
static void vkFreeCommandBuffers(unsigned dev, VkCommandPool pool, unsigned count, VkCommandBuffer *handles)
{
    assert(dev == 42 && pool && count && handles);
    for (unsigned i = 0; i < count; ++i) {
        unsigned id = handles[i];
        assert(id && id <= allocated && owner[id] == pool && !issued[id]);
        owner[id] = 0;
        ++cached[pool];
        ++freed;
    }
}
static void vkTrimCommandPool(unsigned dev, VkCommandPool pool, unsigned flags)
{
    assert(dev == 42 && pool && !flags && pool == reset_pool);
    for (unsigned i = 1; i <= allocated; ++i)
        assert(owner[i] != pool || !issued[i]);
    cached[pool] = 0;
    ++trims[pool];
}
static void vkDestroyCommandPool(unsigned dev, VkCommandPool pool, void *callbacks)
{
    assert(dev == 42 && !callbacks);
    if (!pool) return;
    ++destroyed;
    cached[pool] = 0;
    for (unsigned i = 1; i <= allocated; ++i) {
        if (owner[i] != pool) continue;
        owner[i] = 0;
        ++freed;
    }
}
#include "functions.inc"
#define vkd3d_private_store_destroy(p) ((void)(p), ++stores_freed)
static int fallback_failure(struct d3d12_device *device, struct d3d12_command_allocator *allocator, int vr)
#include "failure.inc"

static void recycle(struct d3d12_device *device, struct d3d12_command_allocator *allocator)
{
    const struct vkd3d_vk_device_procs *vk_procs = &device->vk_procs;
#include "publish.inc"
}
static VkCommandBuffer take(Pool *p)
{
    VkCommandBuffer cmd = d3d12_command_allocator_allocate_vk_command_buffer(p, &device, NULL);
    assert(cmd && owner[cmd] == p->vk_command_pool && !issued[cmd]);
    issued[cmd] = 1;
    return cmd;
}
static int reset(Pool *p)
{
    unsigned before = reserves;
    int hr = d3d12_command_allocator_reset_command_pool(&device, p);
    assert(before == reserves);
    if (!hr) assert(!p->issued && p->count <= 256);
    return hr;
}
static void test_errors(void)
{
    struct d3d12_command_allocator a = {0};
    struct d3d12_command_list list;
    Pool *p = &a.primary_pool;
    assert(!reset(p) && !resets);
    p->vk_command_pool = 1;
    fail_reserve = 1;
    VkResult refusal = VK_SUCCESS;
    assert(!d3d12_command_allocator_allocate_vk_command_buffer(p, &device, &refusal));
    assert(refusal == VK_SUCCESS && !p->count && !p->issued && !allocated && !p->command_buffers);
    fail_reserve = 0;
    for (fail_allocate = -1; fail_allocate >= -4; fail_allocate *= 2) {
        assert(!d3d12_command_allocator_allocate_vk_command_buffer(p, &device, &refusal));
        assert(refusal == fail_allocate && !p->count && !p->issued && !allocated);
        assert(!d3d12_command_allocator_allocate_vk_command_buffer(p, &device, NULL));
        assert(!failures);
    }
    fail_allocate = 0;
    for (unsigned i = 0; i < 4; ++i) take(p);
    fail_reserve = 1;
    assert(!d3d12_command_allocator_allocate_vk_command_buffer(p, &device, NULL));
    assert(p->count == 4 && p->issued == 4 && allocated == 4);
    a.current_command_list = &list;
    unsigned before = reserves;
    d3d12_command_allocator_free_command_buffer(&a, &list);
    assert(!a.current_command_list && !freed && p->issued == 4 && reserves == before);
    for (unsigned i = 1; i <= 4; ++i) assert(issued[i] && owner[i]);
    Pool prior = *p;
    fail_reset = 1;
    assert(reset(p) == -3 && !memcmp(&prior, p, sizeof(*p)) && !freed);
    fail_reset = 0;
    assert(!reset(p));
    VkCommandBuffer cmd = d3d12_command_allocator_allocate_vk_command_buffer(p, &device, NULL);
    assert(cmd == 1);
    vkd3d_pc5_abort_begin(p, &device, &cmd);
    assert(!cmd && !p->issued && p->count == 3 && freed == 1);
    assert(take(p) == 4);
    take(p);
    take(p);
    cmd = d3d12_command_allocator_allocate_vk_command_buffer(p, &device, NULL);
    vkd3d_pc5_abort_begin(p, &device, &cmd);
    assert(!cmd && p->issued == 3 && p->count == 3 && freed == 2);
    fail_reserve = 0;
    d3d12_command_allocator_free_command_pool(p, &device);
    assert(freed == allocated);
    Pool full = {.vk_command_pool = 2, .count = UINT32_MAX, .issued = UINT32_MAX};
    assert(!d3d12_command_allocator_allocate_vk_command_buffer(&full, &device, NULL));
}
static void test_peak(void)
{
    Pool p = {.vk_command_pool = 2}, fallback = {.vk_command_pool = 3};
    for (unsigned i = 0; i < 1025; ++i) take(&p);
    VkCommandBuffer other = take(&fallback);
    assert(!reset(&p) && p.count == 256 && issued[other]);
    assert(cached[2] == 769 && !trims[2]);
    unsigned start = allocated;
    for (unsigned frame = 0; frame < 300; ++frame) {
        unsigned count = frame % 31 ? 3 : 256;
        for (unsigned i = 0; i < count; ++i) take(&p);
        assert(!reset(&p) && p.count == 256 && allocated == start);
    }
    assert(!cached[2] && trims[2] == 1);
    for (unsigned frame = 0; frame < 128; ++frame) {
        unsigned n = p.count;
        for (unsigned i = 0; i < 12; ++i) take(&p);
        assert(!reset(&p) && p.count >= 12 && p.count + 8 >= n && allocated == start);
    }
    assert(p.count == 13 && !cached[2]);
    for (unsigned i = 0; i < 96; ++i) assert(!reset(&p));
    assert(!p.count && !cached[2] && issued[other]);
    d3d12_command_allocator_free_command_pool(&fallback, &device);
    d3d12_command_allocator_free_command_pool(&p, &device);
    assert(freed == allocated);
}
static void test_driver_cache(void)
{
    Pool p = {.vk_command_pool = 7};
    for (unsigned frame = 0; frame < 4; ++frame) {
        for (unsigned n = 0; n < 300; ++n) take(&p);
        assert(!reset(&p) && p.count == 256 && p.resets_until_trim == 32);
        assert(!trims[7] && created[7] == 300 && cached[7] == 44);
        for (unsigned i = 0; i < 31; ++i) {
            take(&p);
            assert(!reset(&p) && !trims[7] && p.count == 256);
        }
    }
    Pool before = p;
    fail_reset = 1;
    assert(reset(&p) == -3 && !memcmp(&before, &p, sizeof(p)));
    assert(!trims[7] && cached[7] == 44);
    fail_reset = 0;
    assert(!reset(&p) && trims[7] == 1 && !cached[7]);
    for (unsigned i = 0; i < 128; ++i) {
        unsigned prior = p.count;
        take(&p);
        assert(!reset(&p) && p.count + 8 >= prior);
    }
    assert(p.count == 1 && !cached[7] && created[7] == 300);
    for (unsigned i = 0; i < 96; ++i) assert(!reset(&p));
    assert(!p.count && !cached[7]);
    unsigned total = trims[7];
    for (unsigned i = 0; i < 64; ++i) assert(!reset(&p) && trims[7] == total);
    VkCommandBuffer cmd = d3d12_command_allocator_allocate_vk_command_buffer(&p, &device, NULL);
    assert(cmd && created[7] == 301);
    vkd3d_pc5_abort_begin(&p, &device, &cmd);
    assert(!cmd && !p.issued && !p.count && cached[7] == 1);
    assert(!reset(&p) && !cached[7] && trims[7] == total + 1);
    d3d12_command_allocator_free_command_pool(&p, &device);
    assert(allocated == freed);
}
static void test_reset_guards(void)
{
    struct d3d12_command_list list = {.is_recording = 1};
    struct d3d12_command_allocator a = {.device = &device, .internal_refcount = 1,
            .primary_pool = {.vk_command_pool = 4}, .fallback_pool = {.vk_command_pool = 5}};
    VkCommandBuffer first = take(&a.primary_pool), second = take(&a.fallback_pool);
    unsigned old = resets;
    a.current_command_list = &list;
    assert(d3d12_command_allocator_Reset(&a) == E_FAIL && resets == old);
    list.is_recording = 0;
    a.internal_refcount = 2;
    assert(!d3d12_command_allocator_Reset(&a) && resets == old);
    assert(a.primary_pool.issued == 1 && a.fallback_pool.issued == 1 && issued[first] && issued[second]);
    a.internal_refcount = 1;
    failed_pool = 4;
    assert(d3d12_command_allocator_Reset(&a) == -3 && resets == old + 1);
    assert(!a.primary_pool.age && !a.fallback_pool.age && issued[first] && issued[second]);
    failed_pool = 5;
    assert(d3d12_command_allocator_Reset(&a) == -3 && resets == old + 3);
    assert(!a.primary_pool.issued && a.fallback_pool.issued == 1 && !issued[first] && issued[second]);
    assert(a.primary_pool.age == 1 && !a.fallback_pool.age);
    failed_pool = 0;
    assert(!d3d12_command_allocator_Reset(&a) && !issued[second]);
    assert(take(&a.primary_pool) == first && take(&a.fallback_pool) == second);
    assert(!failures);
    fail_reset = 2;
    failed_pool = 4;
    assert(d3d12_command_allocator_Reset(&a) == E_OUTOFMEMORY && failures == 1);
    failed_pool = 5;
    assert(d3d12_command_allocator_Reset(&a) == E_OUTOFMEMORY && failures == 2);
    failed_pool = fail_reset = 0;
    assert(!d3d12_command_allocator_Reset(&a) && failures == 2);
    d3d12_command_allocator_free_command_pool(&a.primary_pool, &device);
    d3d12_command_allocator_free_command_pool(&a.fallback_pool, &device);
    assert(freed == allocated);
}
static void test_recycle(void)
{
    for (int bad = 0; bad < 2; ++bad) {
        struct d3d12_command_allocator a = {0};
        Pool *p = &a.primary_pool;
        p->vk_command_pool = 6;
        p->vk_family_index = 3;
        for (unsigned i = 0; i < 8; ++i) take(p);
        assert(!reset(p));
        for (unsigned i = 0; i < 3; ++i) issued[take(p)] = 0; /* Last fence signalled. */
        unsigned old = destroyed;
        fail_reset = bad;
        recycle(&device, &a);
        assert(device.cached_command_allocator_count == 1);
        assert(device.cached_command_allocators[0].vk_command_pool == 6 &&
               device.cached_command_allocators[0].vk_family_index == 3);
        d3d12_command_allocator_free_command_pool(p, &device);
        assert(freed == allocated && destroyed == old + bad);
    }
    fail_reset = 0;
    for (unsigned n = 0; n < 3; ++n) {
        struct d3d12_command_allocator a = {0};
        Pool *p = &a.primary_pool;
        p->vk_command_pool = 8;
        unsigned old = destroyed;
        for (unsigned i = 0; i < (n ? 1u : 9u); ++i) take(p);
        assert(!reset(p));
        if (n == 1) p->resets_until_trim = 1;
        if (n == 2) vkd3d_config_flags = 0;
        recycle(&device, &a);
        assert(device.cached_command_allocator_count == 1 && p->vk_command_pool == 8);
        d3d12_command_allocator_free_command_pool(p, &device);
        assert(freed == allocated && destroyed == old + 1);
    }
}
static void test_fallback_creation_error(void)
{
    struct d3d12_command_allocator a = {.primary_pool = {.vk_command_pool = 9}};
    unsigned old = destroyed;
    cached[9] = 5; /* The primary pool can also have come from the device cache. */
    assert(fallback_failure(&device, &a, -2) == -2);
    assert(destroyed == old + 1 && !cached[9] && stores_freed == 1);
}
int main(void)
{
    test_errors();
    test_peak();
    test_driver_cache();
    test_reset_guards();
    test_recycle();
    test_fallback_creation_error();
    puts("VKD3D command pool passed ownership, reset guards, overflow reuse, cold trimming and fallback OOM");
}
