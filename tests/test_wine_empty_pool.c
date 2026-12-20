/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <assert.h>
#define __real_open open
#define __real_close close
#define __real_unlink unlink
#include "pw_wine_dmem_ps5.c"

#define NO_MEMORY ((int32_t)0x8002000cu)
#define TRY_AGAIN ((int32_t)0x80020023u)
#define DIRECT_BYTES (UINT64_C(12288) << 20)
static size_t pool = DIRECT_BYTES;
static unsigned size_calls, polls;
static int status;
static int64_t first;
static size_t length;
enum layout { SINGLE, ISOLATED, MALFORMED, TRANSIENT };
static enum layout layout;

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
    assert((!lo && (size_t)hi == pool) == !polls);
    ++polls;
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
    puts("Wine direct pool recovery passed ENOMEM, transient and malformed replies, guards and bounded recount");
    return 0;
}
