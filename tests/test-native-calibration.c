/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pw_tsc_calibrate.h"

enum scenario {
    NORMAL, SLOW_BRACKET, FROZEN, FAILED_CLOCK, CLOCK_REVERSE, INTERRUPTED, HARD_ERROR,
    INTERRUPTED_LAST, EARLY, TSC_REVERSE, TSC_STALLED, WRONG_RATE, DRIFT, KERNEL_DRIFT,
    BOTH_WINDOWS_DIFFER, COUNTER_STOP, COUNTER_WRONG, COUNTER_ZERO, COUNTER_RANGE, HIGH_EPOCH
};
static enum scenario mode;
static unsigned sleeps, samples, clock_reads, counter_reads;
static uint64_t elapsed_ns, nominal_hz, origin;

static uint64_t ticks(uint64_t rate)
{
    return (uint64_t)((unsigned __int128)rate * elapsed_ns / 1000000000u);
}
static uint64_t now_ns(void)
{
    ++clock_reads;
    /* A broken timer cannot provoke either an infinite loop or a third nap. */
    assert(clock_reads <= 8);
    if (mode == FAILED_CLOCK) return 0;
    if (mode == FROZEN) return origin;
    if (mode == CLOCK_REVERSE && sleeps) return origin - 1;
    /* Separate adjacent windows while keeping both measured durations exact. */
    return origin + elapsed_ns + (clock_reads > 4 ? 100 : 0) +
           (clock_reads % 2 ? 0 : mode == SLOW_BRACKET ? 20001 : 80);
}
int sceKernelUsleep(uint32_t us)
{
    assert(++sleeps <= 2 && us == 25020);
    if (mode == HARD_ERROR) return -9;
    if (mode == INTERRUPTED || (mode == INTERRUPTED_LAST && sleeps == 2))
        return (int)UINT32_C(0x80020004);
    elapsed_ns += mode == EARLY ? 24999999u : (uint64_t)us * 1000u;
    return 0;
}
uint64_t sceKernelGetTscFrequency(void) { return nominal_hz; }
uint64_t sceKernelReadTsc(void)
{
    ++samples;
    if (mode == TSC_REVERSE && sleeps) return 1;
    return 12000 + ticks(mode == KERNEL_DRIFT ? nominal_hz + 3000000 : nominal_hz);
}
static uint64_t raw_tsc(void)
{
    if (mode == TSC_STALLED) return 17000;
    if (mode == WRONG_RATE) return 17000 + ticks(40000000);
    if (mode == DRIFT && sleeps == 2) return 17000 + ticks(nominal_hz + 1000000);
    if (mode == BOTH_WINDOWS_DIFFER)
        return 17000 + ticks(samples <= 2 ? nominal_hz - 480000 : nominal_hz + 480000);
    return 17000 + ticks(nominal_hz);
}
uint64_t sceKernelGetProcessTimeCounterFrequency(void)
{
    if (mode == COUNTER_ZERO) return 0;
    if (mode == COUNTER_RANGE) return UINT64_MAX;
    return 1000000;
}
uint64_t sceKernelGetProcessTimeCounter(void)
{
    ++counter_reads;
    if (mode == COUNTER_STOP) return 321;
    return UINT64_C(948754567341) + ticks(mode == COUNTER_WRONG ? 999000 : 1000000);
}

#define __builtin_ia32_rdtsc raw_tsc
#include "native.inc"
#undef __builtin_ia32_rdtsc

static void run(enum scenario scenario, uint64_t rate, PwTscStatus expected, unsigned naps)
{
    mode = scenario;
    elapsed_ns = sleeps = samples = clock_reads = counter_reads = 0;
    nominal_hz = rate;
    origin = mode == HIGH_EPOCH ? UINT64_MAX - 100000000u : UINT64_C(134534644300000);
    struct pc5_calibration state;
    memset(&state, 0xff, sizeof(state));
    uint64_t hz = UINT64_MAX;
    PwTscStatus result = calibration_measure(&state, &hz);
    assert(result == expected && sleeps == naps && state.tsc_hz == nominal_hz);
    assert(hz == (expected == PW_TSC_OK ? rate : 0));
    assert(samples == counter_reads && clock_reads == samples * 2);
    if (expected == PW_TSC_OK) {
        assert(clock_reads == 8 && state.sleep_rc == 0);
        assert(state.process_ok == (unsigned)(scenario < COUNTER_STOP || scenario > COUNTER_RANGE));
    }
    if (mode == INTERRUPTED || mode == INTERRUPTED_LAST)
        assert((uint32_t)state.sleep_rc == UINT32_C(0x80020004));
    if (mode == HARD_ERROR) assert(state.sleep_rc == -9);
}

int main(void)
{
    const uint64_t rate = UINT64_C(1600000000);
    run(NORMAL, 1596300232, PW_TSC_OK, 2);
    run(NORMAL, PW_TSC_MIN_HZ, PW_TSC_OK, 2);
    run(NORMAL, PW_TSC_MAX_HZ, PW_TSC_OK, 2);
    run(NORMAL, 0, PW_TSC_RANGE, 0);
    run(NORMAL, PW_TSC_MAX_HZ + 1, PW_TSC_RANGE, 0);
    run(SLOW_BRACKET, rate, PW_TSC_BRACKET, 0);
    run(FROZEN, rate, PW_TSC_SHORT, 1);
    run(FAILED_CLOCK, rate, PW_TSC_BACKWARD, 0);
    run(CLOCK_REVERSE, rate, PW_TSC_BACKWARD, 1);
    run(INTERRUPTED, rate, PW_TSC_SHORT, 1);
    run(INTERRUPTED_LAST, rate, PW_TSC_SHORT, 2);
    run(HARD_ERROR, rate, PW_TSC_SHORT, 1);
    run(EARLY, rate, PW_TSC_SHORT, 1);
    run(TSC_REVERSE, rate, PW_TSC_BACKWARD, 1);
    run(TSC_STALLED, rate, PW_TSC_DISAGREE, 1);
    run(WRONG_RATE, rate, PW_TSC_DISAGREE, 1);
    run(DRIFT, rate, PW_TSC_DISAGREE, 2);
    run(KERNEL_DRIFT, rate, PW_TSC_DISAGREE, 1);
    run(BOTH_WINDOWS_DIFFER, rate, PW_TSC_DISAGREE, 2);
    for (enum scenario k = COUNTER_STOP; k <= HIGH_EPOCH; ++k)
        run(k, rate, PW_TSC_OK, 2);
    puts("Native calibration: two sleeps, eight clock reads, independent counters and bounded errors passed");
}
