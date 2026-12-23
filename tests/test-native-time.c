/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <linux/futex.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

typedef int64_t timeout_t;
typedef uint64_t ULONGLONG;
typedef int32_t LONG;
typedef unsigned int BOOLEAN, NTSTATUS;
typedef struct { int64_t QuadPart; } LARGE_INTEGER;
#define WINAPI
#define __PROSPERO__ 1
#define HAVE_SCHED_YIELD 1
#define PC5_TRACE 0
#define TICKSPERSEC 10000000
#define TIMEOUT_INFINITE INT64_MAX
enum { STATUS_SUCCESS = 0, STATUS_TIMEOUT = 258, STATUS_INTERNAL_ERROR = 99, SELECT_INTERRUPTIBLE = 1,
       SELECT_ALERTABLE = 2, APC = 192, NO_YIELD = 0x40000024,
       UMTX_ABSTIME = 1, UMTX_OP_WAIT_UINT = 11 };
struct _umtx_time {
    struct timespec _timeout;
    uint32_t _flags, _clockid;
};
enum scenario { EXACT, SIGNALS, REFUSED, SPURIOUS, CLOCK_FAILURE, LATE_FAILURE, EXPIRED, ABSOLUTE, LIVE,
                LONG_UPTIME, LONG_DELAY, UNSUPPORTED, CORRUPT };
static struct {
    enum scenario mode;
    unsigned clocks, yields, waits, selects, server_result, servers, wall, naps;
    ULONGLONG delta, ticks;
} run;

static int ps5_slow_log(void) { return 0; }
static void ps5_report_sleeper(const LARGE_INTEGER *t) { (void)t; assert(0); }
static unsigned server_wait(void *s, unsigned n, unsigned flags, const LARGE_INTEGER *t)
{
    assert(!s && !n && flags == (SELECT_INTERRUPTIBLE | SELECT_ALERTABLE));
    assert(t && t->QuadPart == -10000 && !run.yields && !run.clocks && !run.waits);
    ++run.servers;
    return run.server_result;
}
static unsigned NtYieldExecution(void) { assert(!run.yields++); return NO_YIELD; }
static void NtQuerySystemTime(LARGE_INTEGER *t)
{
    assert(run.mode == ABSOLUTE && run.yields == 1);
    ++run.wall;
    t->QuadPart = 7000;
}
static int fake_clock(int clock, struct timespec *ts)
{
    assert(clock == CLOCK_MONOTONIC && (run.clocks ? run.yields == 1 : !run.yields));
    ++run.clocks;
    if (run.mode == LIVE) return clock_gettime(clock, ts);
    if (run.mode == CLOCK_FAILURE || (run.mode == LATE_FAILURE && run.clocks >= 3)) {
        errno = EINVAL;
        return -1;
    }
    ts->tv_sec = run.mode == LONG_UPTIME ? INT32_MAX : 8;
    ts->tv_nsec = 999999950L + run.delta * 100;
    ts->tv_sec += ts->tv_nsec / 1000000000;
    ts->tv_nsec %= 1000000000;
    return 0;
}
static int fake_yield(void)
{
    assert(!run.yields++ && (run.clocks == 1 || run.mode == ABSOLUTE));
    run.delta += 100;
    return 0;
}
static int _umtx_op(void *word, int op, unsigned long value, void *size, void *timeout)
{
    struct _umtx_time *limit = timeout;
    struct timespec *deadline = &limit->_timeout;
    assert(run.yields == 1 && run.clocks == 1 && ++run.waits <= 4);
    assert(op == UMTX_OP_WAIT_UINT && !value && !((uintptr_t)word & 3) && !*(LONG *)word);
    assert((uintptr_t)size == sizeof(*limit) && limit->_flags == UMTX_ABSTIME);
    assert(limit->_clockid == CLOCK_MONOTONIC && deadline->tv_nsec >= 0 && deadline->tv_nsec < 1000000000);
    if (run.mode == LIVE)
        return syscall(SYS_futex, word, FUTEX_WAIT_BITSET_PRIVATE, 0, deadline, NULL, FUTEX_BITSET_MATCH_ANY);
    __int128 ns = (__int128)deadline->tv_sec * 1000000000 + deadline->tv_nsec;
    assert(ns == 8999999950LL + (__int128)run.ticks * 100);
    run.delta += 200;
    if (run.mode == SPURIOUS) return 0;
    if (run.mode == REFUSED || run.mode == EXPIRED || run.mode == LATE_FAILURE ||
        run.mode == UNSUPPORTED || run.mode == CORRUPT) errno = EINVAL;
    else if (run.mode == SIGNALS && run.waits < 4) errno = EINTR;
    else errno = ETIMEDOUT;
    return -1;
}
static int fake_select(int n, void *r, void *w, void *x, struct timeval *tv)
{
    assert(!n && !r && !w && !x && tv && run.yields == 1 && ++run.selects <= 2);
    if (run.mode == ABSOLUTE) {
        assert(run.wall == 1 && !tv->tv_sec && tv->tv_usec == 300);
        return 0;
    }
    assert(0);
    return -1;
}
static int fake_nanosleep(const struct timespec *nap, struct timespec *rest)
{
    assert(run.yields == 1 && ++run.naps <= 3);
    assert(nap->tv_sec >= 0 && nap->tv_sec <= 3600 && nap->tv_nsec >= 0 && nap->tv_nsec < 1000000000);
    ULONGLONG duration = nap->tv_sec * (ULONGLONG)TICKSPERSEC + nap->tv_nsec / 100;
    ULONGLONG expected = run.ticks - run.delta + (run.mode == CLOCK_FAILURE ? 100 : 0);
    const ULONGLONG cap = 3600ULL * TICKSPERSEC;
    assert(duration == (expected < cap ? expected : cap));
    if (run.mode == LONG_DELAY || run.mode == LONG_UPTIME) {
        run.delta += duration;
        return 0;
    }
    if (run.mode == UNSUPPORTED) { errno = EINVAL; return -1; }
    if (run.naps == 2) return 0;
    run.delta += 133;
    duration -= 133;
    rest->tv_sec = duration / TICKSPERSEC;
    rest->tv_nsec = run.mode == CORRUPT ? 1000000000 : (long)(duration % TICKSPERSEC) * 100 - 1;
    errno = EINTR;
    return -1;
}

#define clock_gettime fake_clock
#define select fake_select
#define nanosleep fake_nanosleep
#define sched_yield fake_yield
#include "delay.inc"
#undef clock_gettime

static void relative(enum scenario mode, int64_t ticks, unsigned waits, unsigned naps)
{
    LARGE_INTEGER t = { ticks };
    run = (typeof(run)){ .mode = mode, .ticks = 0 - (ULONGLONG)ticks };
    errno = EDOM;
    unsigned status = mode == UNSUPPORTED || mode == CORRUPT ? STATUS_INTERNAL_ERROR : STATUS_SUCCESS;
    assert(NtDelayExecution(0, &t) == status && errno == EDOM);
    assert(run.clocks >= 1 && run.yields == 1 && run.waits == waits && run.naps == naps && !run.selects);
    if (mode == EXACT || mode == SIGNALS || mode == CLOCK_FAILURE || mode == LIVE) assert(run.clocks == 1);
    assert(!run.wall && !run.servers);
}
int main(void)
{
    LARGE_INTEGER t = {0};
    assert(NtDelayExecution(0, &t) == NO_YIELD && run.yields == 1 && !run.clocks);
    t.QuadPart = -10000;
    run = (typeof(run)){ .server_result = APC };
    assert(NtDelayExecution(1, &t) == APC && run.servers == 1);
    run.server_result = STATUS_TIMEOUT;
    assert(NtDelayExecution(1, &t) == STATUS_SUCCESS && run.servers == 2);
    t.QuadPart = 10000;
    run = (typeof(run)){ .mode = ABSOLUTE };
    assert(NtDelayExecution(0, &t) == STATUS_SUCCESS && run.selects == 1 && !run.clocks);
    relative(EXACT, -1, 1, 0);
    relative(EXACT, -10000000, 1, 0);
    relative(EXACT, -(INT32_MAX - 9LL) * TICKSPERSEC - 1, 1, 0);
    relative(UNSUPPORTED, INT64_MIN, 0, 1);
    relative(UNSUPPORTED, -10000, 1, 1);
    relative(CORRUPT, -10000, 1, 1);
    relative(LONG_UPTIME, -10000, 0, 1);
    relative(LONG_UPTIME, -7201LL * TICKSPERSEC, 0, 3);
    relative(LONG_DELAY, -7201LL * TICKSPERSEC, 1, 0);
    relative(SIGNALS, -10000, 4, 0);
    relative(REFUSED, -10000401, 1, 2);
    relative(SPURIOUS, -10000, 1, 2);
    relative(CLOCK_FAILURE, -10000, 0, 2);
    relative(LATE_FAILURE, -10000, 1, 2);
    relative(EXPIRED, -200, 1, 0);
    struct timespec before, after;
    assert(!clock_gettime(CLOCK_MONOTONIC, &before));
    relative(LIVE, -10000, 1, 0);
    assert(!clock_gettime(CLOCK_MONOTONIC, &after));
    assert((after.tv_sec - before.tv_sec) * 1000000000LL + after.tv_nsec - before.tv_nsec >= 1000000);
    puts("native delay: APC, yield, deadlines, interruptions, fallback and host kernel sleep OK");
    return 0;
}
