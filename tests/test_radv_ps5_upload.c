/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "radv_ps5_platform.h"

#define RADV_PS5 1
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define PAGE RADV_PS5_PAGE_BYTES
static uint64_t align64(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & -alignment; }

struct list_head { struct list_head *next, *prev; };
#include "types.inc"
_Static_assert(sizeof(struct radv_cmd_buffer_upload) == 48, "64-bit upload record size");
_Static_assert(offsetof(struct radv_cmd_buffer_upload, offset) == 8, "upload offset");
_Static_assert(offsetof(struct radv_cmd_buffer_upload, size) == 16, "upload size");
_Static_assert(offsetof(struct radv_cmd_buffer_upload, upload_bo) == 24, "BO pointer");
_Static_assert(offsetof(struct radv_cmd_buffer_upload, list) == 32, "lifetime chain");
static bool list_is_empty(const struct list_head *list) { return list->next == list; }
static void list_add(struct list_head *node, struct list_head *head)
{
    node->prev = head;
    node->next = head->next;
    head->next->prev = node;
    head->next = node;
}
typedef enum { VK_SUCCESS, VK_ERROR_OUT_OF_DEVICE_MEMORY = -2, VK_ERROR_OUT_OF_HOST_MEMORY = -1,
               VK_ERROR_DEVICE_LOST = -4 } VkResult;
enum { RADV_BO_PRIORITY_UPLOAD_BUFFER = 30, GFX10 = 10 };
enum { MAX_BIND_POINTS = 3, RADV_BUFFER_UPDATE_THRESHOLD = 1024, RADV_QUEUE_TRANSFER = 2, SI_CPDMA_ALIGNMENT = 32 };
typedef unsigned VkAddressCopyFlagsKHR;
struct radeon_winsys_bo { uint64_t size; uint8_t *bytes; bool reserve_upload; };
#define radv_ps5_bo(bo) (bo)
struct winsys { enum radeon_bo_domain (*cs_domain)(struct winsys *); };
struct radv_device { struct winsys *ws; };
struct radv_cmd_stream { unsigned *b; };
struct vk_command_buffer { unsigned base; VkResult status; };
struct radv_cmd_buffer {
    struct vk_command_buffer vk;
    struct radv_cmd_stream *cs;
    struct radv_cmd_buffer_upload upload;
    struct radeon_winsys_bo *gs_compute_heap, *gfx9_fence_bo_tmz, *gfx9_eop_bug_bo_tmz;
    uint64_t gfx9_fence_va, gfx9_eop_bug_va;
    struct {
        struct { struct { uint64_t va; } set; } push_set;
        uint64_t indirect_descriptor_sets_va;
    } descriptors[MAX_BIND_POINTS];
    unsigned qf;
};
static enum radeon_bo_domain domain(struct winsys *ws) { assert(ws); return RADEON_DOMAIN_GTT; }
static struct winsys ws = {domain};
static struct radv_device device = {&ws};
static unsigned registered, attempts, live, reports;
static unsigned radv_ps5_cs_pressure, destroyed, copies;
static uint64_t radv_ps5_upload_retired, radv_ps5_gs_retired;
static uint64_t sizes[12], limit;
static VkResult first_error;
static bool no_map, no_record, reserve_available;
static struct radv_device *radv_cmd_buffer_device(struct radv_cmd_buffer *cb) { assert(cb); return &device; }
static void vk_command_buffer_set_error(struct vk_command_buffer *vk, VkResult error)
{
    assert(!vk->status && error != VK_SUCCESS);
    vk->status = error;
}
static VkResult radv_bo_create(struct radv_device *d, unsigned *owner, uint64_t bytes, unsigned alignment,
                               enum radeon_bo_domain type, enum radeon_bo_flag flags, unsigned priority,
                               uint64_t replay, bool internal, struct radeon_winsys_bo **out)
{
    assert(d == &device && owner && alignment == 4096 && type == RADEON_DOMAIN_GTT);
    assert(flags == 0x143 && priority == RADV_BO_PRIORITY_UPLOAD_BUFFER && !replay && internal && !*out);
    assert(attempts < sizeof(sizes) / sizeof(*sizes));
    sizes[attempts++] = bytes;
    if (first_error) {
        VkResult error = first_error;
        first_error = VK_SUCCESS;
        return error;
    }
    const bool reserve = bytes > limit && bytes == PAGE && reserve_available;
    if (bytes > limit && !reserve) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    struct radeon_winsys_bo *bo = malloc(sizeof(*bo));
    assert(bo && bytes && !(bytes % PAGE));
    bo->size = bytes;
    bo->reserve_upload = reserve;
    if (reserve) reserve_available = false;
    bo->bytes = aligned_alloc(PAGE, bytes);
    assert(bo->bytes);
    ++live;
    *out = bo;
    return VK_SUCCESS;
}
static void radv_bo_destroy(struct radv_device *d, unsigned *owner, struct radeon_winsys_bo *bo)
{
    assert(d == &device && owner && live && bo);
    if (bo->reserve_upload) {
        assert(!reserve_available);
        reserve_available = true;
    }
    free(bo->bytes);
    free(bo);
    --live;
}
static void radv_cs_add_buffer(struct winsys *w, unsigned *count, struct radeon_winsys_bo *bo)
{
    assert(w == &ws && count == &registered && bo && bo->bytes);
    ++*count;
}
static uint8_t *radv_buffer_map(struct winsys *w, struct radeon_winsys_bo *bo)
{
    assert(w == &ws && bo);
    return no_map ? NULL : bo->bytes;
}
static void radv_rmv_log_command_buffer_bo_create(struct radv_device *d, struct radeon_winsys_bo *bo,
                                                  unsigned offset, uint64_t bytes, unsigned flags)
{
    assert(d == &device && bo->size == bytes && !offset && !flags && registered == reports + 1);
    ++reports;
}
static void radv_rmv_log_command_buffer_bo_destroy(struct radv_device *d, struct radeon_winsys_bo *bo)
{
    assert(d == &device && bo && bo->bytes && destroyed < reports);
    ++destroyed;
}
static uint64_t radv_buffer_get_va(struct radeon_winsys_bo *bo)
{
    assert(bo && bo->bytes);
    return (uintptr_t)bo->bytes;
}
#define radv_update_memory_cp(cb, va, src, n) abort()
#define radv_get_copy_flags_from_bo(bo) ((unsigned)!!(bo))
#define radv_copy_memory(cb, src, dst, n, sf, df) do { \
    assert((cb) && (src) && (dst) && (n) && (sf) && !(df)); ++copies; \
} while (0)
#define radv_cp_dma_prepare(cb, n, m, flags) do { assert((cb) && (n) == (m)); *(flags) = 1; } while (0)
#define radv_emit_cp_dma(cb, src, dst, n, flags) do { \
    assert((cb) && (src) && (dst) && (n) && (flags)); ++copies; \
} while (0)
#define malloc(n) (no_record ? NULL : malloc(n))
#define PC5_WS(owner, op) ((owner)->op)
#include "upload.inc"
#undef malloc

static struct radv_cmd_stream stream = {&registered};
static void init(struct radv_cmd_buffer *cb)
{
    assert(!live);
    *cb = (struct radv_cmd_buffer){.cs = &stream};
    cb->upload.list.next = cb->upload.list.prev = &cb->upload.list;
    registered = reports = attempts = destroyed = copies = 0;
    radv_ps5_cs_pressure = 0;
    radv_ps5_upload_retired = radv_ps5_gs_retired = 0;
    no_map = no_record = reserve_available = false;
    limit = 16 * PAGE;
}
static void finish(struct radv_cmd_buffer *cb)
{
    assert(live + destroyed == registered && registered == reports);
    struct list_head *head = &cb->upload.list;
    while (head->next != head) {
        struct radv_cmd_buffer_upload *old =
            (void *)((char *)head->next - offsetof(struct radv_cmd_buffer_upload, list));
        head->next = old->list.next;
        radv_bo_destroy(&device, &cb->vk.base, old->upload_bo);
        free(old);
    }
    if (cb->upload.upload_bo) radv_bo_destroy(&device, &cb->vk.base, cb->upload.upload_bo);
    assert(!live);
}
static void growth(void)
{
    struct radv_cmd_buffer cb;
    unsigned offset;
    void *first, *second, *third;
    init(&cb);
    assert(radv_cmd_buffer_upload_alloc_aligned(&cb, 4 * PAGE, 256, &offset, &first) && !offset);
    memset(first, 0x57, 4 * PAGE);
    limit = 2 * PAGE;
    /* Growth to 128 KiB fails. The required 16 KiB + 4 bytes need two pages. */
    assert(radv_cmd_buffer_upload_alloc_aligned(&cb, PAGE + 4, 256, &offset, &second) && !offset);
    assert(attempts == 3 && sizes[1] == 8 * PAGE && sizes[2] == 2 * PAGE && live == 2);
    assert(!cb.vk.status && cb.upload.offset == PAGE + 4 && cb.upload.size == 2 * PAGE);
    memset(second, 0x23, PAGE + 4);
    assert(radv_cmd_buffer_upload_alloc_aligned(&cb, 252, 256, &offset, &third));
    assert(offset == PAGE + 256 && third == (uint8_t *)second + offset && !((uintptr_t)third % 256) && attempts == 3);
    uint32_t sentinel = 0x42ab25de;
    assert(radv_cmd_buffer_upload_data(&cb, 4, &sentinel, &offset));
    assert(!memcmp((uint8_t *)second + offset, &sentinel, 4));
    assert(radv_cmd_buffer_upload_alloc(&cb, 2 * PAGE - cb.upload.offset, &offset, NULL));
    limit = PAGE;
    assert(radv_cmd_buffer_upload_alloc(&cb, 4, &offset, NULL) && !offset);
    assert(sizes[3] == 4 * PAGE && sizes[4] == PAGE && live == 3);
    for (unsigned i = 0; i < 4 * PAGE; ++i) assert(((uint8_t *)first)[i] == 0x57);
    for (unsigned i = 0; i < PAGE + 4; ++i) assert(((uint8_t *)second)[i] == 0x23);
    finish(&cb);
}
static void failures(void)
{
    for (unsigned i = 0; i < 6; ++i) {
        struct radv_cmd_buffer cb;
        unsigned offset;
        void *ptr;
        init(&cb);
        assert(radv_cmd_buffer_upload_alloc(&cb, PAGE, &offset, &ptr));
        memset(ptr, 0x87, PAGE);
        struct radv_cmd_buffer_upload before = cb.upload;
        if (i == 0 || i == 1) limit = 0;
        if (i == 2) first_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        if (i == 3) first_error = VK_ERROR_DEVICE_LOST;
        if (i == 4) no_map = true;
        if (i == 5) no_record = true;
        offset = 91;
        ptr = &offset;
        assert(!radv_cmd_buffer_upload_alloc(&cb, i == 1 ? PAGE + 4 : 4, &offset, &ptr));
        assert(attempts == (i ? 2u : 3u) && live == 1 && registered == 1);
        assert(cb.vk.status == (i == 2 || i == 5 ? VK_ERROR_OUT_OF_HOST_MEMORY :
                                i == 3 ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_DEVICE_MEMORY));
        assert(offset == 91 && ptr == &offset && cb.upload.upload_bo == before.upload_bo);
        assert(cb.upload.offset == before.offset && cb.upload.map == before.map && cb.upload.size == before.size);
        assert(cb.upload.map[PAGE-1] == 0x87 && cb.upload.list.next == &cb.upload.list);
        finish(&cb);
    }
}
static void bounds(void)
{
    struct radv_cmd_buffer cb;
    unsigned offset = 42;
    init(&cb);
    /* Narrowing before alignment or addition would alias the start of the BO. */
    cb.upload.offset = UINT32_MAX - 3;
    cb.upload.size = UINT32_MAX - 3;
    assert(radv_cmd_buffer_upload_alloc_aligned(&cb, 64, 256, &offset, NULL));
    assert(!offset && attempts == 1 && sizes[0] == PAGE && cb.upload.offset == 64);
    assert(!radv_cmd_buffer_upload_alloc(&cb, UINT32_MAX - 3, &offset, NULL));
    assert(attempts == 1 && cb.vk.status == VK_ERROR_OUT_OF_DEVICE_MEMORY && cb.upload.offset == 64);
    finish(&cb);
}

static void repeat_reset(struct radv_cmd_buffer *cb, unsigned used, unsigned iterations)
{
    for (unsigned n = 0; n < iterations; ++n) {
        assert(used <= cb->upload.size);
        cb->upload.offset = used;
        radv_ps5_reset_storage(cb);
        cb->upload.offset = 0;
    }
}

static void cold_resets(void)
{
    struct radv_cmd_buffer cb;
    const unsigned large = 16 * PAGE;
    unsigned at;
    void *ptr;
    init(&cb);
    assert(radv_cmd_buffer_upload_alloc(&cb, large, &at, &ptr));
    memset(ptr, 0xfa, large);
    repeat_reset(&cb, 4, 1000);
    assert(!cb.upload.ps5_upload_idle && live == 1 && !destroyed);
    radv_ps5_cs_pressure = 1;
    for (unsigned n = 0; n < 100; ++n) {
        repeat_reset(&cb, PAGE, 31);
        repeat_reset(&cb, PAGE + 4, 1);
    }
    assert(!cb.upload.ps5_upload_idle && live == 1 && !destroyed);
    repeat_reset(&cb, PAGE, 31);
    assert(cb.upload.map == ptr && cb.upload.map[large - 1] == 0xfa && live == 1);
    cb.descriptors[0].push_set.set.va = cb.descriptors[1].indirect_descriptor_sets_va = 44;
    cb.gfx9_fence_va = cb.gfx9_eop_bug_va = 81;
    cb.gfx9_fence_bo_tmz = (void *)&cb;
    repeat_reset(&cb, PAGE, 1);
    assert(!cb.upload.map && !cb.upload.upload_bo && !cb.upload.size && !cb.upload.offset);
    assert(!cb.descriptors[0].push_set.set.va && !cb.descriptors[1].indirect_descriptor_sets_va);
    assert(cb.gfx9_fence_va == 81 && !cb.gfx9_eop_bug_va && list_is_empty(&cb.upload.list));
    assert(!live && attempts == 1 && destroyed == 1 && radv_ps5_upload_retired == large);
    /* Same pressure episode: even a large regrowth must remain reusable. */
    assert(radv_cmd_buffer_upload_alloc(&cb, large, &at, &ptr));
    repeat_reset(&cb, 0, 10000);
    assert(attempts == 2 && destroyed == 1 && live == 1);
    radv_ps5_cs_pressure = 0;
    repeat_reset(&cb, 0, 1);
    radv_ps5_cs_pressure = 1;
    repeat_reset(&cb, 0, 32);
    assert(!live && destroyed == 2 && radv_ps5_upload_retired == 2 * large);
    assert(radv_cmd_buffer_upload_alloc(&cb, 0, &at, &ptr));
    assert(!at && ptr && cb.upload.size == PAGE && cb.upload.offset == 0);
    repeat_reset(&cb, 0, 512);
    assert(live == 1 && attempts == 3 && destroyed == 2);
    finish(&cb);

    /* The low offset of a newly doubled BO hides a full precursor. */
    init(&cb);
    assert(radv_cmd_buffer_upload_alloc(&cb, large / 2, &at, &ptr));
    assert(radv_cmd_buffer_upload_alloc(&cb, 4, &at, &ptr));
    assert(cb.upload.size == large && cb.upload.offset == 4 && live == 2);
    radv_ps5_cs_pressure = 1;
    cb.upload.ps5_upload_idle = 31;
    radv_ps5_reset_storage(&cb);
    assert(!cb.upload.ps5_upload_idle && live == 2 && !destroyed);
    finish(&cb);
}

static void geometry_resets(void)
{
    struct radv_cmd_buffer cb;
    init(&cb);
    radv_ps5_cs_pressure = 1;
    cb.gs_compute_heap = calloc(1, sizeof(*cb.gs_compute_heap));
    assert(cb.gs_compute_heap);
    cb.gs_compute_heap->size = 64u << 20;
    ++live;
    repeat_reset(&cb, 0, 31);
    cb.upload.ps5_gs_used = true;
    repeat_reset(&cb, 0, 1);
    assert(!cb.upload.ps5_gs_idle && !cb.upload.ps5_gs_used && live == 1);
    repeat_reset(&cb, 0, 31);
    assert(cb.gs_compute_heap && live == 1);
    repeat_reset(&cb, 0, 1);
    assert(!cb.gs_compute_heap && !live && !destroyed && radv_ps5_gs_retired == 64u << 20);
    finish(&cb);
}

/* R104 sent an 80-byte upload past a full hardware page. The
 * speculative 32768-byte BO and required 16384-byte BO both failed. */
static void reserve_reset(void)
{
    struct radv_cmd_buffer cb;
    unsigned offset;
    void *p, *old;
    for (unsigned mode = 0; mode < 5; ++mode) {
        init(&cb);
        assert(radv_cmd_buffer_upload_alloc(&cb, PAGE, &offset, &old));
        memset(old, 0x91, PAGE);
        limit = 0;
        reserve_available = true;
        no_map = mode == 2;
        no_record = mode == 3;
        const bool success = mode != 2 && mode != 3;
        assert(radv_cmd_buffer_upload_alloc(&cb, 80, &offset, &p) == success);
        assert(attempts == 3 && sizes[1] == 32768 && sizes[2] == 16384);
        assert(((uint8_t *)old)[PAGE - 1] == 0x91);
        if (!success) {
            assert(reserve_available && !cb.upload.ps5_upload_reserved && cb.upload.map == old);
            assert(live == 1 && cb.vk.status && list_is_empty(&cb.upload.list));
        } else {
            assert(!reserve_available && cb.upload.ps5_upload_reserved && !offset && cb.upload.map == p);
            assert(!cb.vk.status && live == 2 && !list_is_empty(&cb.upload.list));
            if (mode == 4) {
                limit = 2 * PAGE;
                assert(radv_cmd_buffer_upload_alloc(&cb, PAGE, &offset, &p));
                assert(!cb.upload.ps5_upload_reserved && !reserve_available && live == 3);
                radv_ps5_reset_storage(&cb);
                assert(!destroyed && !reserve_available && cb.upload.size == 2 * PAGE);
            } else {
                radv_ps5_cs_pressure = mode;
                cb.descriptors[0].push_set.set.va = cb.gfx9_fence_va = 123;
                radv_ps5_reset_storage(&cb);
                assert(!cb.upload.upload_bo && !cb.upload.map && !cb.upload.size && !cb.upload.offset);
                assert(!cb.descriptors[0].push_set.set.va && !cb.gfx9_fence_va);
                assert(!cb.upload.ps5_upload_reserved && reserve_available && live == 1 && destroyed == 1);
                radv_ps5_reset_storage(&cb);
                assert(destroyed == 1 && radv_ps5_upload_retired == PAGE);
            }
        }
        finish(&cb);
        assert(reserve_available);
    }
    puts("R104 80-byte growth, reserve reset at both pressure levels, failure and chained release passed");
}

static void failed_first_upload(void)
{
    struct radv_cmd_buffer cb;
    uint32_t data = 7;
    for (unsigned i = 0; i < 2; ++i) {
        init(&cb);
        cb.qf = RADV_QUEUE_TRANSFER;
        limit = 0;
        if (i) radv_update_memory(&cb, 4, sizeof(data), &data, 0);
        else radv_cp_dma_realign_engine(&cb, 16);
        assert(cb.vk.status == VK_ERROR_OUT_OF_DEVICE_MEMORY && !copies && !live);
        finish(&cb);
    }
    init(&cb);
    cb.qf = RADV_QUEUE_TRANSFER;
    radv_update_memory(&cb, 4, sizeof(data), &data, 0);
    radv_cp_dma_realign_engine(&cb, 16);
    assert(!cb.vk.status && copies == 2 && live == 1);
    finish(&cb);
}

int main(void)
{
    growth();
    failures();
    bounds();
    cold_resets();
    geometry_resets();
    reserve_reset();
    failed_first_upload();
    puts("RADV PS5 uploads passed growth, failures, layout, idle reset, GS retirement and 10000 protected resets");
}
