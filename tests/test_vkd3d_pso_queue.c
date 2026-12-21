/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

typedef int HRESULT;
typedef pthread_cond_t condvar_reltime_t;
enum { S_OK, S_FALSE, E_INVALIDARG = -1, VKD3D_PATH_MAX = 4,
       VKD3D_PIPELINE_LIBRARY_FLAG_STREAM_ARCHIVE_PARSE_ASYNC = 1,
       VKD3D_PIPELINE_TYPE_GRAPHICS, VKD3D_PIPELINE_TYPE_MESH_GRAPHICS };
struct vkd3d_memory_mapped_file { unsigned mapped; };
struct d3d12_pipeline_library { unsigned flags, stream_archive_cancellation_point; };
struct d3d12_pipeline_state {
    unsigned refs, attempts, id, pipeline_type;
    struct { int pipeline, library, cached_desc; } graphics;
};
#include "types.inc"
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define INFO(...) do { if (0) printf(__VA_ARGS__); } while (0)
#define ERR(...) INFO(__VA_ARGS__)
#define FAILED(hr) ((hr) < 0)
#define vkd3d_set_thread_name(name) ((void)0)
#define vkd3d_atomic_uint32_store_explicit(p, v, o) __atomic_store_n((p), (v), __ATOMIC_RELAXED)
#define vkd3d_file_unmap(f) ((f)->mapped = 0)
#define d3d12_pipeline_library_dec_ref(lib) ((void)(lib))
#define vkd3d_pipeline_library_disk_cache_initial_setup(c) ((void)(c))
#define condvar_reltime_signal pthread_cond_signal
#define condvar_reltime_destroy pthread_cond_destroy
static pthread_barrier_t gate;
static unsigned processed, waits, stop_on_error;
static struct d3d12_pipeline_state states[1025];
static void sync_worker(void)
{
    int rc = pthread_barrier_wait(&gate);
    assert(!rc || rc == PTHREAD_BARRIER_SERIAL_THREAD);
}
static void d3d12_pipeline_state_inc_ref(struct d3d12_pipeline_state *state)
{
    assert(++state->refs == 2);
}
static void d3d12_pipeline_state_dec_ref(struct d3d12_pipeline_state *state)
{
    assert(--state->refs == 1);
}
static int condvar_reltime_wait_timeout_seconds(pthread_cond_t *c, pthread_mutex_t *m, unsigned seconds)
{
    assert(seconds == 1);
    ++waits;
    if (stop_on_error) return -1;
    return pthread_cond_wait(c, m);
}
static int vkd3d_pipeline_library_disk_cache_save_pipeline_state(struct vkd3d_pipeline_library_disk_cache *c,
        const struct vkd3d_pipeline_library_disk_cache_item *item)
{
    if (!processed) {
        assert(!pthread_mutex_trylock(&c->lock));
        assert(!pthread_mutex_unlock(&c->lock));
        sync_worker();
        sync_worker();
    }
    assert(item->state && item->state->id == processed++);
    assert(item->state->refs == 2 && !item->state->attempts++);
    return processed % 7 ? S_OK : processed % 3 ? E_INVALIDARG : -2;
}
#include "queue.inc"

static void init(struct vkd3d_pipeline_library_disk_cache *c, struct d3d12_pipeline_library *library)
{
    memset(c, 0, sizeof(*c));
    c->thread_active = true;
    c->library = library;
    assert(!pthread_mutex_init(&c->lock, NULL));
    assert(!pthread_cond_init(&c->cond, NULL));
}
static void test_queue(void)
{
    struct vkd3d_pipeline_library_disk_cache c;
    struct d3d12_pipeline_library lib = {0};
    init(&c, &lib);
    const unsigned cap = ARRAY_SIZE(c.items[0]);
    assert(cap * 2 + 1 == ARRAY_SIZE(states));
    for (unsigned i = 0; i < ARRAY_SIZE(states); ++i) {
        states[i].id = i;
        states[i].refs = 1;
    }
    for (unsigned i = 0; i < cap; ++i)
        assert(vkd3d_pipeline_library_store_pipeline_to_disk_cache(&c, &states[i]) == S_OK);
    assert(vkd3d_pipeline_library_store_pipeline_to_disk_cache(&c, &states[2*cap]) == S_FALSE);
    assert(!pthread_barrier_init(&gate, NULL, 2));
    assert(!pthread_create(&c.thread, NULL, vkd3d_pipeline_library_disk_thread_main, &c));
    sync_worker();
    assert(!waits && c.bank == 1 && !c.items_count);
    for (unsigned i = cap; i < cap * 2; ++i)
        assert(vkd3d_pipeline_library_store_pipeline_to_disk_cache(&c, &states[i]) == S_OK);
    assert(vkd3d_pipeline_library_store_pipeline_to_disk_cache(&c, &states[2*cap]) == S_FALSE);
    assert(c.peak == cap && c.dropped == 2 && states[2*cap].refs == 1);
    sync_worker();
    vkd3d_pipeline_library_flush_disk_cache(&c);
    assert(!pthread_barrier_destroy(&gate));
    assert(processed == 2 * cap && !c.items_count);
    for (unsigned i = 0; i < 2 * cap; ++i)
        assert(states[i].refs == 1 && states[i].attempts == 1 && !c.items[i / cap][i % cap].state);
    init(&c, &lib);
    stop_on_error = 1;
    vkd3d_pipeline_library_disk_thread_main(&c);
    assert(c.worker_failed && vkd3d_pipeline_library_store_pipeline_to_disk_cache(&c, &states[0]) == S_FALSE);
    assert(states[0].refs == 1 && !c.items_count);
    assert(!pthread_mutex_destroy(&c.lock) && !pthread_cond_destroy(&c.cond));
}

static unsigned destroyed[3];
#define VK_CALL(x) (x)
#define d3d12_pipeline_state_destroy_shader_modules(o, d) ((void)(o))
#define d3d12_pipeline_state_free_cached_desc(p) (++*(p))
static void vkDestroyPipeline(int device, int pipeline, void *allocator)
{
    assert(device == 42 && pipeline >= 1 && pipeline <= 2 && !allocator && !destroyed[pipeline]++);
}
static void test_failure(void)
{
    struct { int vk_device; } d = {42}, *device = &d;
    for (int mask = 0; mask < 4; ++mask) {
        struct d3d12_pipeline_state s = {0}, *object = &s;
        s.pipeline_type = mask & 1 ? VKD3D_PIPELINE_TYPE_GRAPHICS : VKD3D_PIPELINE_TYPE_MESH_GRAPHICS;
        s.graphics.pipeline = mask & 1;
        s.graphics.library = mask & 2;
        memset(destroyed, 0, sizeof(destroyed));
#include "cleanup.inc"
        assert(destroyed[1] == !!(mask & 1) && destroyed[2] == !!(mask & 2) && s.graphics.cached_desc == 1);
    }
}
int main(void)
{
    test_failure();
    test_queue();
    puts("VKD3D PSO queue passed dual-bank pressure, ordered drain, write and wait failures, graphics cleanup");
}
