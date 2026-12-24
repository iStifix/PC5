/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>

#define PC5_TEST_NATIVE_MEMORY 1
#define RADV_PS5_PAGE_BYTES 16384
#define SIMPLE_MTX_INITIALIZER 0
typedef int simple_mtx_t;
static void simple_mtx_lock(int *p) { assert(!*p); *p = 1; }
static void simple_mtx_unlock(int *p) { assert(*p); *p = 0; }
struct radv_ps5_block { int64_t physical; uint64_t end; };
static unsigned char buffer[RADV_PS5_PAGE_BYTES * 2] __attribute__((aligned(16384)));
static unsigned native_calls, posix_calls, maps, checks, grants, drops, release;
static int native_rc, posix_rc, map_rc, drop_rc, low, invalid, bad_query;
static bool gpu;
static void *result;
static struct timespec sample;
int sceKernelClockGettime(clockid_t id, struct timespec *ts)
{
    assert(id == CLOCK_MONOTONIC);
    ++native_calls;
    *ts = sample;
    return native_rc;
}
static int fallback_clock(clockid_t id, struct timespec *ts)
{
    assert(native_rc && id == CLOCK_MONOTONIC);
    ++posix_calls;
    *ts = (struct timespec){8, 17};
    return posix_rc;
}
int sceKernelMmap(void *hint, size_t size, int prot, int flags, int fd, off_t off, void **out)
{
    assert(hint == buffer && size == RADV_PS5_PAGE_BYTES && fd == -1 && !off && !*out);
    assert(flags == (MAP_PRIVATE | MAP_ANON) && prot == (PROT_READ | PROT_WRITE));
    assert(!maps++);
    *out = result;
    return map_rc;
}
static int sceKernelAvailableFlexibleMemorySize(size_t *available)
{
    ++checks;
    *available = invalid == (int)checks ? SIZE_MAX : (96u << 20) +
        (checks == 1 ? RADV_PS5_PAGE_BYTES : 0) - (low == (int)checks);
    return bad_query == (int)checks;
}
static bool radv_ps5_memory_grant_gpu(void *addr, uint64_t n)
{
    assert(addr == buffer && n == RADV_PS5_PAGE_BYTES && !grants++);
    return gpu;
}
static int sceKernelMunmap(void *p, size_t n)
{
    assert(p == result && p && p != MAP_FAILED && n == RADV_PS5_PAGE_BYTES && !drops++);
    return drop_rc;
}
static int sceKernelReleaseDirectMemory(int64_t off, size_t n)
{
    (void)off; (void)n; ++release; return -1;
}
#define clock_gettime fallback_clock
#include "native_memory.inc"
#undef clock_gettime

static void reset(void)
{
    assert(!radv_ps5_flex_lock && !release);
    maps = checks = grants = drops = 0;
    map_rc = drop_rc = low = invalid = bad_query = 0;
    result = buffer;
    gpu = true;
    radv_ps5_flex_bytes = 0;
}

static void tail(bool success, bool held)
{
    bool uncertain = false;
    uint64_t fit;
    assert(radv_ps5_flex_tail(buffer, RADV_PS5_PAGE_BYTES, &fit, &uncertain) == success);
    assert(uncertain == held && !radv_ps5_flex_lock && !release);
    assert(radv_ps5_flex_bytes == (success || held ? RADV_PS5_PAGE_BYTES : 0));
    if (held) assert(!fit);
}

int main(void)
{
    sample = (struct timespec){7, 15};
    assert(radv_ps5_now_ns() == UINT64_C(7000000015) && native_calls == 1 && !posix_calls);
    native_rc = 1;
    assert(radv_ps5_now_ns() == UINT64_C(8000000017) && posix_calls == 1);
    posix_rc = -1;
    assert(!radv_ps5_now_ns() && posix_calls == 2);
    native_rc = 0;
    sample.tv_nsec = 1000000000;
    assert(!radv_ps5_now_ns());
    sample = (struct timespec){-1, 0};
    assert(!radv_ps5_now_ns());
    sample = (struct timespec){INT64_MAX, 0};
    assert(!radv_ps5_now_ns() && posix_calls == 2);
    for (int phase = 1; phase <= 2; ++phase) {
        for (int mode = 0; mode < 3; ++mode) {
            reset();
            if (!mode) low = phase;
            else if (mode == 1) bad_query = phase;
            else invalid = phase;
            tail(false, false);
            assert(checks == (unsigned)phase && maps == checks - 1 && drops == maps);
        }
    }
    reset(); map_rc = -1; tail(false, false);
    assert(maps == 1 && !drops && !grants);
    reset(); result = buffer + RADV_PS5_PAGE_BYTES; tail(false, false);
    assert(maps == 1 && drops == 1 && !grants);
    reset(); gpu = false; tail(false, false);
    assert(drops == 1 && grants == 1 && checks == 1);
    reset(); gpu = false; drop_rc = -1; tail(false, true);
    assert(drops == 1);
    void *bad[] = {NULL, MAP_FAILED, buffer + 1};
    for (unsigned i = 0; i < 3; ++i) {
        reset(); result = bad[i]; tail(false, true);
        assert(!drops && !grants);
    }
    for (int fail = 0; fail < 2; ++fail) {
        reset(); tail(true, false);
        assert(maps == 1 && grants == 1 && !drops && checks == 2);
        const struct radv_ps5_block block = {-1, RADV_PS5_PAGE_BYTES};
        drop_rc = fail;
        assert(radv_ps5_blocks_give(buffer, &block, 1) == !fail);
        assert(drops == 1 && !release && radv_ps5_flex_bytes == (fail ? RADV_PS5_PAGE_BYTES : 0));
    }
    puts("RADV native memory passed single map, exact hint, GPU grant, reserve, teardown and clock failures");
    return 0;
}
