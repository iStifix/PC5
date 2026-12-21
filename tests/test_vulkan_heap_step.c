/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "host_kernel.h"
#include "ps5platform/heap.h"

enum { MIB = 1 << 20, WORKERS = 8, BURSTS = 15 };
static unsigned char *initial[WORKERS], *burst[WORKERS][BURSTS];
static unsigned marked;
static pthread_barrier_t gate;

__attribute__((constructor(101))) static void marker(void) { marked = 1; }
#if STEP_MIB == 4
#include "init.inc"
#endif

__attribute__((constructor(103))) static void first_allocation(void)
{
    struct ps5_heap_stats stats;
    assert(marked && !host_direct_allocations());
    initial[0] = ps5_heap_malloc(17);
    assert(initial[0] && ps5_heap_owns(initial[0]));
    ps5_heap_stats(&stats);
    assert(stats.mapped_bytes == STEP_MIB * MIB && stats.arenas == 1 && stats.segments == 1);
}

static void rendezvous(void)
{
    int rc = pthread_barrier_wait(&gate);
    assert(!rc || rc == PTHREAD_BARRIER_SERIAL_THREAD);
}
static void *worker(void *arg)
{
    uintptr_t i = (uintptr_t)arg;
    initial[i] = ps5_heap_memalign(256, 256 * 1024);
    assert(initial[i] && !((uintptr_t)initial[i] & 255));
    memset(initial[i], (int)i, 256 * 1024);
    rendezvous();
    rendezvous();
    /* Simultaneous command storage and shader scratch, 60 MiB per
     * worker. Enough to exercise repeated growth and cross-arena frees. */
    for (unsigned j = 0; j < BURSTS; ++j) {
        size_t size = 4 * MIB - 8192;
        unsigned char *p = ps5_heap_malloc(size);
        assert(p && ps5_heap_owns(p) && ps5_heap_usable_size(p) >= size);
        p[0] = (unsigned char)i;
        p[size - 1] = (unsigned char)j;
        burst[i][j] = p;
    }
    return NULL;
}

int main(void)
{
    pthread_t workers[WORKERS - 1];
    struct ps5_heap_stats stats;
    assert(!pthread_barrier_init(&gate, NULL, WORKERS));
    for (uintptr_t i = 1; i < WORKERS; ++i)
        assert(!pthread_create(&workers[i - 1], NULL, worker, (void *)i));
    rendezvous();
    ps5_heap_stats(&stats);
    assert(stats.arenas == WORKERS && stats.segments == WORKERS && !stats.libc_fallbacks);
    assert(stats.mapped_bytes == WORKERS * STEP_MIB * MIB);
    printf("Vulkan heap %u MiB, eight arenas %zu MiB", STEP_MIB, stats.mapped_bytes / MIB);
    rendezvous();
    for (unsigned i = 0; i < WORKERS - 1; ++i) assert(!pthread_join(workers[i], NULL));
    assert(!pthread_barrier_destroy(&gate));
    ps5_heap_stats(&stats);
    assert(stats.mapped_bytes >= (WORKERS - 1) * BURSTS * (4 * MIB - 8192));
    assert(stats.segments <= WORKERS + (WORKERS - 1) * BURSTS && !stats.libc_fallbacks);
    assert(host_direct_allocations() == stats.segments);
    printf(", burst %zu MiB in %u segments", stats.mapped_bytes / MIB, stats.segments);
    for (unsigned j = 0; j < BURSTS; ++j) {
        for (unsigned i = 1; i < WORKERS; ++i) {
            unsigned char *p = burst[i][j];
            assert(p[0] == i && p[4 * MIB - 8193] == j);
            ps5_heap_free(p);
        }
    }
    for (unsigned i = 1; i < WORKERS; ++i) {
        unsigned char *p = ps5_heap_realloc(initial[i], 512 * 1024);
        assert(p && p[0] == i && p[256 * 1024 - 1] == i);
        ps5_heap_free(p);
    }
    ps5_heap_free(initial[0]);
    ps5_heap_stats(&stats);
    printf(", after frees %zu MiB\n", stats.mapped_bytes / MIB);
    assert(host_direct_allocations() == stats.segments);
    host_fail(HOST_CALL_ALLOCATE, -1);
    assert(!ps5_heap_malloc(96 * MIB));
    host_fail(HOST_CALL_NONE, 0);
    unsigned char *large = ps5_heap_malloc(96 * MIB);
    assert(large && ps5_heap_owns(large));
    large[96 * MIB - 1] = 255;
    ps5_heap_free(large);
    struct ps5_heap_stats after;
    ps5_heap_stats(&after);
    assert(after.mapped_bytes == stats.mapped_bytes && after.segments == stats.segments);
}
