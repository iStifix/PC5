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
struct radeon_winsys_bo { uint64_t size; uint8_t *bytes; };
struct winsys { enum radeon_bo_domain (*cs_domain)(struct winsys *); };
struct radv_device { struct winsys *ws; };
struct radv_cmd_stream { unsigned *b; };
struct vk_command_buffer { unsigned base; VkResult status; };
struct radv_cmd_buffer {
    struct vk_command_buffer vk;
    struct radv_cmd_stream *cs;
    struct radv_cmd_buffer_upload upload;
};
static enum radeon_bo_domain domain(struct winsys *ws) { assert(ws); return RADEON_DOMAIN_GTT; }
static struct winsys ws = {domain};
static struct radv_device device = {&ws};
static unsigned registered, attempts, live, reports;
static uint64_t sizes[12], limit;
static VkResult first_error;
static bool no_map, no_record;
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
    if (bytes > limit) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    struct radeon_winsys_bo *bo = malloc(sizeof(*bo));
    assert(bo && bytes && !(bytes % PAGE));
    bo->size = bytes;
    bo->bytes = aligned_alloc(PAGE, bytes);
    assert(bo->bytes);
    ++live;
    *out = bo;
    return VK_SUCCESS;
}
static void radv_bo_destroy(struct radv_device *d, unsigned *owner, struct radeon_winsys_bo *bo)
{
    assert(d == &device && owner && live && bo);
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
#define malloc(n) (no_record ? NULL : malloc(n))
#include "upload.inc"
#undef malloc

static struct radv_cmd_stream stream = {&registered};
static void init(struct radv_cmd_buffer *cb)
{
    assert(!live);
    *cb = (struct radv_cmd_buffer){.cs = &stream};
    cb->upload.list.next = cb->upload.list.prev = &cb->upload.list;
    registered = reports = attempts = 0;
    no_map = no_record = false;
    limit = 16 * PAGE;
}
static void finish(struct radv_cmd_buffer *cb)
{
    assert(live == registered && registered == reports);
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

int main(void)
{
    growth();
    failures();
    bounds();
    puts("RADV PS5 uploads passed growth fallback, page tails, alignment, ownership, failures and overflow");
}
