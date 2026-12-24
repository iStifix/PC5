/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned int UINT;
typedef int HRESULT;
typedef int VkResult;
typedef uint64_t VkSemaphore;
typedef struct {
    uint32_t sType, semaphoreCount;
    const VkSemaphore *pSemaphores;
    const uint64_t *pValues;
} VkSemaphoreWaitInfo;
typedef struct { unsigned sType; void *pNext; uintptr_t commandBuffer; unsigned deviceMask; } VkCommandBufferSubmitInfo;
struct d3d12_command_allocator { unsigned refs; };
struct d3d12_resource { unsigned internal_refcount; };
struct vkd3d_initial_transition {
    int type;
    struct { struct d3d12_resource *resource; bool perform_initial_transition; } resource;
};
struct vkd3d_fence_worker {
    int mutex, cond;
    uint32_t enqueued_fence_count;
    size_t enqueued_fences_size;
    struct vkd3d_waiting_fence *enqueued_fences;
    struct vkd3d_pc5_execute_fence *execute_head, *execute_tail;
    struct device *device;
};
typedef void (*vkd3d_waiting_fence_callback)(struct vkd3d_fence_worker *, void *, bool);
static void vkd3d_wait_for_gpu_timeline_semaphore(struct vkd3d_fence_worker *,
        const struct vkd3d_waiting_fence *);
struct vkd3d_query_range { unsigned vk_pool, index, count, flags; };
struct vkd3d_query_ranges { struct vkd3d_query_range *ranges; size_t size, count; };
struct vkd3d_queue_timeline_trace_cookie { unsigned id; };
struct d3d12_command_list {
    struct {
        bool observes_indirect_argument_barrier, uses_dgc_compute_in_async_compute;
        uintptr_t vk_query_reset_commands, vk_cleanup_commands;
        struct { struct { uintptr_t vk_fixup_cmd_buffer; } resume, suspend; } suspend_resume;
        unsigned iteration_count;
        struct {
            uintptr_t vk_post_indirect_barrier_commands, vk_command_buffer;
            unsigned estimated_cost;
            struct { bool need_preprocess_barrier; } indirect_meta;
            bool fallback;
        } iterations[2];
    } cmd;
    bool is_recording, debug_capture;
    struct d3d12_command_allocator *submit_allocator;
    struct d3d12_resource **retained_resources;
    struct vkd3d_initial_transition *init_transitions;
    size_t retained_resources_count, init_transitions_size, init_transitions_count;
    unsigned breadcrumb_context_index;
    struct vkd3d_query_ranges query_ranges;
};
struct vkd3d_vk_device_procs { int unused; };
struct device {
    struct vkd3d_vk_device_procs vk_procs;
    unsigned vk_device;
    int memory_transfers, queue_timeline_trace;
    struct { struct { unsigned driverID; } vulkan_1_2_properties; } device_info;
    struct { unsigned render; } frame_markers;
};
struct d3d12_command_queue {
    struct device *device;
    struct low_queue { uintptr_t barrier_command_buffer; } *vkd3d_queue;
    int queue_lock, queue_cond;
    struct d3d12_command_queue_submission *submissions;
    size_t submissions_count, submissions_size;
};
typedef struct d3d12_command_list ID3D12CommandList;
typedef struct d3d12_resource ID3D12Resource;
typedef struct d3d12_command_queue ID3D12CommandQueue;

enum {
    VK_SUCCESS = 0, VK_ERROR_DEVICE_LOST = -4, VK_TIMEOUT = 2, VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO = 7,
    S_OK = 0, DXGI_ERROR_DEVICE_REMOVED = -10,
    E_OUTOFMEMORY = -2, DXGI_ERROR_INVALID_CALL = -3, VKD3D_SUBMISSION_EXECUTE = 1,
    VKD3D_INITIAL_TRANSITION_TYPE_RESOURCE = 2, VKD3D_COMMAND_COST_LOW = 1,
    VKD3D_COMMAND_BUFFER_SUBMIT_INFO_DEVICE_MASK_FALLBACK_QUEUE = 1,
    VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO = 23, VK_DRIVER_ID_MESA_RADV = 7,
    VKD3D_CONFIG_FLAG_BREADCRUMBS_TRACE = 1, VKD3D_CONFIG_FLAG_BREADCRUMBS = 2,
    VKD3D_CONFIG_FLAG_SKIP_DRIVER_WORKAROUNDS = 4,
};
static unsigned attempts, live, fail_at, barriers, opened, closed, dumps, vkd3d_config_flags;
static int removed;
static bool fail_lock;
static unsigned waited, confirms;
static VkResult wait_result;

static VkResult vkWaitSemaphores(unsigned device, const VkSemaphoreWaitInfo *wait, uint64_t timeout)
{
    assert(wait->sType == VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO && wait->semaphoreCount == 1);
    assert(*wait->pSemaphores == 7 && *wait->pValues == 42 && timeout == 5000000000ull);
    ++confirms;
    return wait_result;
}
#define VK_CALL(fn) ((void)vk_procs, fn)
#define d3d12_device device
#define hresult_from_errno(rc) (-(rc))
#define vkd3d_queue_timeline_trace_begin_execute(a,b) ((void)0)

static void *vkd3d_malloc(size_t size)
{
    if (++attempts == fail_at) return NULL;
    void *p = malloc(size);
    assert(p && size);
    memset(p, 0xcc, size);
    live++;
    return p;
}
static void *vkd3d_calloc(size_t count, size_t stride)
{
    assert(count && stride <= SIZE_MAX / count);
    void *p = vkd3d_malloc(count * stride);
    return p ? memset(p, 0, count * stride) : NULL;
}
static void *vkd3d_realloc(void *p, size_t size)
{
    if (!p) return vkd3d_malloc(size);
    if (++attempts == fail_at) return NULL;
    void *q = realloc(p, size);
    assert(q);
    return q;
}
static void vkd3d_free(void *p)
{
    if (p) { assert(live); --live; free(p); }
}
static int lock(int *p) { assert(!*p); if (fail_lock) return 1; *p = 1; return 0; }
#define pthread_mutex_lock lock
#define pthread_mutex_unlock(p) do { assert(*(p)); *(p) = 0; } while (0)
#define pthread_cond_signal(p) (++*(p))
#define max(a,b) ((a) > (b) ? (a) : (b))
#define d3d12_device_use_embedded_mutable_descriptors(dev) ((dev) != NULL)
#define vkd3d_memcpy_non_temporal_barrier() ((void)++barriers)
#define d3d12_command_allocator_dec_ref(ptr) assert((ptr)->refs-- > 1)
#define d3d12_command_allocator_inc_ref(ptr) (++(ptr)->refs)
#define d3d12_resource_decref_retained(ptr) assert((ptr)->internal_refcount-- > 1)
#define d3d12_resource_incref(ptr) (++(ptr)->internal_refcount)
#define d3d12_command_list_from_iface(x) (x)
#define unsafe_impl_from_ID3D12CommandList(x) (x)
#define impl_from_ID3D12CommandQueue(x) (x)
#define impl_from_ID3D12Resource(x) (x)
#define vkd3d_memory_transfer_queue_flush(x) (0)
#define d3d12_device_mark_as_removed(dev,err,...) (removed = (err))
#define vkd3d_atomic_uint32_load_explicit(p,o) (*(p))
#define vkd3d_queue_timeline_trace_register_execute(...) ((struct vkd3d_queue_timeline_trace_cookie){++opened})
#define vkd3d_queue_timeline_trace_complete_execute(a,b,c) do { assert((c).id); closed++; } while (0)
#define vkd3d_breadcrumb_tracer_link_submission(...) ((void)0)
#define vkd3d_breadcrumb_tracer_dump_command_list(t,id) do { assert((id) == 100 + dumps); ++dumps; } while (0)
#define d3d12_command_list_render_pass_suspend_resume_avoids_fixup(...) (false)
#define vkd3d_find_query(a,b,c,d,e) ((void)(*(e) = 0), true)
#define vkd3d_insert_query_range(...) ((void)0)
#define FAILED(x) ((x) < 0)
#define STDMETHODCALLTYPE
#define INFO(...) ((void)0)
#define TRACE(...) ((void)0)
#define ERR(...) ((void)0)
#define WARN(...) ((void)0)
#include "storage.inc"
#define submit_lists d3d12_command_queue_ExecuteCommandLists

static struct device dev;
static struct low_queue low = {.barrier_command_buffer = 95};

static void vkd3d_wait_for_gpu_timeline_semaphore(struct vkd3d_fence_worker *worker,
        const struct vkd3d_waiting_fence *fence)
{
    assert(!worker->mutex && fence->fence_info.vk_semaphore_value == ++waited);
    assert(fence->timeline_cookie.id == waited);
    vkd3d_waiting_fence_complete_submissions(worker->device, worker, fence, true);
}

static void prepare_execute(struct vkd3d_fence_wait_info *fence, struct d3d12_command_allocator *a,
        struct d3d12_resource *resource)
{
    struct d3d12_command_queue_submission_execute e = {0};
    struct vkd3d_waiting_fence_submission_info info;
    assert(vkd3d_pc5_allocate_execute(&e, 1, 1, 1, 0));
    e.command_allocators[0] = a;
    e.retained_resources[0] = resource;
    e.num_command_allocators = e.num_retained_resources = 1;
    ++a->refs;
    ++resource->internal_refcount;
    transfer_refs(&e, &info);
    memcpy(fence->userdata, &info, sizeof(info));
    fence->release_callback = vkd3d_waiting_fence_release_submission;
    vkd3d_free(e.cmd);
}
static void mixed_fences(void)
{
    struct d3d12_command_allocator a = {1};
    struct d3d12_resource r = {1};
    for (unsigned mask = 0; mask < 256; ++mask) {
        struct vkd3d_fence_worker worker = {.device = &dev};
        waited = closed = 0;
        unsigned regular = 0;
        for (unsigned i = 0; i < 8; ++i) {
            struct vkd3d_fence_wait_info fence = {.vk_semaphore = 7, .vk_semaphore_value = i + 1};
            struct vkd3d_queue_timeline_trace_cookie cookie = {i + 1};
            bool execute = (mask & (1u << i)) != 0;
            if (execute) {
                prepare_execute(&fence, &a, &r);
                fail_at = attempts + 1; /* No allocation is allowed after submit. */
            } else ++regular;
            assert(!vkd3d_enqueue_timeline_semaphore(&worker, &fence, &cookie));
            if (execute) assert(attempts + 1 == fail_at);
            fail_at = 0;
            assert(worker.enqueued_fence_count == regular && !worker.mutex);
            assert(a.refs == 2 + i - regular && r.internal_refcount == a.refs);
        }
        assert(worker.cond == 8 && !waited && !closed && !confirms);
        vkd3d_pc5_drain_fences(&worker, worker.enqueued_fences, regular, worker.execute_head);
        assert(waited == 8 && closed == 8 && a.refs == 1 && r.internal_refcount == 1);
        vkd3d_free(worker.enqueued_fences);
        assert(!live);
    }
}
static void failed_enqueue(void)
{
    struct vkd3d_fence_worker worker = {.device = &dev};
    struct d3d12_command_allocator a = {1};
    struct d3d12_resource r = {1};
    struct vkd3d_queue_timeline_trace_cookie cookie = {1};
    struct vkd3d_fence_wait_info fence = {.vk_semaphore = 7, .vk_semaphore_value = 42};
    fail_at = attempts + 1;
    assert(vkd3d_enqueue_timeline_semaphore(&worker, &fence, &cookie) == E_OUTOFMEMORY);
    assert(!worker.enqueued_fence_count && !worker.execute_head && !worker.mutex && !confirms);
    fail_at = 0;
    VkResult results[] = {VK_SUCCESS, VK_ERROR_DEVICE_LOST, VK_TIMEOUT};
    for (unsigned i = 0; i < 3; ++i) {
        removed = 0;
        prepare_execute(&fence, &a, &r);
        fail_lock = true;
        wait_result = results[i];
        assert(vkd3d_enqueue_timeline_semaphore(&worker, &fence, &cookie) < 0);
        fail_lock = false;
        assert(confirms == i + 1 && !worker.cond && !worker.execute_head);
        if (wait_result == VK_TIMEOUT) {
            assert(removed == DXGI_ERROR_DEVICE_REMOVED && a.refs == 2 && r.internal_refcount == 2);
            /* The fixture owns the quarantined record after simulated device teardown. */
            vkd3d_waiting_fence_release(&worker, &fence, true);
        } else assert(!removed);
        assert(!live && a.refs == 1 && r.internal_refcount == 1);
    }
}

static void exercise(unsigned lists, unsigned resources, unsigned transitions, unsigned fail, unsigned retire)
{
    struct d3d12_command_queue q = {.device=&dev, .vkd3d_queue=&low};
    struct d3d12_command_allocator a = {1};
    struct d3d12_resource r = {1}, *rr[] = {&r, &r};
    ID3D12CommandList c[3] = {0}, *cmds[] = {c, c+1, c+2};
    struct vkd3d_initial_transition *old[3] = {0};
    static struct d3d12_command_queue_submission storage[2];
    unsigned i;

    assert(!live);
    if (!fail) { q.submissions = storage; q.submissions_size = 2; }
    for (i = 0; i < lists; i++) {
        c[i].submit_allocator = &a;
        c[i].cmd.iteration_count = 1;
        c[i].cmd.iterations[0].vk_command_buffer = 10 + i;
        c[i].cmd.iterations[0].estimated_cost = 70 + i;
        c[i].cmd.iterations[0].fallback = (i == 1);
        c[i].breadcrumb_context_index = 100 + i;
        c[i].retained_resources_count = resources;
        c[i].retained_resources = rr;
        if (transitions) {
            c[i].init_transitions_count = 1;
            c[i].init_transitions_size = 3;
            c[i].init_transitions = old[i] = vkd3d_malloc(3 * sizeof(*old[i]));
            old[i]->type = 20 + i;
        }
    }
    attempts = opened = closed = dumps = barriers = 0;
    fail_at = fail;
    removed = 0;
    submit_lists(&q, lists, cmds);
    assert(!q.queue_lock);
    if (fail || fail_lock) {
        assert(removed == E_OUTOFMEMORY && !q.submissions_count && !q.queue_cond);
        assert(opened == closed);
    } else {
        assert(!removed && q.submissions_count == 1 && q.queue_cond == 1 && barriers == 1);
        assert(attempts == 2u + (lists > 1 && transitions));
        assert(a.refs == lists + 1 && r.internal_refcount == 1 + lists * resources);
        struct d3d12_command_queue_submission_execute *e = &storage->execute;
        assert(e->cmd_count == lists + 1 && e->cmd_cost == (uint32_t *)(e->cmd + e->cmd_count));
        assert(e->retained_resources == (resources ? (struct d3d12_resource **)(e->command_allocators + lists) : NULL));
        assert(e->num_retained_resources == resources * lists);
        for (i = 0; i < lists; i++) {
            assert(!e->cmd[i].pNext && e->cmd[i].sType == VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO);
            assert(e->cmd[i].commandBuffer == 10 + i && e->cmd_cost[i] == 70 + i);
            assert(e->cmd[i].deviceMask == (i == 1));
            if (transitions) assert(e->transitions[i].type == (int)(20+i));
        }
        assert(e->cmd[lists].commandBuffer == 95 && !e->cmd[lists].deviceMask && !e->cmd_cost[lists]);
        assert(e->transition_count == lists * transitions);
        if (lists == 1 && transitions) {
            assert(e->transitions == old[0] && !c->init_transitions && !c->init_transitions_size);
            old[0] = NULL;
        }
        struct vkd3d_waiting_fence_submission_info info;
        if (retire == 2) abort_before_submit(e);
        else transfer_refs(e, &info);
        worker_free(*storage);
#ifdef VKD3D_ENABLE_BREADCRUMBS
        assert(dumps == (vkd3d_config_flags ? lists : 0));
#endif
        if (retire != 2) {
            assert(a.refs == lists + 1 && r.internal_refcount == 1 + lists * resources);
            vkd3d_waiting_fence_release_submission(NULL, &info, retire == 1);
        }
    }
    assert(a.refs == 1 && r.internal_refcount == 1);
    fail_at = 0;
    for (i = 0; i < lists; ++i) {
        assert(c[i].init_transitions == old[i]);
        if (old[i]) assert(c[i].init_transitions_size == 3 && c[i].init_transitions_count == 1);
        vkd3d_free(old[i]);
    }
    assert(!live);
}

static void transition_only(void)
{
    struct d3d12_resource r = {1};
    for (unsigned fail = 0; fail <= 2; ++fail) {
        struct d3d12_command_queue q = {.device=&dev, .vkd3d_queue=&low};
        attempts = removed = 0;
        fail_at = fail;
        vkd3d_enqueue_initial_transition(&q, &r);
        if (fail) assert(removed == E_OUTOFMEMORY && !q.submissions_count);
        else {
            assert(q.submissions_count == 1 && !q.submissions->execute.cmd);
            assert(q.submissions->execute.transitions->resource.resource == &r);
            abort_before_submit(&q.submissions->execute);
            worker_free(*q.submissions);
        }
        vkd3d_free(q.submissions);
        assert(!live);
    }
    fail_at = 0;
}

static void preflight(void)
{
    struct d3d12_command_allocator a = {1};
    struct d3d12_command_queue_submission old = {.type = 72};
    struct d3d12_command_queue q = {.device=&dev, .vkd3d_queue=&low, .submissions=&old,
            .submissions_count=1, .submissions_size=1};
    ID3D12CommandList c = {.submit_allocator=&a, .cmd={.iteration_count=1,
            .iterations={{.vk_command_buffer=42}}}}, *lists[] = {&c, &c};

    c.query_ranges.count = SIZE_MAX;
    assert(vkd3d_submission_has_query_reset_hazard(2, lists));
    c.query_ranges.count = 1;
    attempts = 0;
    fail_at = 1;
    assert(vkd3d_submission_has_query_reset_hazard(2, lists));
    assert(attempts == 1 && !live);
    c.query_ranges.count = 0;
    attempts = 0;
    fail_at = 0;
    removed = 0;
    c.is_recording = true;
    submit_lists(&q, 1, lists);
    assert(removed == DXGI_ERROR_INVALID_CALL && !attempts);
    c.is_recording = false;
    c.init_transitions_count = SIZE_MAX / sizeof(*c.init_transitions);
    submit_lists(&q, 2, lists);
    assert(removed == E_OUTOFMEMORY && !attempts);
    c.init_transitions_count = 0;
    removed = 0;
    fail_at = 3;
    submit_lists(&q, 1, lists);
    assert(attempts == 3 && removed == E_OUTOFMEMORY && !live && a.refs == 1);
    assert(!q.queue_lock && !q.queue_cond && q.submissions == &old && q.submissions_count == 1 && old.type == 72);
    fail_at = 0;
}

int main(void)
{
    struct d3d12_command_queue_submission_execute e = {0};
    assert(!vkd3d_pc5_allocate_execute(&e, UINT64_C(1) << 32, 1, 0, 0));
    assert(!vkd3d_pc5_allocate_execute(&e, 1, SIZE_MAX, 0, 0));
    assert(!vkd3d_pc5_allocate_execute(&e, 1, 1, SIZE_MAX, 0));
    assert(!vkd3d_pc5_allocate_execute(&e, 1, 1, 0, SIZE_MAX));
    assert(!vkd3d_pc5_allocate_execute(&e, 1, SIZE_MAX / sizeof(void *), 1, 0));
    assert(!vkd3d_pc5_allocate_execute(&e, 1, SIZE_MAX / sizeof(void *), 0, 0));
    assert(!attempts);
    for (unsigned trace = 0; trace < 2; ++trace) {
        vkd3d_config_flags = trace;
        for (unsigned n = 1; n <= 3; ++n)
            for (unsigned r = 0; r <= 2; ++r)
                for (unsigned t = 0; t <= 1; ++t) {
                    for (unsigned i = 0; i < 3; ++i) exercise(n, r, t, 0, i);
                    for (unsigned i = 1; i <= 3u + (n > 1 && t); ++i) exercise(n, r, t, i, 0);
                }
    }
    fail_lock = true;
    exercise(1, 2, 1, 0, 0);
    fail_lock = false;
    preflight();
    transition_only();
    mixed_fences();
    failed_enqueue();
    puts("VKD3D execute lifetime passed both producers, 256 FIFO interleavings and retirement failures");
    return 0;
}
