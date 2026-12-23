/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The production ntdll entry, snapshot and shared physical walker run
 * against deterministic, per-thread direct memory and time samples. */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

typedef uint64_t ULONGLONG;
enum { PAGE = 16384, TTL = 250000000 };
enum { NORMAL, EMPTY, MALFORMED, AGAIN, ZERO, TINY, TOO_BIG, FRAGMENTED };
enum { VALID, BAD_CLOCK, OVERFLOW, BAD_NSEC, NEGATIVE, POSIX_ONLY };
static _Thread_local uint64_t now, step;
static _Thread_local size_t pool, run, new_pool;
static _Thread_local unsigned probes, clocks, pause_probe, pause_clock, mode, timer;
static pthread_barrier_t gate;

static void barrier(void)
{
    int rc = pthread_barrier_wait(&gate);
    assert(!rc || rc == PTHREAD_BARRIER_SERIAL_THREAD);
}

int sceKernelClockGettime(clockid_t id, struct timespec *ts)
{
    assert(id == CLOCK_MONOTONIC);
    ++clocks;
    if (pause_clock && clocks == 1) { barrier(); barrier(); }
    errno = EINTR;
    if (timer == BAD_CLOCK || timer == POSIX_ONLY) return -1;
    ts->tv_sec = timer == OVERFLOW ? INT64_MAX : timer == NEGATIVE ? -1 : (int64_t)(now / 1000000000);
    ts->tv_nsec = timer == BAD_NSEC ? 1000000000 : (long)(now % 1000000000);
    now += step;
    return 0;
}

static size_t sceKernelGetDirectMemorySize(void)
{
    errno = EIO;
    return pool;
}

static int sceKernelAvailableDirectMemorySize(int64_t lo, int64_t hi, size_t align, int64_t *at, size_t *len)
{
    assert(align == PAGE && lo >= 0 && hi > lo && (uint64_t)hi <= pool);
    ++probes;
    if (pause_probe && probes == 1) { barrier(); barrier(); }
    errno = ENOMEM;
    if (mode == AGAIN) return -1;
    if (mode == FRAGMENTED) {
        *at = lo;
        *len = PAGE;
        return 0;
    }
    if (mode == EMPTY || lo) return (int)0x8002000c;
    *at = mode == MALFORMED ? hi : 0;
    *len = mode == ZERO ? 0 : mode == TINY ? 1 : mode == TOO_BIG ? SIZE_MAX : run;
    if (new_pool) pool = new_pool;
    return 0;
}

static int fallback(clockid_t id, struct timespec *ts)
{
    assert(id == CLOCK_MONOTONIC);
    if (timer == BAD_CLOCK) return -1;
    assert(timer == POSIX_ONLY);
    ts->tv_sec = 1;
    ts->tv_nsec = 1;
    return 0;
}

#define clock_gettime fallback
#define __PROSPERO__ 1
#include "snapshot.inc"

static void check(size_t expected, unsigned count)
{
    probes = clocks = 0;
    errno = EDOM;
    assert(ps5_free_direct_memory() == expected && errno == EDOM);
    assert(probes == count);
}

static void *hold_writer(void *unused)
{
    (void)unused;
    pool = 1024 * PAGE;
    mode = FRAGMENTED;
    now = 10000000000;
    pause_probe = 1;
    check(512 * PAGE, 512);
    return NULL;
}

static void *hold_reader(void *unused)
{
    (void)unused;
    pool = 1024 * PAGE;
    now = 11000000000;
    run = 12 * PAGE;
    pause_clock = 1;
    /* A completed refresh changed the epoch before our clock returned. */
    check(run, 1);
    return NULL;
}

int main(void)
{
    pthread_t thread;
    now = 2000000000;
    pool = (size_t)12 << 30;
    run = pool;
    check(run, 1);
    run /= 2;
    now += TTL - 1;
    check(pool, 0);
    assert(clocks == 1);
    ++now;
    check(run, 2);
    now -= 10;
    run /= 2;
    check(run, 2);
    pool /= 2;
    check(run, 2);
    pool++;
    check(0, 0);
    pool--;
    check(run, 2);
    pool = 0;
    check(0, 0);
    pool = SIZE_MAX;
    check(0, 0);
    pool = 1024 * PAGE;
    run = pool;
    new_pool = pool / 2;
    check(0, 1);
    new_pool = 0;
    run = pool;
    for (mode = EMPTY; mode <= TOO_BIG; ++mode) check(0, 1);
    mode = NORMAL;
    check(run, 1);
    check(run, 0);

    mode = FRAGMENTED;
    pool = 2048 * PAGE;
    for (timer = BAD_CLOCK; timer <= NEGATIVE; ++timer) check(PAGE, 1);
    timer = POSIX_ONLY;
    check(512 * PAGE, 512);
    check(512 * PAGE, 0);
    timer = VALID;
    now = 0;
    check(PAGE, 1);
    now = 3000000000;
    step = 500000;
    check(64 * PAGE, 64);
    check(64 * PAGE, 0);
    now += TTL;
    step = (uint64_t)-1;
    check(64 * PAGE, 64);
    step = 0;
    check(512 * PAGE, 512);
    check(512 * PAGE, 0);

    assert(!pthread_barrier_init(&gate, NULL, 2));
    assert(!pthread_create(&thread, NULL, hold_writer, NULL));
    barrier();
    check(PAGE, 1);
    barrier();
    assert(!pthread_join(thread, NULL));
    assert(!pthread_create(&thread, NULL, hold_reader, NULL));
    barrier();
    pool = 1024 * PAGE;
    now = 11000000000;
    mode = NORMAL;
    run = 8 * PAGE;
    check(run, 2);
    barrier();
    assert(!pthread_join(thread, NULL));
    check(run, 0);
    assert(!pthread_barrier_destroy(&gate));
    puts("native memory snapshot: TTL, pool changes, bad clocks, fragmentation and concurrent epochs passed");
    return 0;
}
