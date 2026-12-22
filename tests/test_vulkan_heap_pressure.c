/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Link the SDK's real locked mspaces and host kernel. Constrain physical
 * growth and inject individual kernel failures, never wrap malloc/free. */
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "host_kernel.h"
#include "ps5platform/heap.h"
#include "ps5platform/kernel.h"

#include "init.inc"

enum { UNIT = 65536, STEP = 4 << 20, FILL = STEP - 8192, WORDS = 20480, PM4 = WORDS * 4 };
static size_t limit = SIZE_MAX;
static unsigned regular, compact, units, successes;
static int64_t physical[2];
static unsigned char *full, *peer, *record;
static pthread_barrier_t sync_point;

int32_t __real_sceKernelAllocateDirectMemory(int64_t, int64_t, size_t, size_t, int, int64_t *);
int32_t __wrap_sceKernelAllocateDirectMemory(int64_t low, int64_t high, size_t bytes,
                                            size_t align, int kind, int64_t *at)
{
    if (limit != SIZE_MAX) {
        if (bytes == STEP) ++regular;
        if (bytes == 2 * UNIT) ++compact;
        if (bytes > limit) return (int32_t)UINT32_C(0x8002000c);
        assert(bytes == UNIT && align == UNIT && kind == PS5_KERNEL_DIRECT_TYPE_CPU);
        ++units;
        /* Deliberately separate the physical pages. A contiguous virtual
         * result must work across an actual discontinuity in the memfd. */
        if (successes == 1 && low < physical[0] + 2 * UNIT) low = physical[0] + 2 * UNIT;
    }
    int32_t rc = __real_sceKernelAllocateDirectMemory(low, high, bytes, align, kind, at);
    if (!rc && limit != SIZE_MAX) {
        assert(successes < 2);
        physical[successes++] = *at;
    }
    return rc;
}

#ifndef BASELINE
enum teardown { NO_FAULT, FAIL_UNMAP, FAIL_RESERVE, FAIL_RELEASE };
static enum teardown teardown_fault;
static unsigned unmaps, releases;
static uintptr_t quarantine_va;
static int64_t quarantine_physical;

int32_t __real_sceKernelMunmap(void *, size_t);
int32_t __wrap_sceKernelMunmap(void *at, size_t length)
{
    if (teardown_fault && ++unmaps == 2) {
        assert((uintptr_t)at == quarantine_va && length == UNIT);
        if (teardown_fault == FAIL_UNMAP) return (int32_t)UINT32_C(0x80020016);
    }
    return __real_sceKernelMunmap(at, length);
}

int32_t __real_sceKernelReleaseDirectMemory(int64_t, size_t);
int32_t __wrap_sceKernelReleaseDirectMemory(int64_t start, size_t length)
{
    if (teardown_fault && ++releases == 2) {
        assert(teardown_fault == FAIL_RELEASE && start == quarantine_physical && length == UNIT);
        return (int32_t)UINT32_C(0x80020016);
    }
    return __real_sceKernelReleaseDirectMemory(start, length);
}
#endif

static void check_heap(unsigned arenas, unsigned segments, size_t bytes)
{
    struct ps5_heap_stats stats;
    ps5_heap_stats(&stats);
    assert(stats.arenas == arenas && stats.segments == segments && stats.mapped_bytes == bytes);
    assert(!stats.libc_fallbacks && host_direct_allocations() == segments);
}

#ifndef BASELINE
static unsigned char value(size_t i)
{
    return (unsigned char)((i * 29u) ^ (i >> 9) ^ (i >> 16) ^ 0x53u);
}

static void fill_record(unsigned char *p)
{
    assert(p && !((uintptr_t)p & 31) && ps5_heap_owns(p) && ps5_heap_usable_size(p) >= PM4);
    for (size_t i = 0; i < PM4; ++i) p[i] = value(i);
}

static void check_record(const unsigned char *p)
{
    for (size_t i = 0; i < PM4; ++i) assert(p[i] == value(i));
    for (size_t i = 0; i < FILL; ++i) assert(full[i] == 0xa5);
}
#endif

static void fill_arena(void)
{
    assert(!host_direct_allocations());
    full = ps5_heap_malloc(FILL);
    assert(full && ps5_heap_owns(full) && ps5_heap_usable_size(full) >= FILL);
    memset(full, 0xa5, FILL);
    check_heap(1, 1, STEP);
}

static void rendezvous(void)
{
    int rc = pthread_barrier_wait(&sync_point);
    assert(!rc || rc == PTHREAD_BARRIER_SERIAL_THREAD);
}

static void *worker(void *unused)
{
    (void)unused;
    fill_arena();
    rendezvous();
    rendezvous();
    record = ps5_heap_malloc(PM4);
#ifdef BASELINE
    assert(!record && regular && !successes);
#else
    fill_record(record);
    struct ps5_heap_stats stats;
    ps5_heap_stats(&stats);
    assert(((uintptr_t)record - stats.range_base) / STEP == ((uintptr_t)peer - stats.range_base) / STEP);
    /* Realloc and free while the calling thread is still bound to its
     * original, full arena. The block's own mspace must remain authoritative. */
    record = ps5_heap_realloc(record, 2 * PM4);
    assert(record && ps5_heap_usable_size(record) >= 2 * PM4 && !((uintptr_t)record & 31));
    check_record(record);
    ps5_heap_free(record);
    /* The peer can reuse the dirty object. A calloc must clear all
     * bytes even if the block was previously served to another owner. */
    record = ps5_heap_calloc(WORDS, sizeof(uint32_t));
    assert(record && ps5_heap_usable_size(record) >= PM4 && ps5_heap_owns(record));
    for (size_t i = 0; i < PM4; ++i) assert(!record[i]);
    ps5_heap_free(record);
    assert(!ps5_heap_calloc(SIZE_MAX / 2 + 1, 2));
    assert(!ps5_heap_calloc(SIZE_MAX, PM4));
    record = ps5_heap_malloc(PM4);
    fill_record(record);
#endif
    check_heap(2, 2, 2 * STEP);
    return NULL;
}

static void test_peer(void)
{
    pthread_t thread;
    assert(!pthread_barrier_init(&sync_point, NULL, 2));
    assert(!pthread_create(&thread, NULL, worker, NULL));
    rendezvous();
    peer = ps5_heap_malloc(UNIT);
    assert(peer && ps5_heap_owns(peer));
    memset(peer, 0x39, UNIT);
    check_heap(2, 2, 2 * STEP);
    limit = 0;
    rendezvous();
    assert(!pthread_join(thread, NULL));
    assert(!pthread_barrier_destroy(&sync_point));
    check_heap(2, 2, 2 * STEP);
    assert(!successes);
    for (size_t i = 0; i < UNIT; ++i) assert(peer[i] == 0x39);
#ifdef BASELINE
    puts("R109: 80 KiB recording refused with space in a different ready arena");
#else
    check_record(record);
    ps5_heap_free(record);
    puts("Vulkan heap: 80 KiB peer allocation, calloc, overflow, realloc and free without growth passed");
#endif
    ps5_heap_free(peer);
    ps5_heap_free(full);
}

static void test_fragmented(int failure)
{
    fill_arena();
    limit = UNIT;
    if (failure) {
        host_fail(failure, 2);
        assert(!ps5_heap_malloc(PM4));
        host_fail(HOST_CALL_NONE, 0);
        assert(regular && compact && units == 2);
        assert(successes == (failure == HOST_CALL_ALLOCATE ? 1u : 2u));
        check_heap(1, 1, STEP);
        for (size_t i = 0; i < FILL; ++i) assert(full[i] == 0xa5);
        regular = compact = units = successes = 0;
    }
    record = ps5_heap_malloc(PM4);
#ifdef BASELINE
    assert(!record && regular && !successes);
    check_heap(1, 1, STEP);
    puts("R109: 80 KiB recording refused with a 64 KiB physical extent limit");
#else
    fill_record(record);
    assert(regular && compact && units == 2 && successes == 2);
    assert(physical[1] >= physical[0] + 2 * UNIT);
    check_heap(1, 3, STEP + 2 * UNIT);
    check_record(record);
    uintptr_t prior = (uintptr_t)record;
    ps5_heap_free(record);
    check_heap(1, 1, STEP);
    /* The standalone mapping must return both physical extents. Reuse
     * the same VA and verify zero initialization across the boundary. */
    regular = compact = units = successes = 0;
    record = ps5_heap_calloc(WORDS, sizeof(uint32_t));
    assert(record && (uintptr_t)record == prior && successes == 2 && units == 2);
    check_heap(1, 3, STEP + 2 * UNIT);
    for (size_t i = 0; i < PM4; ++i) assert(!record[i]);
    ps5_heap_free(record);
    check_heap(1, 1, STEP);
    printf("Vulkan heap: 80 KiB across disjoint 64 KiB runs, injected failure %d and retry passed\n", failure);
#endif
    ps5_heap_free(full);
}

#ifndef BASELINE
static void test_teardown(enum teardown failure)
{
    fill_arena();
    limit = UNIT;
    record = ps5_heap_malloc(PM4);
    fill_record(record);
    assert(successes == 2 && physical[1] >= physical[0] + 2 * UNIT);
    uintptr_t base = (uintptr_t)record & ~(uintptr_t)(UNIT - 1);
    quarantine_va = base + UNIT;
    quarantine_physical = physical[1];
    const int64_t released_physical = physical[0];
    /* Keep a later pair live to exercise compaction of the sorted table
     * through the failed teardown and the next first-fit search. */
    successes = 0;
    unsigned char *witness = ps5_heap_malloc(PM4);
    assert(witness && successes == 2);
    memset(witness, 0x7b, PM4);
    check_heap(1, 5, STEP + 4 * UNIT);
    check_record(record);

    teardown_fault = failure;
    if (failure == FAIL_RESERVE) host_fail(HOST_CALL_RESERVE, 2);
    ps5_heap_free(record);
    host_fail(HOST_CALL_NONE, 0);
    teardown_fault = NO_FAULT;
    assert(unmaps == 2 && releases == (failure == FAIL_RELEASE ? 2u : 1u));
    check_heap(1, 4, STEP + 3 * UNIT);
    for (size_t i = 0; i < PM4; ++i) assert(witness[i] == 0x7b);

    successes = 0;
    record = ps5_heap_malloc(PM4);
    assert(record && successes == 2);
    uintptr_t next = (uintptr_t)record & ~(uintptr_t)(UNIT - 1);
    assert(next + 2 * UNIT <= quarantine_va || next >= quarantine_va + UNIT);
    assert(physical[0] == released_physical && physical[1] != quarantine_physical);
    fill_record(record);
    check_heap(1, 6, STEP + 5 * UNIT);
    check_record(record);
    for (size_t i = 0; i < PM4; ++i) assert(witness[i] == 0x7b);
    ps5_heap_free(witness);
    check_record(record);
    ps5_heap_free(record);
    check_heap(1, 2, STEP + UNIT);
    ps5_heap_free(full);
    check_heap(1, 2, STEP + UNIT);
    printf("Vulkan heap: second teardown failure %d quarantined exactly one 64 KiB owner, no alias or reuse\n",
           (int)failure);
}
#endif

int main(int argc, char **argv)
{
    assert(argc == 2);
    if (!strcmp(argv[1], "peer")) test_peer();
    else if (!strcmp(argv[1], "split")) test_fragmented(HOST_CALL_NONE);
    else if (!strcmp(argv[1], "allocate")) test_fragmented(HOST_CALL_ALLOCATE);
    else if (!strcmp(argv[1], "map")) test_fragmented(HOST_CALL_MAP);
#ifndef BASELINE
    else if (!strcmp(argv[1], "unmap")) test_teardown(FAIL_UNMAP);
    else if (!strcmp(argv[1], "reserve")) test_teardown(FAIL_RESERVE);
    else if (!strcmp(argv[1], "release")) test_teardown(FAIL_RELEASE);
#endif
    else return 2;
    return 0;
}
