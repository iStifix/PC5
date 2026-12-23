/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define p_atomic_read(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define p_atomic_set(p,v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#define p_atomic_add(p,v) ((void)__atomic_fetch_add((p), (v), __ATOMIC_ACQ_REL))
#define p_atomic_inc(p) p_atomic_add((p),1)
#define p_atomic_inc_return(p) __atomic_add_fetch((p), 1, __ATOMIC_ACQ_REL)
#define OS_TIMEOUT_INFINITE UINT64_MAX
#define RADV_PS5_PAGE_BYTES UINT64_C(16384)
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define MIN2(x,y) ((x)<(y)?(x):(y))
static uint64_t now, available;
static int64_t radv_ps5_monotonic_ns(void) { return (int64_t)now; }
static uint64_t radv_ps5_memory_available_bytes(void) { return available; }
#include "domains.inc"
typedef enum { VK_SUCCESS, VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY,
               VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS } VkResult;
struct radv_ps5_queue {
    pthread_mutex_t reclaim_lock;
    struct radv_ps5_bo *reclaim_head, *reclaim_tail;
    uint64_t reclaim_first, completed_seq, submitted_seq;
    struct radv_ps5_bo *ready[64];
    uint64_t ready_bytes, ready_large_bytes, ready_limit, ready_check, ready_hits, ready_misses, ready_reused_bytes;
    uint64_t window_pages, window_maps, window_fallbacks, window_other;
    struct radv_ps5_slab *window_partial, *window_idle;
    uint64_t window_idle_bytes;
    struct radv_ps5_slab *upload_reserve;
    uint64_t pressure_epoch, upload_hits;
    bool upload_charging, upload_draining;
    bool lost;
};
struct radeon_winsys { int id; };
struct radv_ps5_winsys {
    struct radeon_winsys base;
    struct radv_ps5_queue *queue;
    uint64_t allocated_vram, allocated_gtt;
};
struct radeon_winsys_bo {
    uint64_t va, size, obj_id;
    bool is_local, use_global_list;
    enum radeon_bo_domain initial_domain;
};
struct radv_ps5_block { int64_t physical; uint64_t end; };
struct radv_ps5_memory {
    void *cpu;
    uint64_t bytes;
    int64_t physical;
    struct radv_ps5_block *blocks;
    uint32_t block_count;
};
static unsigned next_flex_pages;
struct radv_ps5_bo {
    struct radeon_winsys_bo base;
    struct radv_ps5_winsys *ws;
    struct radv_ps5_memory memory;
    enum radeon_bo_flag flags;
    void *placed;
    bool sparse, imported, reusable, reserve_upload;
    struct radv_ps5_slab *slab;
    struct radv_ps5_bo *reclaim_next;
    uint64_t reclaim_seq;
};
#define radv_ps5_bo(p) ((struct radv_ps5_bo *)(p))
#define radv_ps5_winsys(p) ((struct radv_ps5_winsys *)(p))
static struct radv_ps5_queue q = {.reclaim_lock = PTHREAD_MUTEX_INITIALIZER};
static struct radv_ps5_queue *radv_ps5_queue_peek(void) { return &q; }
static struct radv_ps5_winsys ws = {.queue = &q};
static _Thread_local unsigned locked, acquisitions;
static _Thread_local bool submit_at_lock;
static unsigned fail, attempts, released, sparse, waits, unmaps;
static bool trim_at_map;
void radv_ps5_trim_buffers(struct radv_ps5_queue *);
static uint64_t budget, marker_limit = UINT64_MAX, waited_for;
extern uint64_t radv_ps5_allocated_bytes;
static void simple_mtx_lock(pthread_mutex_t *m)
{
    assert(!locked && !pthread_mutex_lock(m));
    if (submit_at_lock) {
        p_atomic_inc(&q.submitted_seq);
        submit_at_lock = false;
    }
    locked++;
    acquisitions++;
}
static void simple_mtx_unlock(pthread_mutex_t *m) { assert(locked && !pthread_mutex_unlock(m)); locked--; }
static bool radv_ps5_queue_wait_seq(struct radv_ps5_queue *queue, uint64_t seq, uint64_t timeout)
{
    assert(!locked && seq <= queue->submitted_seq);
    assert(timeout > now && timeout - now <= UINT64_C(50000000));
    waited_for = seq;
    waits++;
    if (queue->lost) return false;
    if (seq > marker_limit) {
        assert(marker_limit >= queue->completed_seq);
        queue->completed_seq = marker_limit;
        now = timeout;
        return false;
    }
    queue->completed_seq = seq;
    return true;
}
static bool radv_ps5_memory_alloc(uint64_t size, unsigned align, bool window, struct radv_ps5_memory *mem)
{
    (void)align;
    assert(!locked);
    p_atomic_add(&attempts, 1);
    if (fail) { fail--; return false; }
    mem->bytes = (size + RADV_PS5_PAGE_BYTES - 1) & ~(RADV_PS5_PAGE_BYTES - 1);
    if (budget && mem->bytes + p_atomic_read(&radv_ps5_allocated_bytes) > budget)
        return false;
    if (trim_at_map) {
        assert(q.upload_charging && !q.upload_reserve);
        trim_at_map = false;
        const uint64_t deadline = q.ready_check;
        radv_ps5_trim_buffers(&q);
        assert(q.ready_check == deadline);
    }
    mem->cpu = aligned_alloc(window ? RADV_PS5_PAGE_BYTES : 64, mem->bytes);
    mem->physical = window ? 65536 : 0;
    if (next_flex_pages) {
        const uint64_t flex = next_flex_pages * RADV_PS5_PAGE_BYTES;
        assert(mem->cpu && !window && flex <= mem->bytes);
        next_flex_pages = 0;
        mem->physical = -1;
        mem->block_count = flex == mem->bytes ? 1 : 2;
        mem->blocks = calloc(mem->block_count, sizeof(*mem->blocks));
        assert(mem->blocks);
        if (mem->block_count == 2) mem->blocks[0].end = mem->bytes - flex;
        mem->blocks[mem->block_count - 1] = (struct radv_ps5_block){-1, mem->bytes};
    }
    return !!mem->cpu;
}
static bool radv_ps5_memory_alloc_replayable(uint64_t size, unsigned align, bool window,
                                            uint64_t va, struct radv_ps5_memory *mem)
{
    (void)va;
    return radv_ps5_memory_alloc(size, align, window, mem);
}
static bool radv_ps5_vrange_reserve(uint64_t size, bool window, bool replayable, uint64_t va,
                                   struct radv_ps5_memory *mem)
{
    (void)replayable;
    return radv_ps5_memory_alloc_replayable(size, 0, window, va, mem);
}
static void radv_ps5_memory_free(struct radv_ps5_memory *mem)
{
    assert(!locked && mem->cpu);
    free(mem->cpu);
    free(mem->blocks);
    *mem = (struct radv_ps5_memory){.physical = -1};
    p_atomic_add(&released, 1);
}
static void radv_ps5_vrange_release(struct radv_ps5_memory *mem)
{
    assert(!locked);
    free(mem->cpu);
    p_atomic_add(&sparse, 1);
}
static void radv_ps5_cpu_flush(void *p, uint64_t size) { assert(p && size); }
static void radv_ps5_memory_unmap_at(void *p, uint64_t bytes, bool keep)
{
    assert(!locked && p && bytes == RADV_PS5_PAGE_BYTES && !keep);
    unmaps++;
}
#define PC5_TEST_STREAM_CLEAR
#define PC5_TEST_BO_USAGE
#define PC5_TEST_UPLOAD_RESERVE
#include "buffers.inc"

static void expect_usage(uint64_t held, uint64_t flex, uint64_t direct_only, uint64_t window, uint64_t other)
{
    struct radv_ps5_usage u;
    assert(radv_ps5_usage_read(&u));
    assert(u.driver == held * RADV_PS5_PAGE_BYTES && u.driver == radv_ps5_allocated_bytes);
    assert(u.flex == flex * RADV_PS5_PAGE_BYTES && u.flex + u.direct == u.driver);
    assert(u.required == direct_only * RADV_PS5_PAGE_BYTES && u.window == window * RADV_PS5_PAGE_BYTES);
    assert(u.other == other * RADV_PS5_PAGE_BYTES);
    assert(u.retained == (held - direct_only - window - other) * RADV_PS5_PAGE_BYTES);
}

static void page_clear(void)
{
    unsigned char *p = aligned_alloc(64, RADV_PS5_PAGE_BYTES + 128);
    assert(p);
    for (int offset = 64; offset <= 65; offset++) {
        for (int trim = 0; trim <= 1; trim++) {
            size_t bytes = RADV_PS5_PAGE_BYTES - trim;
            memset(p, 0xa7, RADV_PS5_PAGE_BYTES + 128);
            radv_ps5_clear_range(p + offset, bytes, true);
            for (size_t i = 0; i < RADV_PS5_PAGE_BYTES + 128; i++)
                assert(p[i] == (i >= (size_t)offset && i < offset + bytes ? 0 : 0xa7));
        }
    }
    free(p);
}

static struct radeon_winsys_bo *create(unsigned flags)
{
    struct radeon_winsys_bo *obj;
    assert(radv_ps5_buffer_create(&ws.base, 64, 64, RADEON_DOMAIN_GTT, flags, 0, 0, &obj) == VK_SUCCESS);
    return obj;
}
static void *producer(void *unused)
{
    for (unsigned i = 0; i < 4096; i++)
        radv_ps5_buffer_destroy(&ws.base, create(0));
    return unused;
}
static void *collector(void *unused)
{
    for (unsigned i = 0; i < 4096; i++) radv_ps5_collect_buffers(&q);
    return unused;
}
static void lifetime(void)
{
    q.completed_seq = UINT32_MAX - 1;
    q.submitted_seq = UINT32_MAX;
    struct radeon_winsys_bo *a = create(0);
    radv_ps5_bo(a)->placed = &q;
    radv_ps5_buffer_destroy(&ws.base, a);
    ++q.submitted_seq;
    radv_ps5_buffer_destroy(&ws.base, create(RADEON_FLAG_VIRTUAL));
    assert(!released && !sparse && unmaps == 1 && !ws.allocated_gtt && radv_ps5_allocated_bytes == RADV_PS5_PAGE_BYTES);
    ++q.completed_seq;
    radv_ps5_collect_buffers(&q);
    assert(released == 1 && !sparse && !radv_ps5_allocated_bytes && q.reclaim_first == q.submitted_seq);
    fail = 1;
    struct radeon_winsys_bo *b;
    /* A sparse reservation cannot supply physical storage. */
    assert(radv_ps5_buffer_create(&ws.base, 64, 64, RADEON_DOMAIN_GTT, RADEON_FLAG_REPLAYABLE, 0, 0, &b) ==
           VK_ERROR_OUT_OF_DEVICE_MEMORY);
    assert(!b && attempts == 3 && !waits && !sparse && q.reclaim_head);
    fail = 1;
    radv_ps5_buffer_destroy(&ws.base, create(RADEON_FLAG_VIRTUAL));
    assert(attempts == 5 && waits == 1 && sparse == 2 && !q.reclaim_head && !q.reclaim_tail);
    b = create(RADEON_FLAG_REPLAYABLE);
    ++q.submitted_seq;
    radv_ps5_buffer_destroy(&ws.base, b);
    q.lost = true;
    fail = 1;
    assert(radv_ps5_buffer_create(&ws.base, 64, 64, RADEON_DOMAIN_GTT, 0, 0, 0, &b) ==
           VK_ERROR_OUT_OF_DEVICE_MEMORY);
    assert(!b && waits == 1 && released == 1 && q.reclaim_head && radv_ps5_allocated_bytes == RADV_PS5_PAGE_BYTES);
    /* A lost queue is not evidence of completion. Advance the simulated marker separately. */
    q.completed_seq = q.submitted_seq;
    radv_ps5_collect_buffers(&q);
    q.lost = false;
    assert(released == 2 && !q.reclaim_first);
    struct radv_ps5_bo *host = calloc(1, sizeof(*host));
    host->imported = true;
    host->memory.cpu = &q;
    host->memory.bytes = RADV_PS5_PAGE_BYTES;
    radv_ps5_buffer_destroy(&ws.base, &host->base);
    expect_usage(0, 0, 0, 0, 0);
    assert(released == 2);
    ++q.submitted_seq;
    pthread_t t[4];
    for (unsigned i = 0; i < 4; ++i) assert(!pthread_create(&t[i], NULL, producer, NULL));
    for (unsigned i = 0; i < 4; ++i) assert(!pthread_join(t[i], NULL));
    assert(released == 2 && radv_ps5_allocated_bytes == 4 * 4096 * RADV_PS5_PAGE_BYTES);
    expect_usage(4 * 4096, 0, 0, 0, 0);
    q.completed_seq = q.submitted_seq;
    for (unsigned i = 0; i < 4; ++i) assert(!pthread_create(&t[i], NULL, collector, NULL));
    for (unsigned i = 0; i < 4; ++i) assert(!pthread_join(t[i], NULL));
    assert(released == 2 + 4 * 4096 && !radv_ps5_allocated_bytes && !q.reclaim_first);
    expect_usage(0, 0, 0, 0, 0);
    assert(!q.reclaim_head && !q.reclaim_tail && !ws.allocated_gtt);
}

static void reuse(void)
{
    enum { N = 800 };
    struct radeon_winsys_bo *batch[N];
    available = UINT64_C(1800) << 20;
    now += RADV_PS5_READY_CHECK_NS;
    const unsigned before = attempts;
    for (unsigned pass = 0; pass < 6; ++pass) {
        ++q.submitted_seq;
        for (unsigned i = 0; i < N; ++i) {
            batch[i] = create(0);
            unsigned char *p = radv_ps5_bo(batch[i])->memory.cpu;
            assert(!p[0] && !p[63]);
            p[0] = p[63] = 99;
        }
        for (unsigned i = 0; i < N; ++i) radv_ps5_buffer_destroy(&ws.base, batch[i]);
        assert(!q.ready_bytes && q.reclaim_first && !ws.allocated_gtt);
        q.completed_seq = q.submitted_seq;
        radv_ps5_collect_buffers(&q);
        assert(q.ready_bytes == N * RADV_PS5_PAGE_BYTES && radv_ps5_allocated_bytes == q.ready_bytes);
    }
    assert(attempts - before == N && q.ready_hits == 5 * N);
    printf("RADV reuse: %d creates, %u backing allocations, %llu hits\n", N * 6,
           attempts - before, (unsigned long long)q.ready_hits);
    uint64_t kept = q.ready_bytes;
    unsigned excluded[] = {RADEON_FLAG_VIRTUAL, RADEON_FLAG_32BIT, RADEON_FLAG_REPLAYABLE,
                           RADEON_FLAG_ENCRYPTED, RADEON_FLAG_IMPLICIT_SYNC, RADEON_FLAG_VM_PAD_1PAGE};
    for (unsigned i = 0; i < ARRAY_SIZE(excluded); ++i) {
        radv_ps5_buffer_destroy(&ws.base, create(excluded[i]));
        assert(q.ready_bytes == kept);
    }
    /* Incompatible alignment and size require new backing. */
    for (unsigned i = 0; i < 4; ++i) {
        struct radv_ps5_bo *p = q.ready[0];
        for (unsigned j = 0; j < i; ++j) p = p->reclaim_next;
        p->memory.physical = 64;
    }
    assert(!radv_ps5_take_buffer(&q, 64, 4096));
    assert(!radv_ps5_take_buffer(&q, RADV_PS5_PAGE_BYTES + 1, 64));
    fail = 1;
    radv_ps5_buffer_destroy(&ws.base, create(RADEON_FLAG_REPLAYABLE));
    assert(!q.ready_bytes && !radv_ps5_allocated_bytes);
    now += RADV_PS5_READY_CHECK_NS;
    radv_ps5_buffer_destroy(&ws.base, create(0));
    assert(q.ready_bytes == RADV_PS5_PAGE_BYTES);
    available = 128 << 20;
    now += RADV_PS5_READY_CHECK_NS;
    radv_ps5_buffer_destroy(&ws.base, create(0));
    assert(!q.ready_limit && !q.ready_bytes && !radv_ps5_allocated_bytes);
}

#define PRIVATE_WINDOW (RADEON_FLAG_32BIT | RADEON_FLAG_NO_INTERPROCESS_SHARING)

static struct radeon_winsys_bo *upload(void)
{
    struct radeon_winsys_bo *obj;
    assert(radv_ps5_buffer_create(&ws.base, RADV_PS5_PAGE_BYTES, 4096, RADEON_DOMAIN_GTT, PRIVATE_WINDOW,
                                  RADV_BO_PRIORITY_UPLOAD_BUFFER, 0, &obj) == VK_SUCCESS);
    return obj;
}

static void *page_worker(void *unused)
{
    for (unsigned i = 0; i < 1024; ++i) {
        struct radeon_winsys_bo *obj = upload();
        uint8_t *p = radv_ps5_bo(obj)->memory.cpu;
        assert(!p[0] && !p[16383]);
        p[0] = p[16383] = 17;
        radv_ps5_buffer_destroy(&ws.base, obj);
    }
    return unused;
}

static void window_pages(void)
{
    enum { N = 652, M = (N + 63) / 64 };
    struct radeon_winsys_bo *batch[N], *other;
    available = UINT64_C(1800) << 20;
    now += RADV_PS5_READY_CHECK_NS;
    const unsigned before = attempts;
    uint64_t last_id = 0;
    for (unsigned pass = 0; pass < 6; ++pass) {
        ++q.submitted_seq;
        for (unsigned i = 0; i < N; ++i) {
            batch[i] = upload();
            struct radv_ps5_bo *bo = radv_ps5_bo(batch[i]);
            assert(bo->slab && !bo->reusable && bo->base.obj_id > last_id);
            last_id = bo->base.obj_id;
            assert(bo->base.va % RADV_PS5_PAGE_BYTES == 0 && bo->memory.bytes == RADV_PS5_PAGE_BYTES);
            assert(bo->memory.physical - bo->slab->backing.physical ==
                   (uint8_t *)bo->memory.cpu - (uint8_t *)bo->slab->backing.cpu);
            uint8_t *p = bo->memory.cpu;
            assert(!p[0] && !p[16383]);
            p[0] = p[16383] = 99;
        }
        assert(ws.allocated_gtt == N * RADV_PS5_PAGE_BYTES && !q.ready_bytes);
        expect_usage(M * 64, 0, 0, N, 0);
        for (unsigned i = 0; i < N; ++i) radv_ps5_buffer_destroy(&ws.base, batch[i]);
        assert(!q.window_idle && q.reclaim_first && !ws.allocated_gtt);
        other = upload();
        for (unsigned i = 0; i < N; ++i) {
            assert(other->va != batch[i]->va);
            assert(*(uint8_t *)radv_ps5_bo(batch[i])->memory.cpu == 99);
        }
        radv_ps5_buffer_destroy(&ws.base, other);
        q.completed_seq = q.submitted_seq;
        radv_ps5_collect_buffers(&q);
        assert(q.ready_bytes == M * RADV_PS5_SLAB_BYTES && q.ready_bytes == radv_ps5_allocated_bytes);
        assert(!q.ready[0] && !q.window_partial && q.window_idle_bytes == q.ready_bytes);
    }
    assert(attempts - before == M && q.window_maps == M && q.window_pages == 6 * (N + 1));
    uint64_t created, pages, maps, fallbacks, other_count, submits;
    assert(radv_ps5_buffer_counts(&created, &pages, &maps, &fallbacks, &other_count, &submits));
    assert(created == last_id + 1 && pages == q.window_pages && maps == M && !fallbacks &&
           other_count == q.window_other && submits == q.submitted_seq);
    printf("RADV window: %llu creates, %u direct mappings, including in-flight probes\n",
           (unsigned long long)q.window_pages, attempts - before);
    pthread_t workers[4];
    for (unsigned i = 0; i < 4; ++i) assert(!pthread_create(&workers[i], NULL, page_worker, NULL));
    for (unsigned i = 0; i < 4; ++i) assert(!pthread_join(workers[i], NULL));
    assert(!ws.allocated_gtt && !q.window_partial && q.window_idle_bytes == q.ready_bytes && attempts - before == M);
    expect_usage(M * 64, 0, 0, 0, 0);

    assert(radv_ps5_buffer_create(&ws.base, 128, 32, RADEON_DOMAIN_VRAM, PRIVATE_WINDOW | RADEON_FLAG_ZERO_VRAM,
                                  RADV_BO_PRIORITY_DESCRIPTOR, 0, &other) == VK_SUCCESS);
    assert(radv_ps5_bo(other)->slab && !*(uint8_t *)radv_ps5_bo(other)->memory.cpu);
    assert(ws.allocated_vram == RADV_PS5_PAGE_BYTES);
    radv_ps5_trim_buffers(&q);
    assert(!q.window_idle && q.window_partial && radv_ps5_allocated_bytes == RADV_PS5_SLAB_BYTES);
    radv_ps5_buffer_destroy(&ws.base, other);
    assert(!q.window_idle && !q.window_partial && !radv_ps5_allocated_bytes && !ws.allocated_vram);
    other = upload();
    assert(!radv_ps5_bo(other)->slab && q.window_fallbacks == 1);
    radv_ps5_buffer_destroy(&ws.base, other);
    now += RADV_PS5_READY_CHECK_NS;
    fail = 1;
    other = upload();
    assert(!radv_ps5_bo(other)->slab && q.window_fallbacks == 2 && !q.window_partial);
    radv_ps5_buffer_destroy(&ws.base, other);
    for (unsigned i = 0; i < 6; ++i) {
        assert(radv_ps5_buffer_create(&ws.base, i == 0 ? 16385 : 64, i == 1 ? 65536 : 32, RADEON_DOMAIN_GTT,
                                      i == 2 ? RADEON_FLAG_32BIT : PRIVATE_WINDOW | (i == 3 ? RADEON_FLAG_VM_PAD_1PAGE : 0),
                                      i == 4 ? 0 : RADV_BO_PRIORITY_UPLOAD_BUFFER, i == 5 ? 65536 : 0, &other) == VK_SUCCESS);
        assert(!radv_ps5_bo(other)->slab);
        radv_ps5_buffer_destroy(&ws.base, other);
    }
    ++q.submitted_seq;
    other = upload();
    assert(radv_ps5_bo(other)->slab);
    radv_ps5_buffer_destroy(&ws.base, other);
    q.lost = true;
    radv_ps5_trim_buffers(&q);
    assert(q.window_partial && !q.window_idle && q.reclaim_first);
    q.completed_seq = q.submitted_seq;
    radv_ps5_collect_buffers(&q);
    q.lost = false;
    assert(!q.window_partial && !q.ready_bytes && !radv_ps5_allocated_bytes);
}

/* Reproduce the old saturation case. Command pools retain their 4096
 * uploads while new command buffers are recorded in repeated bursts. */
static void window_working_set(void)
{
    enum { PINNED = 4096, BURST = 2112, PASSES = 8 };
    struct radeon_winsys_bo *held[PINNED], *batch[BURST];
    now += RADV_PS5_READY_CHECK_NS;
    unsigned before = attempts;
    const uint64_t fallback = q.window_fallbacks;
    for (unsigned i = 0; i < PINNED; ++i) {
        held[i] = upload();
        assert(radv_ps5_bo(held[i])->slab);
        *(uint32_t *)radv_ps5_bo(held[i])->memory.cpu = i + 1;
    }
    assert(!q.window_partial && !q.window_idle && attempts - before == PINNED / 64);
    before = attempts;
    for (unsigned pass = 0; pass < PASSES; ++pass) {
        ++q.submitted_seq;
        for (unsigned i = 0; i < BURST; ++i) {
            batch[i] = upload();
            assert(radv_ps5_bo(batch[i])->slab);
        }
        assert(!q.window_partial && !q.window_idle && !q.ready_bytes);
        /* Return one page to every slab before any of them can drain.
         * This unlinks partial slabs from the tail and middle as well. */
        for (unsigned j = 0; j < 64; ++j)
            for (unsigned i = j; i < BURST; i += 64)
                radv_ps5_buffer_destroy(&ws.base, batch[i]);
        assert(!q.window_partial && !q.window_idle && q.reclaim_first);
        q.completed_seq = q.submitted_seq;
        radv_ps5_collect_buffers(&q);
        assert(q.window_idle && !q.window_partial && q.ready_bytes == q.window_idle_bytes);
        assert(q.window_idle_bytes == RADV_PS5_READY_CAP / 3);
        assert(radv_ps5_allocated_bytes == PINNED * RADV_PS5_PAGE_BYTES + q.ready_bytes);
    }
    assert(attempts - before == BURST / 64 + PASSES - 1 && q.window_fallbacks == fallback);
    printf("RADV window: %d held, %d additional creates, %u direct mappings, zero dedicated fallbacks\n",
           PINNED, PASSES * BURST, attempts - before);
    radv_ps5_trim_buffers(&q);
    for (unsigned i = 0; i < PINNED; ++i) {
        assert(*(uint32_t *)radv_ps5_bo(held[i])->memory.cpu == i + 1);
        radv_ps5_buffer_destroy(&ws.base, held[i]);
    }
    assert(!q.window_partial && !q.window_idle && !q.ready_bytes && !q.window_idle_bytes);
    assert(!radv_ps5_allocated_bytes && !ws.allocated_gtt && !q.reclaim_first);
}

static void completed_retirement(void)
{
    assert(!q.reclaim_first && q.completed_seq == q.submitted_seq);
    struct radeon_winsys_bo *obj = create(RADEON_FLAG_REPLAYABLE);
    unsigned n = acquisitions;
    radv_ps5_buffer_destroy(&ws.base, obj);
    assert(acquisitions == n && !radv_ps5_allocated_bytes);
    available = UINT64_C(1800) << 20;
    now += RADV_PS5_READY_CHECK_NS;
    obj = upload();
    assert(radv_ps5_bo(obj)->slab);
    n = acquisitions;
    radv_ps5_buffer_destroy(&ws.base, obj);
    assert(acquisitions == n + 1 && q.window_idle);
    radv_ps5_trim_buffers(&q);
    obj = create(RADEON_FLAG_REPLAYABLE);
    ++q.submitted_seq;
    /* A producer publishes later work after the optimistic loads but
     * before FIFO insertion. The locked snapshot must include it. */
    submit_at_lock = true;
    radv_ps5_buffer_destroy(&ws.base, obj);
    assert(!submit_at_lock && q.reclaim_first == q.submitted_seq);
    ++q.completed_seq;
    radv_ps5_collect_buffers(&q);
    assert(q.reclaim_head == radv_ps5_bo(obj) && radv_ps5_allocated_bytes == RADV_PS5_PAGE_BYTES);
    ++q.completed_seq;
    radv_ps5_collect_buffers(&q);
    assert(!q.reclaim_head && !radv_ps5_allocated_bytes);
    puts("RADV retirement: 0 FIFO locks when idle, 1 slab lock, concurrent submit rechecked");
}

static void pressure(void)
{
    const unsigned flags = RADEON_FLAG_REPLAYABLE;
    struct radeon_winsys_bo *obj;
    assert(!q.reclaim_head && !radv_ps5_allocated_bytes);
    available = UINT64_C(1800) << 20;
    now += RADV_PS5_READY_CHECK_NS;
    budget = 2 * RADV_PS5_PAGE_BYTES;
    radv_ps5_buffer_destroy(&ws.base, create(0));
    assert(q.ready_bytes == RADV_PS5_PAGE_BYTES);
    marker_limit = q.completed_seq;
    ++q.submitted_seq;
    radv_ps5_buffer_destroy(&ws.base, create(flags));

    /* Full pool. A cached page is sufficient even if the GPU stops. */
    unsigned n = waits, a = attempts;
    obj = create(flags);
    assert(waits == n && attempts == a + 2 && !q.ready_bytes && q.reclaim_head);
    assert(radv_ps5_allocated_bytes == budget);
    ++q.submitted_seq;
    radv_ps5_buffer_destroy(&ws.base, obj);
    /* No marker progress. Never retry or release in-flight pages. */
    a = attempts;
    const uint64_t start = now;
    assert(radv_ps5_buffer_create(&ws.base, 64, 64, RADEON_DOMAIN_GTT, flags, 0, 0, &obj) ==
           VK_ERROR_OUT_OF_DEVICE_MEMORY);
    assert(!obj && !q.lost && now - start == UINT64_C(50000000));
    assert(waits == ++n && waited_for == marker_limit + 1 && attempts == a + 1);
    assert(radv_ps5_allocated_bytes == budget && q.reclaim_head != q.reclaim_tail);

    /* The first useful marker suffices. The newer resource stays live. */
    ++marker_limit;
    obj = create(flags);
    assert(waits == ++n && waited_for == marker_limit && q.reclaim_first == q.submitted_seq);
    assert(radv_ps5_allocated_bytes == budget);
    ++q.submitted_seq;
    radv_ps5_buffer_destroy(&ws.base, obj);
    /* Partial progress by the deadline justifies one retry. */
    ++marker_limit;
    a = attempts;
    assert(radv_ps5_buffer_create(&ws.base, budget, 64, RADEON_DOMAIN_GTT, flags, 0, 0, &obj) ==
           VK_ERROR_OUT_OF_DEVICE_MEMORY);
    assert(!obj && waits == ++n && waited_for == q.submitted_seq && attempts == a + 2);
    assert(radv_ps5_allocated_bytes == RADV_PS5_PAGE_BYTES && q.reclaim_head == q.reclaim_tail);
    marker_limit = UINT64_MAX;
    q.completed_seq = q.submitted_seq;
    radv_ps5_collect_buffers(&q);
    assert(!radv_ps5_allocated_bytes);

    /* A cache retry alone may be insufficient. Allow one additional
     * attempt after the pending page is actually released. */
    now += RADV_PS5_READY_CHECK_NS;
    radv_ps5_buffer_destroy(&ws.base, create(0));
    ++q.submitted_seq;
    radv_ps5_buffer_destroy(&ws.base, create(flags));
    a = attempts;
    assert(radv_ps5_buffer_create(&ws.base, budget, 64, RADEON_DOMAIN_GTT, flags, 0, 0, &obj) == VK_SUCCESS);
    assert(waits == ++n && attempts == a + 3 && !q.reclaim_head && !q.ready_bytes);
    radv_ps5_buffer_destroy(&ws.base, obj);

    /* No physical slab can be returned until its last live page retires. */
    budget = RADV_PS5_SLAB_BYTES;
    now += RADV_PS5_READY_CHECK_NS;
    struct radeon_winsys_bo *one = upload(), *two = upload();
    assert(radv_ps5_bo(one)->slab && radv_ps5_bo(one)->slab == radv_ps5_bo(two)->slab);
    ++q.submitted_seq;
    radv_ps5_buffer_destroy(&ws.base, one);
    assert(radv_ps5_buffer_create(&ws.base, 64, 64, RADEON_DOMAIN_GTT, flags, 0, 0, &obj) ==
           VK_ERROR_OUT_OF_DEVICE_MEMORY);
    assert(!obj && waits == n && !radv_ps5_bo(two)->slab->scan_pages);
    ++q.submitted_seq;
    radv_ps5_buffer_destroy(&ws.base, two);
    obj = create(flags);
    assert(waits == ++n && waited_for == q.submitted_seq && !q.window_partial && !q.reclaim_head);
    radv_ps5_buffer_destroy(&ws.base, obj);
    assert(!radv_ps5_allocated_bytes && !ws.allocated_gtt && !q.ready_bytes);
    budget = 0;
    puts("RADV pressure: cache first, bounded prefix, partial timeout, slab and retry limits passed");
}

static void bo_usage(void)
{
    struct radeon_winsys_bo *mixed, *flex;
    available = UINT64_C(1800) << 20;
    now += RADV_PS5_READY_CHECK_NS;
    struct radeon_winsys_bo *backing = create(RADEON_FLAG_PS5_REQUIRE_DIRECT);
    struct radeon_winsys_bo *alias = create(RADEON_FLAG_VIRTUAL);
    struct radeon_winsys_bo *page = upload();
    struct radeon_winsys_bo *window = create(RADEON_FLAG_32BIT | RADEON_FLAG_PS5_REQUIRE_DIRECT);
    assert(radv_ps5_bo(page)->slab && !radv_ps5_bo(window)->slab);
    next_flex_pages = 3;
    assert(radv_ps5_buffer_create(&ws.base, 64 * RADV_PS5_PAGE_BYTES, 65536, RADEON_DOMAIN_GTT,
                                  0, 0, 0, &mixed) == VK_SUCCESS);
    next_flex_pages = 2;
    assert(radv_ps5_buffer_create(&ws.base, 2 * RADV_PS5_PAGE_BYTES, 65536, RADEON_DOMAIN_VRAM,
                                  0, 0, 0, &flex) == VK_SUCCESS);
    expect_usage(132, 5, 1, 2, 66);
    radv_ps5_bo_report(1);
    radv_ps5_bo_report(2);
    ++q.submitted_seq;
    radv_ps5_buffer_destroy(&ws.base, alias);
    radv_ps5_buffer_destroy(&ws.base, backing);
    radv_ps5_buffer_destroy(&ws.base, page);
    radv_ps5_buffer_destroy(&ws.base, window);
    radv_ps5_buffer_destroy(&ws.base, mixed);
    radv_ps5_buffer_destroy(&ws.base, flex);
    expect_usage(132, 5, 0, 0, 0);
    radv_ps5_bo_report(UINT64_C(2000000000));
    radv_ps5_bo_report(UINT64_C(2000000001));
    q.completed_seq = q.submitted_seq;
    radv_ps5_collect_buffers(&q);
    expect_usage(65, 0, 0, 0, 0);
    /* Reuse a previously direct-only page for an ordinary client. */
    backing = create(0);
    page = upload();
    expect_usage(65, 0, 0, 1, 1);
    radv_ps5_buffer_destroy(&ws.base, page);
    radv_ps5_buffer_destroy(&ws.base, backing);
    radv_ps5_trim_buffers(&q);
    expect_usage(0, 0, 0, 0, 0);

    /* A stable sample must reject a charge in progress and must be
     * able to represent the entire direct pool in any single class. */
    struct radv_ps5_usage u;
    ++radv_ps5_allocated_bytes;
    assert(!radv_ps5_usage_read(&u));
    --radv_ps5_allocated_bytes;
    const uint64_t pool = UINT64_C(12) << 30, pages = pool / RADV_PS5_PAGE_BYTES;
    struct radv_ps5_bo full = {.memory = {.bytes = pool, .cpu = malloc(1)}};
    assert(full.memory.cpu);
    radv_ps5_charge_backing(&full.memory);
    const unsigned flags[] = {0, RADEON_FLAG_32BIT, RADEON_FLAG_PS5_REQUIRE_DIRECT};
    for (unsigned i = 0; i < ARRAY_SIZE(flags); ++i) {
        full.flags = flags[i];
        radv_ps5_live_change(&full, true);
        expect_usage(pages, 0, i == 2 ? pages : 0, i == 1 ? pages : 0, i == 0 ? pages : 0);
        radv_ps5_live_change(&full, false);
    }
    radv_ps5_discharge_backing(&full.memory);
    expect_usage(0, 0, 0, 0, 0);
    puts("RADV BO accounting passed for mixed, flexible, alias, slab, FIFO, class change and 12 GiB");
}

static struct radeon_winsys_bo *reserve_probe(unsigned size, unsigned align, unsigned flags,
                                              unsigned priority, unsigned domain, uint64_t replay, bool success)
{
    struct radeon_winsys_bo *bo = NULL;
    VkResult vr = radv_ps5_buffer_create(&ws.base, size, align, domain, flags, priority, replay, &bo);
    assert((vr == VK_SUCCESS) == success && !!bo == success);
    return bo;
}

static struct radeon_winsys_bo *emergency_upload(void)
{
    struct radeon_winsys_bo *obj = reserve_probe(16384, 4096, 0x143, 30, 2, 0, true);
    struct radv_ps5_bo *bo = radv_ps5_bo(obj);
    assert(bo->slab && bo->reserve_upload && bo->memory.physical >= 0 && !bo->reusable);
    assert(obj->va % RADV_PS5_PAGE_BYTES == 0 && !*(uint8_t *)bo->memory.cpu);
    *(uint8_t *)bo->memory.cpu = 123;
    return obj;
}

static void *reserve_worker(void *unused)
{
    for (unsigned i = 0; i < 256; ++i)
        radv_ps5_buffer_destroy(&ws.base, emergency_upload());
    return unused;
}

static void reserve_slab(void)
{
    assert(!q.upload_reserve && !q.ready_bytes && !radv_ps5_allocated_bytes);
    const uint64_t high = 2 * RADV_PS5_READY_RESERVE;
    unsigned n = attempts;
    /* No mapping when free space is low or the sample is malformed. */
    available = high - RADV_PS5_PAGE_BYTES;
    now += RADV_PS5_READY_CHECK_NS;
    radv_ps5_check_pressure(&q);
    available = UINT64_MAX;
    now += RADV_PS5_READY_CHECK_NS;
    radv_ps5_check_pressure(&q);
    assert(!q.upload_reserve && attempts == n);
    available = high;
    now += RADV_PS5_READY_CHECK_NS;
    trim_at_map = true;
    radv_ps5_check_pressure(&q);
    assert(!trim_at_map && !q.upload_reserve && !q.upload_charging && !radv_ps5_allocated_bytes);
    fail = 1;
    now += RADV_PS5_READY_CHECK_NS;
    radv_ps5_check_pressure(&q);
    assert(!q.upload_reserve && !q.upload_charging && !radv_ps5_allocated_bytes && !fail);
    now += RADV_PS5_READY_CHECK_NS;
    radv_ps5_check_pressure(&q);
    assert(q.upload_reserve && !q.upload_charging && attempts == n + 3);
    expect_usage(64, 0, 0, 0, 0);
    /* A successful ordinary placement never draws on the reserve. */
    struct radeon_winsys_bo *ordinary = reserve_probe(16384, 4096, 0x143, 30, 2, 0, true);
    assert(!radv_ps5_bo(ordinary)->reserve_upload);
    radv_ps5_buffer_destroy(&ws.base, ordinary);
    available = 0;
    now += RADV_PS5_READY_CHECK_NS;
    radv_ps5_check_pressure(&q);
    assert(q.upload_reserve && !q.ready_limit && !q.ready_bytes && !q.upload_hits);
    budget = RADV_PS5_SLAB_BYTES;
    reserve_probe(16384, 4096, 0x143, 30, 4, 0, false);
    reserve_probe(16384, 4096, 0x143, 31, 2, 0, false);
    reserve_probe(16384, 256, 0x143, 30, 2, 0, false);
    reserve_probe(16384, 4096, 0x143, 30, 2, 4096, false);
    reserve_probe(16384, 4096, 0x143 | RADEON_FLAG_VIRTUAL, 30, 2, 0, false);
    reserve_probe(16384, 4096, 0x143 | RADEON_FLAG_ENCRYPTED, 30, 2, 0, false);
    reserve_probe(16384, 4096, 0x143 | RADEON_FLAG_PS5_REQUIRE_DIRECT, 30, 2, 0, false);
    reserve_probe(16384, 4096, 0x1c0, 30, 4, 0, false);
    reserve_probe(16384, 4096, 0x342, 30, 2, 0, false);
    reserve_probe(8192, 4096, 0x143, 30, 2, 0, false);
    assert(q.upload_reserve->available == UINT64_MAX && !q.upload_hits);
    /* Model R104's speculative growth failure and exact one-page retry. */
    q.completed_seq = 3529;
    q.submitted_seq = 3530;
    n = waits;
    reserve_probe(32768, 4096, 0x143, 30, 2, 0, false);
    struct radeon_winsys_bo *objects[64];
    for (unsigned i = 0; i < 64; ++i) {
        objects[i] = emergency_upload();
        for (unsigned j = 0; j < i; ++j)
            assert(objects[j]->va != objects[i]->va && objects[j]->obj_id != objects[i]->obj_id);
    }
    expect_usage(64, 0, 0, 64, 0);
    assert(!q.upload_reserve->available && q.upload_hits == 64);
    uint64_t va = objects[0]->va, id = objects[0]->obj_id;
    for (unsigned i = 0; i < 64; ++i)
        radv_ps5_buffer_destroy(&ws.base, objects[i]);
    expect_usage(64, 0, 0, 0, 0);
    assert(q.reclaim_first == 3530 && !q.upload_reserve->available);
    reserve_probe(16384, 4096, 0x143, 30, 2, 0, false);
    assert(waits == n && !q.upload_reserve->available);
    assert(*(uint8_t *)(uintptr_t)va == 123);
    q.completed_seq = 3530;
    radv_ps5_collect_buffers(&q);
    assert(q.upload_reserve->available == UINT64_MAX && !q.reclaim_first);
    ordinary = emergency_upload();
    assert(ordinary->va == va && ordinary->obj_id != id && !radv_ps5_bo(ordinary)->reclaim_seq);
    radv_ps5_buffer_destroy(&ws.base, ordinary);
    pthread_t workers[4];
    for (unsigned i = 0; i < 4; ++i) assert(!pthread_create(&workers[i], NULL, reserve_worker, NULL));
    for (unsigned i = 0; i < 4; ++i) assert(!pthread_join(workers[i], NULL));
    assert(q.upload_reserve->available == UINT64_MAX && q.upload_hits == 65 + 4 * 256);
    expect_usage(64, 0, 0, 0, 0);
    /* Teardown stops lending, but cannot invalidate a lent page. */
    ordinary = emergency_upload();
    ++q.submitted_seq;
    radv_ps5_buffer_destroy(&ws.base, ordinary);
    radv_ps5_trim_buffers(&q);
    assert(q.upload_reserve && q.upload_draining && q.upload_reserve->available == UINT64_MAX - 1);
    reserve_probe(16384, 4096, 0x143, 30, 2, 0, false);
    q.completed_seq = q.submitted_seq;
    radv_ps5_collect_buffers(&q);
    assert(!q.upload_reserve && !q.reclaim_first);
    expect_usage(0, 0, 0, 0, 0);
    available = high;
    now += RADV_PS5_READY_CHECK_NS;
    radv_ps5_check_pressure(&q);
    assert(q.upload_reserve && !q.upload_draining && !q.upload_hits);
    q.lost = true;
    radv_ps5_trim_buffers(&q);
    assert(!q.upload_reserve);
    now += RADV_PS5_READY_CHECK_NS;
    radv_ps5_check_pressure(&q);
    assert(!q.upload_reserve);
    q.lost = false;
    budget = 0;
    expect_usage(0, 0, 0, 0, 0);
    puts("RADV R104 reserve passed charge race, 64 pages, seq 3530, 4 borrowers and teardown");
}

enum { GFX9, GFX10, GFX10_3, GFX11, GFX12, MAX_DRAW_BUFFERS = 8 };
struct program { int gfx_level; struct { bool gfx101_hazards; unsigned max_nsa_vgprs; } dev; };
static bool select_mode(int level, int hazard, unsigned loop_num_cl, struct program *program)
{
    struct caps { int hazard_level; } caps = {hazard};
    struct options { int gfx_level; struct caps *compiler_info; } args = {level, &caps}, *options = &args;
    struct { struct program *program; } ctx = {program};
#include "hazards.inc"
}
static void colors(void)
{
    struct info { uint8_t color_map[8]; uint16_t color_types; struct { bool used; } colors[8]; };
    struct info data = {.color_map = {255, 7, 1, 0, 8, 127, 255, 255}, .color_types = 0xc002};
    struct info *einfo = &data;
    data.colors[7].used = data.colors[0].used = true;
    unsigned result[8] = {0};
    for (unsigned i = 0; i < 8; ++i) {
#include "color.inc"
    }
    assert(result[1] == 3 && result[3] == 2);
    for (unsigned i = 0; i < 8; ++i) if (i != 1 && i != 3) assert(!result[i]);
}
int main(void)
{
    lifetime();
    page_clear();
    reuse();
    window_pages();
    window_working_set();
    completed_retirement();
    pressure();
    bo_usage();
    reserve_slab();
    colors();
    struct program p = {0};
    assert(!select_mode(GFX10_3, GFX10, 2, &p) && p.gfx_level == GFX10_3 && p.dev.max_nsa_vgprs == 5);
    assert(select_mode(GFX10_3, GFX10_3, 2, &p) && p.dev.max_nsa_vgprs == 13);
    assert(!select_mode(GFX10, GFX10, 3, &p) && p.dev.max_nsa_vgprs == 5);
    assert(select_mode(GFX11, GFX11, 3, &p) && p.dev.max_nsa_vgprs == 4);
    assert(!select_mode(GFX12, GFX12, 2, &p) && p.dev.max_nsa_vgprs == 3);
    puts("PS5 BO lifetime, concurrent retirement, loss, retries, ACO hazards and MRT mapping passed");
}
