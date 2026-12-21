/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <util/list.h>
#include <vulkan/vulkan_core.h>

#define RADV_PS5 1
#define __PROSPERO__ 1
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define BITFIELD_MASK(n) ((1u << (n)) - 1)
#define align(x,n) (((x) + (n) - 1) & ~((n) - 1))
#define MAX2(a,b) ((unsigned)(a) > (unsigned)(b) ? (unsigned)(a) : (unsigned)(b))
#define MIN2(a,b) ((a) < (b) ? (a) : (b))
#define UNREACHABLE(m) abort()
#define unlikely(a) (a)
#define util_logbase2(x) (31u - __builtin_clz(x))
#define util_logbase2_ceil(x) (32u - __builtin_clz((x) - 1))
#define RADV_BO_PRIORITY_SHADER 31
#define mtx_lock(m) assert(!pthread_mutex_lock(m))
#define mtx_unlock(m) assert(!pthread_mutex_unlock(m))
#include "defs.inc"

struct radv_physical_device {
    struct { unsigned gfx_level, instr_prefetch_distance; bool cpdma_prefetch_writes_memory; } info;
};
struct radv_device {
    struct radv_physical_device physical;
    struct radv_shader_free_list shader_free_list, capture_replay_free_list;
    struct list_head shader_arenas, shader_block_obj_pool;
    pthread_mutex_t shader_arena_mutex;
    unsigned shader_arena_shift;
    bool shader_use_invisible_vram;
    void *ws, *capture_replay_arena_vas;
};
#define radv_device_physical(d) (&(d)->physical)
#define ac_align_shader_binary_for_prefetch(g,d,s) ((s)+(d))
struct hash_entry { void *data; };
#define hash_table_foreach(table,e) for (struct hash_entry *e = NULL; e; )
#define _mesa_hash_table_remove(table,e) do { (void)(e); abort(); } while (0)
struct radeon_winsys_bo { uint32_t bytes; };
static unsigned bo_count, bo_calls, deny_map, metadata_call, deny_meta;
static VkResult radv_bo_create(struct radv_device *d, void *obj, unsigned size, unsigned alignment,
                               unsigned domain, unsigned flags, unsigned priority, uint64_t replay,
                               bool internal, struct radeon_winsys_bo **bo)
{
    assert(alignment == 256 && domain == RADEON_DOMAIN_VRAM && priority == RADV_BO_PRIORITY_SHADER);
    assert((flags & RADEON_FLAG_32BIT) && internal);
    ++bo_calls;
    ++bo_count;
    *bo = malloc(sizeof(**bo));
    assert(*bo);
    (*bo)->bytes = size;
    return VK_SUCCESS;
}
static void radv_bo_destroy(struct radv_device *d, void *obj, struct radeon_winsys_bo *bo)
{
    assert(bo && bo_count);
    --bo_count;
    free(bo);
}
#define radv_buffer_map(ws,b) (deny_map ? NULL : (void *)(b))
#define malloc(n) (++metadata_call == deny_meta ? NULL : malloc(n))
#include "arena.inc"
#undef malloc

static void init_arena(struct radv_device *d)
{
    memset(d, 0, sizeof(*d));
    assert(!pthread_mutex_init(&d->shader_arena_mutex, NULL));
    list_inithead(&d->shader_block_obj_pool);
    list_inithead(&d->shader_arenas);
    for (unsigned i = 0; i < RADV_SHADER_ALLOC_NUM_FREE_LISTS; ++i) {
        list_inithead(&d->shader_free_list.free_lists[i]);
        list_inithead(&d->capture_replay_free_list.free_lists[i]);
    }
}

static void finish_arena(struct radv_device *d)
{
    assert(!bo_count && list_is_empty(&d->shader_arenas));
    assert(!d->shader_free_list.size_mask && !d->capture_replay_free_list.size_mask);
    for (unsigned i = 0; i < RADV_SHADER_ALLOC_NUM_FREE_LISTS; ++i) {
        assert(list_is_empty(&d->shader_free_list.free_lists[i]));
        assert(list_is_empty(&d->capture_replay_free_list.free_lists[i]));
    }
    list_for_each_entry_safe(union radv_shader_arena_block, b, &d->shader_block_obj_pool, pool) {
        list_del(&b->pool);
        free(b);
    }
    assert(!pthread_mutex_destroy(&d->shader_arena_mutex));
}

static void check_arena(void)
{
    struct radv_device d;
    init_arena(&d);
    /* 241 KiB leaves a 15 KiB gap. The aligned 12 KiB request must
     * split it, preserving neighbouring blocks and the bin bitmap. */
    d.physical.info.instr_prefetch_distance = 64;
    union radv_shader_arena_block *live = radv_alloc_shader_memory(&d, 241 * 1024 - 64, false, &d);
    assert(live && live->size == 241 * 1024 && bo_count == 1);
    assert(d.shader_free_list.size_mask == (1u << get_size_class(15 * 1024, false)));
    unsigned before = bo_calls;
    union radv_shader_arena_block *small = radv_alloc_shader_memory(&d, 12 * 1024 - 130, false, &before);
    assert(bo_calls == before && d.shader_arena_shift == 1 && small->arena == live->arena);
    assert(small->offset == live->size && small->size == 12 * 1024 && !small->freelist.prev);
    assert((void *)small->freelist.next == &before && !live->offset && (void *)live->freelist.next == &d);
    assert(d.shader_free_list.size_mask == (1u << get_size_class(3072, false)));
    union radv_shader_arena_block *exact = radv_alloc_shader_memory(&d, 3072 - 64, false, NULL);
    assert(exact && !d.shader_free_list.size_mask && exact->offset == 253 * 1024);
    assert(radv_ps5_shader_fit == 2 && radv_ps5_shader_fit_bytes == 15 * 1024 && radv_ps5_shader_grow == 1);
    radv_free_shader_memory(&d, small);
    radv_free_shader_memory(&d, exact);
    assert(bo_count == 1);
    /* Rounding from prefetch crosses the boundary. A larger shader
     * cannot claim this hole and replay remains independent. */
    union radv_shader_arena_block *newer = radv_alloc_shader_memory(&d, 15 * 1024, false, &d);
    assert(newer && newer->arena != live->arena && bo_count == 2 && radv_ps5_shader_fit == 2);
    union radv_shader_arena_block *replay = radv_alloc_shader_memory(&d, 12 * 1024, true, NULL);
    assert(replay && replay->arena != live->arena && replay->arena != newer->arena && bo_count == 3);
    radv_free_shader_memory(&d, replay);
    radv_free_shader_memory(&d, newer);
    radv_free_shader_memory(&d, live);
    finish_arena(&d);

    /* Failure after publication would otherwise leave a stale entry. */
    init_arena(&d);
    deny_map = 1;
    assert(!radv_alloc_shader_memory(&d, 12 * 1024, false, NULL));
    deny_map = 0;
    finish_arena(&d);
    init_arena(&d);
    deny_meta = metadata_call + 2;
    assert(!radv_alloc_shader_memory(&d, 12 * 1024, false, NULL));
    deny_meta = 0;
    finish_arena(&d);
    /* A metadata refusal while splitting a reusable hole leaves both
     * the original interval and the owning live block untouched. */
    init_arena(&d);
    live = radv_alloc_shader_memory(&d, 241 * 1024, false, &d);
    assert(live && bo_count == 1);
    deny_meta = metadata_call + 1;
    assert(!radv_ps5_shader_hole(&d, &d.shader_free_list, 12 * 1024, &d));
    deny_meta = 0;
    assert(!live->offset && live->size == 241 * 1024);
    exact = radv_alloc_shader_memory(&d, 15 * 1024, false, &d);
    assert(exact && exact->arena == live->arena && !d.shader_free_list.size_mask);
    radv_free_shader_memory(&d, live);
    radv_free_shader_memory(&d, exact);
    finish_arena(&d);
    /* A long run of undersized neighbours must not keep the arena mutex
     * indefinitely. Moving the exact match to position 64 makes it fit. */
    init_arena(&d);
    union radv_shader_arena_block slots[65] = {0};
    for (unsigned i = 0; i < 65; ++i) {
        slots[i].size = i == 64 ? 12 * 1024 : 9 * 1024;
        add_hole(&d.shader_free_list, &slots[i]);
    }
    assert(!radv_ps5_shader_hole(&d, &d.shader_free_list, 12 * 1024, &d));
    remove_hole(&d.shader_free_list, &slots[0]);
    assert(radv_ps5_shader_hole(&d, &d.shader_free_list, 12 * 1024, &d) == &slots[64]);
    for (unsigned i = 1; i < 64; ++i) remove_hole(&d.shader_free_list, &slots[i]);
    finish_arena(&d);
    puts("RADV shader storage passed lower-bin fit, exact split, merge, prefetch, replay and failure cleanup");
}

struct vk_command_pool;
struct vk_command_buffer;
struct vk_command_buffer_ops {
    VkResult (*create)(struct vk_command_pool *, VkCommandBufferLevel, struct vk_command_buffer **);
    void (*destroy)(struct vk_command_buffer *);
    void (*reset)(struct vk_command_buffer *, VkCommandBufferResetFlags);
};
struct vk_command_buffer {
    struct list_head pool_link;
    const struct vk_command_buffer_ops *ops;
    struct vk_command_pool *pool;
    VkCommandBufferLevel level;
    unsigned id;
    bool recycled;
};
struct vk_device_dispatch_table {
    PFN_vkAllocateCommandBuffers AllocateCommandBuffers;
    PFN_vkResetCommandBuffer ResetCommandBuffer;
};
struct vk_device {
    struct vk_device_dispatch_table dispatch_table;
    const struct vk_command_buffer_ops *command_buffer_ops;
};
struct vk_command_pool {
    struct { struct vk_device *device; } base;
    struct list_head command_buffers, free_command_buffers[2];
    const struct vk_command_buffer_ops *command_buffer_ops;
    bool recycle_command_buffers;
};
static unsigned radv_ps5_cs_pressure;
static _Thread_local unsigned made, destroyed, recycled, resets, fail_after;
static VkResult vk_common_AllocateCommandBuffers(VkDevice, const VkCommandBufferAllocateInfo *, VkCommandBuffer *);
#define VK_FROM_HANDLE(type, obj, h) struct type *obj = (struct type *)(void *)(h)
#define vk_device_to_handle(d) ((VkDevice)(void *)(d))
static VkCommandBuffer vk_command_buffer_to_handle(struct vk_command_buffer *b)
{
    b->recycled = false;
    return (VkCommandBuffer)(void *)b;
}
static void vk_command_buffer_recycle(struct vk_command_buffer *b)
{
    assert(!b->recycled);
    b->ops->reset(b, VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT);
    b->recycled = true;
    ++recycled;
}
#include "pool.inc"

static VkResult create_cb(struct vk_command_pool *p, VkCommandBufferLevel level, struct vk_command_buffer **out)
{
    if (fail_after && made == fail_after) return VK_ERROR_OUT_OF_HOST_MEMORY;
    struct vk_command_buffer *b = calloc(1, sizeof(*b));
    assert(b);
    b->id = ++made;
    b->level = level;
    b->pool = p;
    b->ops = p->command_buffer_ops;
    list_add(&b->pool_link, &p->command_buffers);
    *out = b;
    return VK_SUCCESS;
}
static void destroy_cb(struct vk_command_buffer *b)
{
    assert(b->pool && b->id && b->id <= made);
    list_del(&b->pool_link);
    ++destroyed;
    free(b);
}
static void reset_cb(struct vk_command_buffer *b, VkCommandBufferResetFlags flags)
{
    assert(!b->recycled);
    ++resets;
}
static VkResult dispatch_reset(VkCommandBuffer handle, VkCommandBufferResetFlags flags)
{
    assert(flags == VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT);
    struct vk_command_buffer *b = (void *)handle;
    b->ops->reset(b, flags);
    return VK_SUCCESS;
}
static void *test_pool(void *unused)
{
    const struct vk_command_buffer_ops ops = {create_cb, destroy_cb, reset_cb};
    struct vk_device dev = {{vk_common_AllocateCommandBuffers, dispatch_reset}, &ops};
    struct vk_command_pool p = {.base.device = &dev, .command_buffer_ops = &ops};
    VkDevice device = vk_device_to_handle(&dev);
    VkCommandPool pool = (VkCommandPool)(void *)&p;
    VkCommandBuffer primary[256], secondary[32];
    VkCommandBufferAllocateInfo info = {.commandPool = pool, .commandBufferCount = ARRAY_SIZE(primary)};
    p.recycle_command_buffers = should_recycle_command_buffers(&dev);
    assert(p.recycle_command_buffers);
    list_inithead(&p.command_buffers);
    for (unsigned i = 0; i < 2; ++i) list_inithead(&p.free_command_buffers[i]);
    assert(!vk_common_AllocateCommandBuffers(device, &info, primary));
    info.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    info.commandBufferCount = ARRAY_SIZE(secondary);
    assert(!vk_common_AllocateCommandBuffers(device, &info, secondary));
    vk_common_FreeCommandBuffers(device, pool, 255, primary);
    vk_common_FreeCommandBuffers(device, pool, 32, secondary);
    assert(made == 288 && destroyed == 271 && recycled == 16 && resets == 16);
    assert(!vk_common_ResetCommandPool(device, pool, VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT));
    assert(resets == 17 && destroyed == 271);
    VkCommandBuffer nulls[2] = {0};
    vk_common_FreeCommandBuffers(device, pool, 2, nulls);
    assert(!vk_common_AllocateCommandBuffers(device, &info, secondary));
    assert(made == 312 && ((struct vk_command_buffer *)(void *)secondary[0])->level == info.level);
    vk_common_FreeCommandBuffers(device, pool, 32, secondary);
    vk_common_FreeCommandBuffers(device, pool, 1, primary + 255);
    assert(list_is_empty(&p.command_buffers));
    vk_common_TrimCommandPool(device, pool, 0);
    assert(made == destroyed);
    fail_after = made + 6;
    assert(vk_common_AllocateCommandBuffers(device, &info, secondary) == VK_ERROR_OUT_OF_HOST_MEMORY);
    for (unsigned i = 0; i < ARRAY_SIZE(secondary); ++i) assert(!secondary[i]);
    vk_command_pool_trim(&p, 0);
    assert(made == destroyed && list_is_empty(&p.command_buffers));
    return NULL;
}
static void check_pressure(void)
{
    const struct vk_command_buffer_ops ops = {create_cb, destroy_cb, reset_cb};
    struct vk_device dev = {{vk_common_AllocateCommandBuffers, dispatch_reset}, &ops};
    struct vk_command_pool p = {.base.device = &dev, .command_buffer_ops = &ops, .recycle_command_buffers = true};
    list_inithead(&p.command_buffers);
    for (unsigned i = 0; i < 2; ++i) list_inithead(&p.free_command_buffers[i]);
    VkDevice device = vk_device_to_handle(&dev);
    VkCommandPool pool = (VkCommandPool)(void *)&p;
    VkCommandBuffer handles[32];
    VkCommandBufferAllocateInfo info = {.commandPool = pool, .commandBufferCount = 32};
    assert(!vk_common_AllocateCommandBuffers(device, &info, handles));
    vk_common_FreeCommandBuffers(device, pool, 32, handles);
    assert(recycled == 32 && !destroyed);
    radv_ps5_cs_pressure = 1;
    for (unsigned pass = 1; pass <= 7; ++pass) {
        assert(!vk_common_ResetCommandPool(device, pool, 0));
        assert(destroyed == MIN2(pass * 4, 24u));
    }
    assert(vk_ps5_cmd_trim == 24 && !vk_ps5_cmd_drop);
    info.commandBufferCount = 8;
    assert(!vk_common_AllocateCommandBuffers(device, &info, handles) && made == 32);
    for (unsigned i = 0; i < 8; ++i)
        assert(((struct vk_command_buffer *)(void *)handles[i])->id == 32 - i);
    p.recycle_command_buffers = false;
    vk_common_FreeCommandBuffers(device, pool, 8, handles);
    assert(destroyed == made && !vk_ps5_cmd_drop);
    pthread_t threads[6];
    for (unsigned i = 0; i < ARRAY_SIZE(threads); ++i) assert(!pthread_create(&threads[i], NULL, test_pool, NULL));
    for (unsigned i = 0; i < ARRAY_SIZE(threads); ++i) assert(!pthread_join(threads[i], NULL));
    assert(vk_ps5_cmd_trim == 24 && vk_ps5_cmd_drop == ARRAY_SIZE(threads) * (271 + 24 + 1));
    puts("RADV pool storage passed pressure entry, bounded trim, reuse, levels, failures and six independent pools");
}
int main(void)
{
    check_arena();
    check_pressure();
    return 0;
}
