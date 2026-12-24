/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

/* The host clock ID differs. Neither test import may call the OS. */
#undef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 4
static struct timespec primary;
static unsigned native_reads, native_sleeps, micro_sleeps;
static int native_rc, sleep_rc;
static uint64_t ns;

int sceKernelClockGettime(clockid_t id, struct timespec *out)
{
    assert(id == 4);
    ++native_reads;
    *out = primary;
    return native_rc;
}

static void record(const struct timespec *delay, struct timespec *remaining)
{
    assert(!remaining && delay && delay->tv_sec >= 0 && delay->tv_nsec >= 0);
    assert(delay->tv_nsec < 1000000000);
    ns = delay->tv_sec * UINT64_C(1000000000) + delay->tv_nsec;
}

int sceKernelNanosleep(const struct timespec *delay, struct timespec *remaining)
{
    ++native_sleeps;
    record(delay, remaining);
    return sleep_rc;
}

int sceKernelUsleep(uint32_t us)
{
    ++micro_sleeps;
    ns = 1000ull * us;
    return -1;
}

#define clock_gettime unexpected_posix_clock
#define nanosleep unexpected_posix_sleep
#include "title.inc"
#undef clock_gettime
#undef nanosleep

int main(void)
{
    const uint64_t second = UINT64_C(1000000000);
    primary = (struct timespec){4294967296, 999999999};
    assert(now_ns() == UINT64_C(4294967296999999999));
    primary = (struct timespec){UINT64_MAX / second, UINT64_MAX % second};
    assert(now_ns() == UINT64_MAX && native_reads == 2);
    ++primary.tv_nsec;
    assert(!now_ns());
    primary = (struct timespec){1, -1};
    assert(!now_ns());
    primary = (struct timespec){-1, 1};
    assert(!now_ns());
    primary = (struct timespec){0, 1000000000};
    assert(!now_ns());
    primary = (struct timespec){0, 0};
    assert(!now_ns());
    primary = (struct timespec){3, 42};
    native_rc = -1;
    assert(!now_ns() && native_reads == 8);
    native_rc = 0;
    assert(now_ns() == 3 * second + 42 && native_reads == 9);

    title_sleep(&title_tick);
    assert(ns == 16000000 && native_sleeps == 1);
    title_sleep(&title_release);
    assert(ns == 1000000 && native_sleeps == 2);
    title_sleep(&title_shutdown);
    assert(ns == 100000000 && native_sleeps == 3);
    title_sleep(&title_idle);
    assert(ns == second && native_sleeps == 4);
    pc5_early_wait(500);
    assert(ns == second / 2);
    pc5_early_wait(UINT32_MAX);
    assert(ns == (uint64_t)UINT32_MAX * 1000000 && native_sleeps == 6 && !micro_sleeps);
    sleep_rc = (int)(UINT32_C(0x80020000) | EINTR);
    title_sleep(&title_tick);
    assert(native_sleeps == 7 && !micro_sleeps);
    sleep_rc = -9;
    title_sleep(&title_release);
    assert(native_sleeps == 8 && !micro_sleeps);
    title_sleep(&title_tick);
    assert(ns == 16000000 && native_sleeps == 8 && micro_sleeps == 1);
    puts("Title clock ABI, invalid timestamps, native delays, interrupt and single sleep passed");
}
