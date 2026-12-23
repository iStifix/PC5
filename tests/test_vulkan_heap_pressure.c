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
static int64_t physical[17];
static unsigned char *full, *peer, *record;
static pthread_barrier_t sync_point;
#ifndef BASELINE
/* A separate denial gate leaves the serial fault-injection counters
 * untouched while the eight-worker stress test runs. */
static unsigned no_growth, denied_growth;
unsigned radv_ps5_cs_pressure;
extern void *pc5_heap_try_growth(size_t bytes);
#endif

int32_t __real_sceKernelAllocateDirectMemory(int64_t, int64_t, size_t, size_t, int, int64_t *);
int32_t __wrap_sceKernelAllocateDirectMemory(int64_t low, int64_t high, size_t bytes,
                                            size_t align, int kind, int64_t *at)
{
#ifndef BASELINE
    if (__atomic_load_n(&no_growth, __ATOMIC_ACQUIRE)) {
        __atomic_fetch_add(&denied_growth, 1, __ATOMIC_RELAXED);
        return (int32_t)UINT32_C(0x8002000c);
    }
#endif
    if (limit != SIZE_MAX) {
        if (bytes == STEP) ++regular;
        if (bytes == 2 * UNIT) ++compact;
        if (bytes > limit) return (int32_t)UINT32_C(0x8002000c);
        assert(bytes >= UNIT && !(bytes % UNIT) && align == UNIT && kind == PS5_KERNEL_DIRECT_TYPE_CPU);
        ++units;
        /* Deliberately separate the physical pages. A contiguous virtual
         * result must work across an actual discontinuity in the memfd. */
        if (successes == 1 && low < physical[0] + 2 * UNIT) low = physical[0] + 2 * UNIT;
    }
    int32_t rc = __real_sceKernelAllocateDirectMemory(low, high, bytes, align, kind, at);
    if (!rc && limit != SIZE_MAX) {
        assert(successes < 17);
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
enum batch_fault {
    BATCH_NORMAL, BATCH_REFUSE, BATCH_PARTIAL, BATCH_BAD_COUNT, BATCH_NO_COUNT,
    BATCH_MOVED, BATCH_CHANGED, BATCH_ACCESS, BATCH_EXTRA, BATCH_QUERY, BATCH_STALLED,
    BATCH_FALSE_REFUSAL, BATCH_COALESCED
};
static enum batch_fault fault;
static unsigned batch_calls, batch_parts, queries, observed_unmaps, observed_releases;
static uintptr_t submitted_base;
static size_t submitted_bytes;
static int track_cleanup;
static unsigned mapped;
static unsigned move_scalar;
extern void pc5_heap_report(void);
extern int ps5p_heap_unmap(void *, size_t);

int32_t __real_sceKernelMapDirectMemory(void **, size_t, int, int, int64_t, size_t);
int32_t __wrap_sceKernelMapDirectMemory(void **address, size_t bytes, int prot, int flags,
                                        int64_t physical_start, size_t align)
{
    int32_t rc = __real_sceKernelMapDirectMemory(address, bytes, prot, flags, physical_start, align);
    if (!rc && move_scalar && !--move_scalar) *address = full;
    return rc;
}

struct map_entry {
    void *address;
    int64_t physical;
    size_t length;
    uint8_t protection, memory_type;
    uint16_t reserved;
    uint32_t operation;
};
_Static_assert(sizeof(struct map_entry) == 32, "Batch map entry");

/* The host kernel supplies the real direct allocations and fixed mappings.
 * Model the native batch ABI with these same calls in reverse order so an
 * incomplete result never implies a successfully mapped prefix. */
int sceKernelBatchMap(void *raw, int count, int *processed)
{
    struct map_entry *entries = raw;
    assert(count >= 2 && count <= 17 && (unsigned)count == successes);
    assert(processed && *processed == -1);
    ++batch_calls;
    batch_parts += count;
    submitted_base = (uintptr_t)entries[0].address;
    submitted_bytes = count * UNIT;
    assert(submitted_base && !(submitted_base % UNIT));
    mapped = 0;
    for (int i = 0; i < count; ++i) {
        const struct map_entry *entry = &entries[i];
        assert((uintptr_t)entry->address == submitted_base + i * UNIT && entry->length == UNIT);
        assert(entry->physical == physical[i] && !(entry->physical % UNIT));
        assert(entry->protection == (PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE));
        assert(entry->memory_type == PS5_KERNEL_DIRECT_TYPE_CPU && !entry->operation && !entry->reserved);
    }
    if (fault == BATCH_NO_COUNT) return -1;
    *processed = 0;
    if (fault == BATCH_REFUSE) return -1;
    for (int i = count; i-- > 0;) {
        struct map_entry *entry = &entries[i];
        void *at = entry->address;
        assert(!sceKernelMapDirectMemory(&at, UNIT, entry->protection, PS5_KERNEL_MAP_FIXED,
                                         entry->physical, UNIT) && at == entry->address);
        mapped |= 1u << i;
        ++*processed;
        if (fault == BATCH_PARTIAL) return -1;
        if (fault == BATCH_FALSE_REFUSAL) { *processed = 0; return -1; }
    }
    if (fault == BATCH_BAD_COUNT) *processed = count + 1;
    if (fault == BATCH_MOVED) entries[1].address = full;
    if (fault == BATCH_CHANGED) entries[1].physical = entries[0].physical;
    return 0;
}

int32_t __wrap_sceKernelQueryMemoryProtection(void *address, void **lo, void **hi, uint32_t *prot)
{
    uintptr_t delta = (uintptr_t)address - submitted_base;
    assert(delta < submitted_bytes && !(delta % PS5_KERNEL_PAGE_SIZE));
    ++queries;
    *lo = address;
    *hi = (unsigned char *)address + PS5_KERNEL_PAGE_SIZE;
    *prot = (mapped & (1u << (delta / UNIT))) ? PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE : 0;
    if (fault == BATCH_COALESCED) *hi = (void *)(submitted_base + submitted_bytes);
    if (delta == submitted_bytes - PS5_KERNEL_PAGE_SIZE) {
        if (fault == BATCH_QUERY) return -1;
        if (fault == BATCH_ACCESS) *prot = PS5_KERNEL_PROT_CPU_READ;
        if (fault == BATCH_EXTRA) *prot |= PS5_KERNEL_PROT_GPU_WRITE;
        if (fault == BATCH_STALLED) *hi = address;
    }
    return 0;
}

int32_t __real_sceKernelMunmap(void *, size_t);
int32_t __wrap_sceKernelMunmap(void *at, size_t length)
{
    if (track_cleanup) ++observed_unmaps;
    if (teardown_fault && ++unmaps == 2) {
        assert((uintptr_t)at == quarantine_va && length == UNIT);
        if (teardown_fault == FAIL_UNMAP) return (int32_t)UINT32_C(0x80020016);
    }
    return __real_sceKernelMunmap(at, length);
}

int32_t __real_sceKernelReleaseDirectMemory(int64_t, size_t);
int32_t __wrap_sceKernelReleaseDirectMemory(int64_t start, size_t length)
{
    if (track_cleanup) ++observed_releases;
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
#ifndef BASELINE
    record = pc5_heap_try_growth(2 * PM4);
    assert(record && ps5_heap_usable_size(record) >= 2 * PM4 && !regular && !compact && !units);
    ps5_heap_free(record);
#endif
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
#ifndef BASELINE
    if (radv_ps5_cs_pressure) limit = STEP; /* Growth would succeed. */
#endif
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
    if (radv_ps5_cs_pressure) {
        assert(!regular && !compact && !units && !successes);
        pc5_heap_report();
        puts("Vulkan heap: a free peer supplied all three 80 KiB requests before any 4 MiB kernel call");
    } else {
        assert(regular == 3);
        puts("Vulkan heap: 80 KiB peer allocation, calloc, overflow, realloc and free without growth passed");
    }
#endif
    ps5_heap_free(peer);
    ps5_heap_free(full);
}

static void test_fragmented(int failure)
{
    fill_arena();
    limit = UNIT;
#ifndef BASELINE
    assert(!pc5_heap_try_growth(2 * PM4));
    assert(!regular && !compact && !units && !successes);
    if (failure == HOST_CALL_MAP) fault = BATCH_REFUSE;
#endif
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
    assert(batch_calls == 1 && batch_parts == 2 && queries == 8);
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
    assert(batch_calls == (failure == HOST_CALL_MAP ? 1u : 2u));
    printf("Vulkan heap: 80 KiB across disjoint 64 KiB runs, injected failure %d and retry passed\n", failure);
#endif
    ps5_heap_free(full);
}

#ifndef BASELINE
/* Test-only access to the actual dlmalloc FOOTERS decoder in mspace.c.
 * Never inspect a chunk while a peer can be changing the adjacent header. */
extern const void *test_heap_owner(const void *mem);
extern int test_heap_hold(const void *owner);
extern void test_heap_release(const void *owner);
enum { THREADS = 8, BORROWERS = 6, ROUNDS = 256 };
static struct stress_lane {
    unsigned char *anchor, *block;
    const void *owner;
    size_t size;
    unsigned successes, refusals;
} lanes[THREADS];

static unsigned char tag(unsigned lane, unsigned round, size_t byte)
{
    return (unsigned char)(byte * 17u + (byte >> 13) + round * 23u + lane * 29u);
}

static void *stress_worker(void *arg)
{
    unsigned id = (unsigned)(uintptr_t)arg;
    struct stress_lane *lane = &lanes[id];
    lane->size = id < BORROWERS ? FILL : UNIT;
    lane->anchor = ps5_heap_malloc(lane->size);
    assert(lane->anchor && ps5_heap_owns(lane->anchor));
    memset(lane->anchor, 0xc0 + id, lane->size);
    rendezvous();
    lane->owner = test_heap_owner(lane->anchor);
    assert(lane->owner);
    rendezvous();
    if (!id) {
        check_heap(THREADS, THREADS, THREADS * STEP);
        for (unsigned i = 0; i < THREADS; ++i)
            for (unsigned j = i + 1; j < THREADS; ++j)
                assert(lanes[i].owner != lanes[j].owner);
        __atomic_store_n(&no_growth, 1, __ATOMIC_RELEASE);
    }
    rendezvous();

    /* Both donors hold their own arena while six borrowers make a
     * nonblocking pass. A blocking fallback would strand the borrowers
     * before the release barrier and trip the process watchdog. */
    if (id >= BORROWERS) assert(test_heap_hold(lane->owner));
    rendezvous();
    if (id < BORROWERS) assert(!ps5_heap_malloc(PM4));
    rendezvous();
    if (id >= BORROWERS) test_heap_release(lane->owner);
    rendezvous();

    /* First give each borrower one uncontested turn. During subsequent
     * waves a nonblocking peer attempt may fail if both owners are busy.
     * No test lock spans a heap call. Barriers delimit each lifetime. */
    for (unsigned round = 0; round < BORROWERS + ROUNDS; ++round) {
        int attempt = round >= BORROWERS || round == id;
        lane->block = attempt ? ps5_heap_malloc(PM4) : NULL;
        if (lane->block) {
            assert(!((uintptr_t)lane->block & 31) && ps5_heap_owns(lane->block));
            for (size_t i = 0; i < PM4; ++i) lane->block[i] = tag(id, round, i);
            ++lane->successes;
        } else if (attempt) {
            assert(round >= BORROWERS);
            ++lane->refusals;
        }
        rendezvous();
        unsigned from = (id + THREADS - 1) % THREADS;
        unsigned char *received = lanes[from].block;
        if (received) {
            const void *owner = test_heap_owner(received);
            assert(owner == lanes[BORROWERS].owner || owner == lanes[BORROWERS + 1].owner);
            if (from < BORROWERS) assert(owner != lanes[from].owner);
            assert(ps5_heap_usable_size(received) >= PM4);
            for (size_t i = 0; i < PM4; ++i) assert(received[i] == tag(from, round, i));
        }
        rendezvous();
        if (received) ps5_heap_free(received);
        rendezvous();
    }
    for (size_t i = 0; i < lane->size; ++i) assert(lane->anchor[i] == (unsigned char)(0xc0 + id));
    return NULL;
}

static void test_stress(void)
{
    pthread_t threads[THREADS];
    assert(!pthread_barrier_init(&sync_point, NULL, THREADS));
    for (uintptr_t i = 0; i < THREADS; ++i)
        assert(!pthread_create(&threads[i], NULL, stress_worker, (void *)i));
    for (unsigned i = 0; i < THREADS; ++i) assert(!pthread_join(threads[i], NULL));
    assert(!pthread_barrier_destroy(&sync_point));
    check_heap(THREADS, THREADS, THREADS * STEP);
    unsigned borrowed = 0, misses = 0;
    for (unsigned i = 0; i < THREADS; ++i) {
        assert(lanes[i].successes + lanes[i].refusals == ROUNDS + (i < BORROWERS));
        if (i < BORROWERS) {
            assert(lanes[i].successes);
            borrowed += lanes[i].successes;
            misses += lanes[i].refusals;
        }
        ps5_heap_free(lanes[i].anchor);
    }
    unsigned denied = __atomic_load_n(&denied_growth, __ATOMIC_RELAXED);
    assert(denied && borrowed > BORROWERS && !successes);
    printf("Vulkan heap: 8 active arenas, six forced busy refusals, %u peer handoffs, %u other refusals, %u growth calls denied\n",
           borrowed, misses, denied);
}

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

static void test_batch_sizes(void)
{
    fill_arena();
    limit = UNIT;
    for (unsigned count = 2; count <= 17; ++count) {
        /* The 1 MiB upper limit needs one further unit for the footer. */
        size_t size = count == 17 ? 16 * UNIT : count * UNIT - 8192;
        successes = queries = 0;
        fault = count == 17 ? BATCH_COALESCED : BATCH_NORMAL;
        record = ps5_heap_malloc(size);
        assert(record && ps5_heap_owns(record) && ps5_heap_usable_size(record) >= size);
        assert(batch_calls == count - 1 && successes == count);
        assert(queries == (count == 17 ? 1 : count * UNIT / PS5_KERNEL_PAGE_SIZE));
        assert(test_heap_owner(record) == test_heap_owner(full));
        check_heap(1, 1 + count, STEP + count * UNIT);
        for (size_t i = 0; i < size; ++i) record[i] = value(i);
        for (size_t i = 0; i < size; ++i) assert(record[i] == value(i));
        ps5_heap_free(record);
        check_heap(1, 1, STEP);
    }
    assert(batch_parts == 152);
    pc5_heap_report();
    ps5_heap_free(full);
    puts("Vulkan heap: all 2..17 batch widths, fixed CPU mapping, owner footer and teardown passed");
}

static void test_batch_failure(enum batch_fault mode)
{
    fill_arena();
    limit = UNIT;
    fault = mode;
    track_cleanup = 1;
    record = ps5_heap_malloc(PM4);
    assert(batch_calls == 1 && !observed_unmaps && !observed_releases);
    if (mode == BATCH_REFUSE) {
        fill_record(record);
        check_record(record);
        assert(queries == 8);
        ps5_heap_free(record);
        check_heap(1, 1, STEP);
    } else {
        assert(!record);
        check_heap(1, 3, STEP + 2 * UNIT);
        /* Even a direct request to tear down an apparently complete span
         * may not remove any uncertain mapping, including the last page. */
        assert(ps5p_heap_unmap((void *)submitted_base, submitted_bytes) < 0);
        assert(ps5p_heap_unmap((void *)(submitted_base + UNIT), UNIT) < 0);
        assert(!observed_unmaps && !observed_releases);
    }
    track_cleanup = 0;
    successes = 0;
    fault = BATCH_NORMAL;
    record = ps5_heap_malloc(PM4);
    assert(batch_calls == 1 && successes == 2);
    if (mode != BATCH_REFUSE) assert((uintptr_t)record >= submitted_base + submitted_bytes);
    fill_record(record);
    check_record(record);
    ps5_heap_free(record);
    if (mode == BATCH_REFUSE) check_heap(1, 1, STEP);
    else check_heap(1, 3, STEP + 2 * UNIT);
    pc5_heap_report();
    ps5_heap_free(full);
    printf("Vulkan heap: batch status %u disables future submissions and preserves owners\n", (unsigned)mode);
}

extern void *__wrap_malloc(size_t);
extern void __wrap_free(void *);

static void test_sdk_wrapper(void)
{
    struct ps5_heap_stats stats;
    fill_arena();
    radv_ps5_cs_pressure = 1;
    limit = 0;
    unsigned char *borrowed = __wrap_malloc(PM4);
    assert(borrowed && !ps5_heap_owns(borrowed) && regular == 1 && compact == 1);
    memset(borrowed, 0x71, PM4);

    limit = UNIT;
    record = __wrap_malloc(PM4);
    fill_record(record);
    assert(regular == 2 && compact == 2 && successes == 2);
    ps5_heap_stats(&stats);
    assert(stats.libc_fallbacks == 1 && stats.mapped_bytes == STEP + 2 * UNIT);
    __wrap_free(record);
    ps5_heap_stats(&stats);
    assert(stats.mapped_bytes == STEP && host_direct_allocations() == 1);
    for (size_t i = 0; i < PM4; ++i) assert(borrowed[i] == 0x71);
    __wrap_free(borrowed);
    assert(host_direct_allocations() == 1);
    __wrap_free(full);
    puts("Vulkan heap: SDK malloc/free dispatch returned a split recording and a libc recording to their owners");
}

static void test_scalar_only(void)
{
    fill_arena();
    limit = 2 * UNIT;
    /* Two 128 KiB extents fall outside the validated batch profile. */
    record = ps5_heap_malloc(4 * UNIT - 8192);
    assert(record && successes == 2 && !batch_calls);
    check_heap(1, 3, STEP + 4 * UNIT);
    ps5_heap_free(record);
    check_heap(1, 1, STEP);
    limit = UNIT;
    successes = 0;
    fault = BATCH_REFUSE;
    move_scalar = 2;
    track_cleanup = 1;
    assert(!ps5_heap_malloc(PM4));
    assert(batch_calls == 1 && observed_unmaps == 1 && observed_releases == 1);
    assert(ps5p_heap_unmap((void *)(submitted_base + UNIT), UNIT) < 0);
    assert(observed_unmaps == 1 && observed_releases == 1);
    check_heap(1, 2, STEP + UNIT);
    for (size_t i = 0; i < FILL; ++i) assert(full[i] == 0xa5);
    ps5_heap_free(full);
    puts("Vulkan heap: larger extents stay scalar and unexpected scalar address is never unmapped");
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
    else if (!strcmp(argv[1], "stress")) test_stress();
    else if (!strcmp(argv[1], "early_peer")) {
        radv_ps5_cs_pressure = 1;
        test_peer();
    } else if (!strcmp(argv[1], "early_busy")) {
        radv_ps5_cs_pressure = 1;
        test_stress();
    } else if (!strcmp(argv[1], "early_split")) {
        radv_ps5_cs_pressure = 1;
        test_fragmented(HOST_CALL_NONE);
    }
    else if (!strcmp(argv[1], "sizes")) test_batch_sizes();
    else if (!strcmp(argv[1], "scalar")) test_scalar_only();
    else if (!strcmp(argv[1], "wrapper")) test_sdk_wrapper();
    else if (!strcmp(argv[1], "refuse")) test_batch_failure(BATCH_REFUSE);
    else if (!strcmp(argv[1], "partial")) test_batch_failure(BATCH_PARTIAL);
    else if (!strcmp(argv[1], "bad_count")) test_batch_failure(BATCH_BAD_COUNT);
    else if (!strcmp(argv[1], "no_count")) test_batch_failure(BATCH_NO_COUNT);
    else if (!strcmp(argv[1], "moved")) test_batch_failure(BATCH_MOVED);
    else if (!strcmp(argv[1], "changed")) test_batch_failure(BATCH_CHANGED);
    else if (!strcmp(argv[1], "access")) test_batch_failure(BATCH_ACCESS);
    else if (!strcmp(argv[1], "extra")) test_batch_failure(BATCH_EXTRA);
    else if (!strcmp(argv[1], "query")) test_batch_failure(BATCH_QUERY);
    else if (!strcmp(argv[1], "stalled")) test_batch_failure(BATCH_STALLED);
    else if (!strcmp(argv[1], "false_refusal")) test_batch_failure(BATCH_FALSE_REFUSAL);
#endif
    else return 2;
    return 0;
}
