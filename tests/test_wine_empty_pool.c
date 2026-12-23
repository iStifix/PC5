/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <assert.h>
#define __real_open open
#define __real_close close
#define __real_unlink unlink
#include <time.h>
static unsigned long long sampled_ns = 1, query_cost;
static int pool_clock(clockid_t id, struct timespec *ts)
{
    assert(id == CLOCK_MONOTONIC);
    ts->tv_sec = sampled_ns / 1000000000;
    ts->tv_nsec = sampled_ns % 1000000000;
    return 0;
}
#define clock_gettime pool_clock
#include "pw_wine_dmem_ps5.c"
#undef clock_gettime

#define NO_MEMORY ((int32_t)0x8002000cu)
#define TRY_AGAIN ((int32_t)0x80020023u)
#define DIRECT_BYTES (UINT64_C(12288) << 20)
static size_t pool = DIRECT_BYTES;
static unsigned size_calls, polls;
static int status;
static int64_t first;
static size_t length;
enum layout { SINGLE, ISOLATED, MALFORMED, TRANSIENT, FRAGMENTS };
static enum layout layout;
enum { FRAGMENT_COUNT = 12000 };
static struct { unsigned page, count; } holes[FRAGMENT_COUNT];
static unsigned hole_count, found, reverse_order;
static unsigned char seen[FRAGMENT_COUNT];
static unsigned fault_query, restarted, first_queries;
static int malformed_query;

/* ASan keeps the adapter's operations table alive. Sampling may never
 * allocate, alter mappings or release a single page through this table. */
int sceKernelReserveVirtualRange(void **p, size_t n, int flags, size_t align)
{
    (void)p; (void)n; (void)flags; (void)align;
    abort();
}
int sceKernelAllocateMainDirectMemory(size_t n, size_t align, int type, int64_t *at)
{
    (void)n; (void)align; (void)type; (void)at;
    abort();
}
int sceKernelMapDirectMemory(void **p, size_t n, int prot, int flags, int64_t at, size_t align)
{
    (void)p; (void)n; (void)prot; (void)flags; (void)at; (void)align;
    abort();
}
int sceKernelMprotect(const void *p, size_t n, int prot) { (void)p; (void)n; (void)prot; abort(); }
int sceKernelMunmap(void *p, size_t n) { (void)p; (void)n; abort(); }
int sceKernelReleaseDirectMemory(int64_t at, size_t n) { (void)at; (void)n; abort(); }

size_t sceKernelGetDirectMemorySize(void)
{
    ++size_calls;
    return pool;
}

int sceKernelAvailableDirectMemorySize(int64_t lo, int64_t hi, size_t align, int64_t *at, size_t *bytes)
{
    assert(!dmem.lock && align == PAGE && lo >= 0 && hi > lo && (size_t)hi <= pool);
    assert(!(lo % PAGE) && !(hi % PAGE));
    /* No second root query. A competing allocation could change the result. */
    if (fault_query && !lo && (size_t)hi == pool && polls) {
        assert(!restarted && polls <= 512 && polls >= fault_query);
        restarted = 1;
        first_queries = polls;
        memset(seen, 0, sizeof(seen));
        found = 0;
    } else assert((!lo && (size_t)hi == pool) == !polls);
    ++polls;
    sampled_ns += query_cost;
    if (polls == fault_query) {
        *at = lo + 1;
        *bytes = PAGE;
        errno = EAGAIN;
        return malformed_query ? 0 : TRY_AGAIN;
    }
    if (layout == FRAGMENTS) {
        unsigned left = 0, right = hole_count;
        while (left < right) {
            unsigned mid = (left + right) / 2;
            if (holes[mid].page < (unsigned)(lo / PAGE)) left = mid + 1;
            else right = mid;
        }
        if (left == hole_count || holes[left].page >= (unsigned)(hi / PAGE)) return NO_MEMORY;
        /* The generated physical runs are monotonically non-increasing
         * in count from the selected end, so the first is the largest. */
        if (reverse_order) {
            right = hole_count;
            while (left < right) {
                unsigned mid = (left + right) / 2;
                if (holes[mid].page < (unsigned)(hi / PAGE)) left = mid + 1;
                else right = mid;
            }
            --left;
        }
        assert(!seen[left] && holes[left].page >= (unsigned)(lo / PAGE));
        assert(holes[left].page + holes[left].count <= (unsigned)(hi / PAGE));
        seen[left] = 1;
        ++found;
        *at = (int64_t)holes[left].page * PAGE;
        *bytes = (size_t)holes[left].count * PAGE;
        return 0;
    }
    if (layout == ISOLATED) {
        int64_t page = (lo / PAGE + 1) & ~INT64_C(1);
        if (page * PAGE >= hi) return NO_MEMORY;
        *at = page * PAGE;
        *bytes = PAGE;
        return 0;
    }
    if (polls == 1) {
        *at = first;
        *bytes = length;
        return status;
    }
    /* Invalid subqueries must not inflate or erase a valid first result. */
    *at = lo;
    *bytes = PAGE;
    if (layout == TRANSIENT) return TRY_AGAIN;
    if (layout == MALFORMED) {
        if (!lo) ++*at;
        else --*bytes;
        return 0;
    }
    return NO_MEMORY;
}

enum path { PULSE, REQUEST, RECOUNT };
static void check(enum path path, size_t threshold, size_t expected, size_t capacity,
                  size_t extent, unsigned sizes, unsigned calls)
{
    size_t cap = SIZE_MAX, largest = SIZE_MAX;
    size_calls = polls = 0;
    size_t available = path == RECOUNT ? __wine_ps5_pool_recount(threshold, &cap, &largest) :
                       __wine_ps5_pool_available(threshold, &cap, path == PULSE ? NULL : &largest);
    assert(available == expected && cap == capacity);
    assert(largest == (path == PULSE ? SIZE_MAX : extent));
    assert(size_calls == sizes && polls == calls);
}

static void all_paths(size_t cap, unsigned sizes, unsigned calls)
{
    for (unsigned i = PULSE; i <= RECOUNT; ++i)
        check(i, 2u << 20, 0, cap, 0, sizes, calls);
}

static size_t build_fragments(unsigned count, unsigned reverse)
{
    assert(count <= FRAGMENT_COUNT);
    layout = FRAGMENTS;
    hole_count = count;
    reverse_order = reverse;
    unsigned cursor = 0, total = 0;
    for (unsigned i = 0; i < count; ++i) {
        unsigned rank = reverse ? count - i - 1 : i;
        unsigned pages = !rank ? 1536 : rank < 2954 ? 9 : 8;
        holes[i].page = cursor;
        holes[i].count = pages;
        total += pages;
        cursor += pages + 1;
    }
    assert((size_t)cursor * PAGE <= pool);
    return (size_t)total * PAGE;
}

static size_t sample_extended(size_t target, size_t expected_pool, size_t expected_largest,
                              unsigned expect_flags, unsigned expected_queries)
{
    size_t capacity = SIZE_MAX, largest = SIZE_MAX;
    unsigned flags = UINT32_MAX, queries = UINT32_MAX;
    polls = size_calls = found = 0;
    memset(seen, 0, sizeof(seen));
    errno = EDOM;
    size_t got = __wine_ps5_pool_recount_ex(target, &capacity, &largest, &flags, &queries);
    assert(errno == EDOM && flags == expect_flags && queries == polls);
    assert(capacity == expected_pool && largest == expected_largest);
    if (expected_queries != UINT32_MAX) assert(queries == expected_queries);
    return got;
}

static void test_fragmented_recovery(void)
{
    const size_t request = UINT64_C(1605763072), largest = 24u << 20;
    size_t capacity, extent;
    /* A synthetic layout reproducing the measured first 4097 hits
     * and largest extent. It makes no claim about unobserved PS5 runs. */
    size_t total = build_fragments(FRAGMENT_COUNT, 0);
    polls = found = 0;
    memset(seen, 0, sizeof(seen));
    size_t legacy = __wine_ps5_pool_recount(request, &capacity, &extent);
    assert(legacy == 610418688 && extent == largest && polls == 8192 && found == 4097);
    query_cost = 3000;
    size_t got = sample_extended(request, pool, largest, 0, UINT32_MAX);
    assert(got >= request && got <= total && found > 10000);
    printf("Wine fragmented pool model: %zu bytes in 8192 calls, then %zu bytes in %u calls for %zu\n",
           legacy, got, polls, request);
    /* The same capped prefix can hide an 18.5 MiB net release at the
     * other end. The new recount must see that difference exactly once. */
    total = build_fragments(11000, 0);
    assert(sample_extended(request, pool, largest, 0, 22000) == total && found == 11000);
    /* Append another disjoint run after the old measurement boundary. */
    for (unsigned i = 11000; i < 11148; ++i) {
        holes[i].page = holes[i - 1].page + holes[i - 1].count + 1;
        holes[i].count = 8;
    }
    hole_count = 11148;
    polls = found = 0;
    memset(seen, 0, sizeof(seen));
    assert(__wine_ps5_pool_recount(request, &capacity, &extent) == legacy);
    assert(sample_extended(request, pool, largest, 0, 22296) == total + 19398656 && found == 11148);
    total = build_fragments(FRAGMENT_COUNT, 1);
    assert(sample_extended(pool, pool, largest, 0, UINT32_MAX) == total && found == FRAGMENT_COUNT);
    /* Both independent limits leave a useful lower bound. Never mix
     * the previous walk's bytes into a new sample. */
    layout = ISOLATED;
    query_cost = 0;
    got = sample_extended(pool, pool, PAGE, PC5_POOL_QUERY_LIMIT, 65537);
    assert(got == 32769u * (size_t)PAGE);
    query_cost = 100000;
    got = sample_extended(request, pool, PAGE, PC5_POOL_DEADLINE, 1280);
    assert(got == 641u * (size_t)PAGE);
    got = sample_extended(128u << 20, pool, PAGE, PC5_POOL_DEADLINE, 320);
    assert(got == 161u * (size_t)PAGE);
    query_cost = 0;
    layout = MALFORMED;
    first = PAGE;
    length = PAGE;
    status = 0;
    assert(sample_extended(pool, pool, PAGE, PC5_POOL_INCOMPLETE, 3) == PAGE);
    layout = TRANSIENT;
    assert(sample_extended(pool, pool, PAGE, PC5_POOL_INCOMPLETE, 3) == PAGE);
    status = TRY_AGAIN;
    assert(!sample_extended(pool, 0, 0, PC5_POOL_INCOMPLETE, 1));
    status = NO_MEMORY;
    assert(!sample_extended(pool, pool, 0, 0, 1));
    polls = size_calls = 0;
    assert(!__wine_ps5_pool_recount_ex(pool, &capacity, NULL, NULL, NULL) && capacity == pool);
    state = -1;
    assert(!sample_extended(pool, 0, 0, 0, 0));
    state = 1;
    puts("Wine extended recount: 12000 disjoint runs, later progress, both limits and invalid replies passed");
}

static size_t preflight(size_t request, size_t expected_capacity,
                        unsigned expect_flags, unsigned expected_queries)
{
    size_t capacity = SIZE_MAX, extent = SIZE_MAX;
    unsigned flags = UINT32_MAX, queries = UINT32_MAX;
    polls = size_calls = found = restarted = first_queries = 0;
    memset(seen, 0, sizeof(seen));
    errno = EDOM;
    size_t total = __wine_ps5_pool_preflight(request, &capacity, &extent, &flags, &queries);
    assert(errno == EDOM && capacity == expected_capacity && flags == expect_flags);
    assert(queries == polls && polls == expected_queries && polls <= 512 + 8192);
    assert(size_calls == 1 + restarted);
    assert(!extent || (extent <= total && !(extent & (PAGE - 1))));
    return total;
}

static void test_preflight(void)
{
    const size_t mib = (size_t)1 << 20;
    pool = DIRECT_BYTES;
    layout = SINGLE;
    first = 0;
    status = 0;
    length = 96 * mib;
    assert(preflight(32 * mib, pool, 0, 1) == length);
    length = mib;
    assert(preflight(32 * mib, pool, 0, 2) == length);
    status = NO_MEMORY;
    assert(!preflight(32 * mib, pool, 0, 1));
    status = TRY_AGAIN;
    assert(!preflight(32 * mib, 0, PC5_POOL_INCOMPLETE, 1));
    status = 0;
    length = 1;
    assert(!preflight(32 * mib, 0, PC5_POOL_INCOMPLETE, 1));

    layout = ISOLATED;
    /* Exactly enough at the cheap boundary: no extension for margin. */
    assert(preflight(257 * PAGE, pool, PC5_POOL_QUERY_LIMIT, 512) == 257 * PAGE);
    /* 16 MiB needs 1024 single pages. The old 512-call pass was
     * followed by a full 8192-call recount of the same prefix. */
    assert(preflight(16 * mib, pool, PC5_POOL_QUERY_LIMIT, 8192) == 4097 * (size_t)PAGE);
    assert(preflight(128 * mib, pool, PC5_POOL_QUERY_LIMIT, 8192) == 4097 * (size_t)PAGE);
    assert(!preflight(pool, pool, 0, 1));

    for (unsigned reverse = 0; reverse < 2; ++reverse) {
        /* A complete fragmented tree smaller than the request needs
         * no second root walk, in either order. */
        size_t total = build_fragments(193, reverse);
        assert(preflight(64 * mib, pool, 0, 386) == total && found == 193);
        total = build_fragments(650, reverse);
        assert(preflight(128 * mib, pool, 0, 1300) == total && found == 650);
    }
    size_t total = build_fragments(650, 0);
    /* A transient or invalid subrange in the cheap pass forces a new
     * independent root. A second pass must not add either prefix twice. */
    for (malformed_query = 0; malformed_query <= 1; ++malformed_query) {
        fault_query = 2;
        assert(preflight(128 * mib, pool, PC5_POOL_INCOMPLETE, 1302) == total);
        assert(restarted && first_queries == 2 && found == 650);
        /* An error in the extended walk counts only valid extents. */
        fault_query = 514;
        size_t partial = preflight(128 * mib, pool, PC5_POOL_INCOMPLETE, 514);
        assert(!restarted && found == 257 && partial == (1536 + 256 * 9) * (size_t)PAGE);
    }
    fault_query = 0;
    layout = ISOLATED;
    /* Fresh turns cannot reuse the last truncated result. */
    pool = 4096u * PAGE;
    assert(preflight(32 * mib, pool, 0, 4096) == 2048 * (size_t)PAGE);
    assert(preflight(32 * mib, pool, 0, 4096) == 2048 * (size_t)PAGE);
    pool = DIRECT_BYTES;
    puts("Wine GPU preflight: disjoint 512/8192 walk, fresh retry, truncation and ownership passed");
}

int main(void)
{
    /* Error outputs are unspecified. Never count them, even on ENOMEM. */
    first = INT64_MIN;
    length = SIZE_MAX;
    status = NO_MEMORY;
    state = -1;
    all_paths(0, 0, 0);
    state = 0;
    all_paths(0, 0, 0);
    state = 1;
    pc5_store.pending = 1;
    all_paths(0, 0, 0);
    pc5_store.pending = 0;
    dmem.run_count = RUNS - RUNS / 8;
    all_paths(0, 0, 0);
    --dmem.run_count;
    all_paths(pool, 1, 1);
    dmem.run_count = 0;
    const size_t invalid[] = {0, 1, PAGE - 1, DIRECT_BYTES + 1, UINT64_C(1) << 63, SIZE_MAX};
    for (unsigned i = 0; i < sizeof(invalid)/sizeof(*invalid); ++i) {
        pool = invalid[i];
        all_paths(0, 1, 0);
    }
    pool = DIRECT_BYTES;
    first = 0;
    length = PAGE;
    const int errors[] = {TRY_AGAIN, (int32_t)0x80020016u, (int32_t)0x8002000du, -1, -ENOMEM, ENOMEM};
    for (unsigned i = 0; i < sizeof(errors)/sizeof(*errors); ++i) {
        status = errors[i];
        errno = ENOMEM;
        all_paths(0, 1, 1);
    }
    status = 0;
    const struct { int64_t offset; size_t bytes; } malformed[] = {
        {-PAGE, PAGE}, {0, 0}, {1, PAGE}, {PAGE, PAGE + 1}, {0, SIZE_MAX},
        {DIRECT_BYTES, PAGE}, {DIRECT_BYTES - PAGE, PAGE * 2}, {INT64_MAX, PAGE},
    };
    for (unsigned i = 0; i < sizeof(malformed)/sizeof(*malformed); ++i) {
        first = malformed[i].offset;
        length = malformed[i].bytes;
        all_paths(0, 1, 1);
    }
    /* The empty sample admits recovery. The next one reflects only
     * pages actually returned to the kernel by that time. */
    status = NO_MEMORY;
    all_paths(pool, 1, 1);
    status = 0;
    length = 2u << 20;
    first = pool - length;
    check(RECOUNT, length, length, pool, length, 1, 1);
    check(PULSE, length, length, pool, length, 1, 1);
    check(REQUEST, length, length, pool, length, 1, 2);
    check(REQUEST, SIZE_MAX, length, pool, length, 1, 2);
    first = PAGE;
    for (layout = MALFORMED; layout <= TRANSIENT; ++layout)
        check(RECOUNT, pool, length, pool, length, 1, 3);
    layout = ISOLATED;
    pool = 4096u * PAGE;
    check(RECOUNT, pool, 2048u * PAGE, pool, PAGE, 1, 4096);
    /* Page zero is free. The first two calls find pages 0 and 2, then
     * each even call finds one more after an intervening empty range. */
    check(PULSE, pool, 257u * PAGE, pool, PAGE, 1, 512);
    check(RECOUNT, PAGE * 7, PAGE * 7, pool, PAGE, 1, 12);
    pool = DIRECT_BYTES;
    check(RECOUNT, pool, 4097u * PAGE, pool, PAGE, 1, 8192);
    test_fragmented_recovery();
    test_preflight();
    puts("Wine direct pool recovery passed ENOMEM, transient and malformed replies, guards and bounded recount");
    return 0;
}
