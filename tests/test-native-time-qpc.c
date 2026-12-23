/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include "pw_qpc_clock.h"

typedef int BOOL, LONG;
typedef int64_t LONGLONG;
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
#define TRUE 1
#define WINAPI
#define DECLSPEC_HOTPATCH
#define DECLSPEC_ALIGN(n) __attribute__((aligned(n)))
#define NtCurrentProcess() 7
#define PROCESSINFOCLASS unsigned

static unsigned owner, release_owner, disabled, readers, queries, slows;
static uint64_t tsc = 3200000000ULL;
static const uint64_t base = 1ULL << 40;
static void mock_tsc(unsigned *lo, unsigned *hi)
{
    assert(__atomic_add_fetch(&readers, 1, __ATOMIC_ACQ_REL) == 1);
    uint64_t t = __atomic_add_fetch(&tsc, 320, __ATOMIC_RELAXED);
    *lo = (unsigned)t;
    *hi = (unsigned)(t >> 32);
    assert(__atomic_sub_fetch(&readers, 1, __ATOMIC_RELEASE) == 0);
}
static int NtQueryInformationProcess(int process, unsigned cls, void *anchor, unsigned size, void *ret)
{
    assert(process == 7 && cls == PW_QPC_PROCESS_INFO && size == 48 && !ret);
    if (__atomic_add_fetch(&queries, 1, __ATOMIC_RELAXED) == 1) {
        __atomic_store_n(&owner, 1, __ATOMIC_RELEASE);
        while (!__atomic_load_n(&release_owner, __ATOMIC_ACQUIRE)) sched_yield();
    }
    if (disabled) return -1;
    return !pw_qpc_make_anchor(anchor, __atomic_load_n(&tsc, __ATOMIC_RELAXED),
                               base, UINT64_C(3200000000), 1);
}
static void NtQueryPerformanceCounter(LARGE_INTEGER *counter, void *frequency)
{
    assert(!frequency);
    __atomic_add_fetch(&slows, 1, __ATOMIC_RELAXED);
    counter->QuadPart = disabled ? 0 : (LONGLONG)base + 17;
}
#include "qpc.inc"

static void *worker(void *unused)
{
    (void)unused;
    LARGE_INTEGER tick;
    LONGLONG previous = base + 17;
    for (unsigned i = 0; i < 25000; ++i) {
        assert(RtlQueryPerformanceCounter(&tick) && tick.QuadPart >= previous);
        previous = tick.QuadPart;
    }
    return NULL;
}
int main(void)
{
    pthread_t workers[8];
    LARGE_INTEGER tick;
    assert(!pthread_create(&workers[0], NULL, worker, NULL));
    while (!__atomic_load_n(&owner, __ATOMIC_ACQUIRE)) sched_yield();
    /* Hold the first provider response. A contender must be able to
     * return before it, publishing a value higher than the first anchor. */
    assert(RtlQueryPerformanceCounter(&tick) && tick.QuadPart == (LONGLONG)base + 17);
    assert(slows == 1 && queries == 1);
    __atomic_store_n(&release_owner, 1, __ATOMIC_RELEASE);
    for (unsigned i = 1; i < 8; ++i) assert(!pthread_create(&workers[i], NULL, worker, NULL));
    for (unsigned i = 0; i < 8; ++i) assert(!pthread_join(workers[i], NULL));
    assert(queries == 1 && !readers);
    assert(RtlQueryPerformanceCounter(&tick) && tick.QuadPart > (LONGLONG)base + 17);
    const LONGLONG last = tick.QuadPart;
    tsc += UINT64_C(4000000000);
    disabled = 1;
    assert(RtlQueryPerformanceCounter(&tick) && tick.QuadPart == last);
    assert(RtlQueryPerformanceCounter(&tick) && tick.QuadPart == last && queries == 2);
    puts("native QPC: contention, 200000 reads, activation, expiry and fallback OK");
    return 0;
}
