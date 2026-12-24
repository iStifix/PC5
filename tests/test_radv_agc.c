/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#define __PROSPERO__ 1
#define RADV_PS5_CACHE_EXTERN
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#undef CLOCK_MONOTONIC
#undef CLOCK_THREAD_CPUTIME_ID
#define CLOCK_MONOTONIC 4
#define CLOCK_THREAD_CPUTIME_ID 14
#include "radv_ps5_agc.h"

enum phase { FLUSH, SUBMIT, SUSPEND };
static enum phase next;
static unsigned clocks, submissions, suspends, fail_submit, fail_suspend, fail_clock;
static uint32_t *base;
static const unsigned offsets[] = {0, 2, 9, 12};

int sceKernelClockGettime(clockid_t id, struct timespec *now)
{
    assert(id == CLOCK_MONOTONIC);
    now->tv_sec = 0;
    now->tv_nsec = ++clocks * 123;
    return clocks == fail_clock ? -1 : 0;
}

void radv_ps5_cpu_flush(const void *ptr, size_t bytes)
{
    assert(next == FLUSH && submissions < 3);
    assert(ptr == base + offsets[submissions]);
    assert(bytes == (offsets[submissions + 1] - offsets[submissions]) * sizeof(*base));
    next = SUBMIT;
}

int32_t sceAgcDriverSubmitDcb(struct ps5_agc_submit_description *desc)
{
    assert(next == SUBMIT && desc->flag == 0);
    assert(desc->words == base + offsets[submissions]);
    assert(desc->word_count == offsets[submissions + 1] - offsets[submissions]);
    ++submissions;
    next = SUSPEND;
    return submissions == fail_submit ? -3 : 0;
}

int32_t sceAgcSuspendPoint(void)
{
    assert(next == SUSPEND);
    next = FLUSH;
    return ++suspends == fail_suspend ? -8 : 0;
}

int radv_ps5_submit(uint32_t *words, uint32_t count, volatile uint32_t *marker, uint32_t value)
{
    (void)marker;
    (void)value;
    return radv_ps5_submit_dcb(words, count, NULL);
}

#include "counters.inc"
static int64_t radv_ps5_monotonic_ns(void) { return 0; }
#if !PC5_TRACE
static void radv_ps5_hw_submit(uint32_t count, uint32_t parts, const uint64_t t[5])
{
    assert(count == 12 && parts == 3 && !t[3] && !t[4]);
}
#endif

static int run(unsigned seq)
{
    struct { volatile uint32_t *marker; unsigned lost; } state = {0}, *queue = &state;
    unsigned parts = 3;
    uint32_t words[14] = {0}, count = 12;
    words[12] = offsets[1];
    words[13] = offsets[2];
    base = words;
    next = FLUSH;
    submissions = suspends = clocks = 0;
#if PC5_TRACE
    enum { PS5_AGC, PS5_PHASES };
    uint64_t t[PS5_PHASES + 1];
#else
    uint64_t hw[5] = {0};
#endif
#define p_atomic_set(ptr, value) (*(ptr) = (value))
#include "submit.inc"
#undef p_atomic_set
#if PC5_TRACE
    (void)t;
#endif
    assert(state.lost == (submitted != 0));
    base = NULL;
    return submitted;
}

int main(void)
{
    assert(run(1) == 0 && submissions == 3 && suspends == 3 && !clocks);
    if (!PC5_TRACE)
        assert(run(34) == 0 && !clocks && !agc_totals.batches);
    const unsigned selected = PC5_TRACE ? 34 : 233;
    assert(run(selected) == 0 && submissions == 3 && suspends == 3);
    assert(clocks == 12 && agc_totals.batches == 1 && agc_totals.parts == 3);
    assert(agc_totals.words == 12 && agc_totals.flush_ns == 369);
    assert(agc_totals.submit_ns == 369 && agc_totals.suspend_ns == 369);
    fail_submit = 2;
    assert(run(selected) == -3 && submissions == 2 && suspends == 1);
    assert(run(1) == -3 && submissions == 2 && suspends == 1 && !clocks);
    fail_submit = 0;
    fail_suspend = 2;
    assert(run(selected) == -8 && submissions == 2 && suspends == 2);
    assert(run(1) == -8 && submissions == 2 && suspends == 2 && !clocks);
    fail_suspend = 0;
    fail_clock = 6;
    assert(run(selected) == 0 && submissions == 3 && suspends == 3);
    assert(agc_totals.batches == 1 && agc_totals.invalid == 1 && agc_totals.words == 12);
    assert(agc_totals.flush_ns == 369 && agc_totals.submit_ns == 369 && agc_totals.suspend_ns == 369);
    printf("AGC split submissions, failure propagation, timing and command ranges passed (trace=%d)\n", PC5_TRACE);
    return 0;
}
