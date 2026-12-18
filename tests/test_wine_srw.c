/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

typedef uint8_t UCHAR, BOOLEAN;
typedef uint16_t USHORT;
typedef uint32_t ULONG, DWORD;
typedef uint64_t ULONG64;
typedef uintptr_t ULONG_PTR, DWORD_PTR;
typedef size_t SIZE_T;
typedef int BOOL, NTSTATUS, LONG;
typedef int64_t LARGE_INTEGER;
typedef void *HANDLE;
typedef struct { void *Ptr; } RTL_SRWLOCK, RTL_CONDITION_VARIABLE;
enum { FALSE, TRUE, STATUS_SUCCESS = 0, STATUS_ALERTED, STATUS_TIMEOUT, STATUS_INVALID_PARAMETER };
enum { RTL_CONDITION_VARIABLE_LOCKMODE_SHARED = 1 };
#define WINAPI __attribute__((noinline))
#define TRACE(...) ((void)0)
#define ERR(...) abort()
#define C_ASSERT(c) _Static_assert(c, #c)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define DECLSPEC_ALIGN(n) __attribute__((aligned(n)))
#define YieldProcessor() sched_yield()
#define ReadNoFence(p) __atomic_load_n(p, __ATOMIC_RELAXED)
#define WriteRelease(p,v) __atomic_store_n(p, v, __ATOMIC_RELEASE)
#define InterlockedCompareExchange(p,v,e) __sync_val_compare_and_swap(p, e, v)
#define InterlockedExchangeAdd16(p,v) __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST)
#define InterlockedExchangeAdd(p,v) __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST)
#define InterlockedIncrement(p) __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST)
#define CONTAINING_RECORD(ptr,type,field) ((type *)((char *)(ptr) - offsetof(type,field)))
#ifdef __x86_64__
#define _WIN64
#endif

enum { WORKERS = 6, STEPS = 6000 };
static _Thread_local unsigned self;
static struct alert {
    pthread_mutex_t lock;
    pthread_cond_t ready;
    unsigned pending, registered;
} alerts[WORKERS + 1];
static int intercept, arriving;

static DWORD GetCurrentThreadId(void)
{
    /* Stop between the optimistic value check and queue registration. */
    if (self == 1 && ReadNoFence(&intercept)) {
        WriteRelease(&arriving, 1);
        while (__atomic_load_n(&intercept, __ATOMIC_ACQUIRE)) sched_yield();
    }
    return self;
}

static NTSTATUS NtAlertThreadByThreadId(HANDLE handle)
{
    struct alert *a = &alerts[(uintptr_t)handle];
    assert(!pthread_mutex_lock(&a->lock));
    a->pending = 1;
    assert(!pthread_cond_signal(&a->ready));
    assert(!pthread_mutex_unlock(&a->lock));
    return STATUS_SUCCESS;
}

static void NtAlertMultipleThreadByThreadId(HANDLE *ids, unsigned count, void *arg1, void *arg2)
{
    assert(!arg1 && !arg2);
    for (unsigned i = 0; i < count; ++i) NtAlertThreadByThreadId(ids[i]);
}

static NTSTATUS NtWaitForAlertByThreadId(const void *addr, const LARGE_INTEGER *timeout)
{
    struct alert *a = &alerts[self];
    assert(!addr && self);
    if (timeout) { assert(!*timeout); return STATUS_TIMEOUT; }
    assert(!pthread_mutex_lock(&a->lock));
    WriteRelease(&a->registered, 1);
    while (!a->pending) assert(!pthread_cond_wait(&a->ready, &a->lock));
    WriteRelease(&a->registered, 0);
    a->pending = 0;
    assert(!pthread_mutex_unlock(&a->lock));
    return STATUS_ALERTED;
}

#include "sync.inc"

static RTL_SRWLOCK lock;
static RTL_CONDITION_VARIABLE cv;
static unsigned order, writes;
static pthread_barrier_t start;

static void wait_registered(unsigned id)
{
    while (!__atomic_load_n(&alerts[id].registered, __ATOMIC_ACQUIRE)) sched_yield();
}

static void *writer(void *arg)
{
    self = (uintptr_t)arg;
    RtlAcquireSRWLockExclusive(&lock);
    assert(order++ == 0);
    RtlReleaseSRWLockExclusive(&lock);
    return NULL;
}

static void *reader(void *arg)
{
    self = (uintptr_t)arg;
    RtlAcquireSRWLockShared(&lock);
    assert(order == 1);
    RtlReleaseSRWLockShared(&lock);
    return NULL;
}

static void check_writer_preference(void)
{
    pthread_t first, second;
    RtlAcquireSRWLockShared(&lock);
    assert(!pthread_create(&first, NULL, writer, (void *)1));
    wait_registered(1);
    assert(!RtlTryAcquireSRWLockShared(&lock));
    assert(!RtlTryAcquireSRWLockExclusive(&lock));
    assert(!pthread_create(&second, NULL, reader, (void *)2));
    wait_registered(2);
    RtlReleaseSRWLockShared(&lock);
    assert(!pthread_join(first, NULL));
    assert(!pthread_join(second, NULL));
    assert(!lock.Ptr && order == 1);
}

static void check_release_race(int shared_owner, int shared_waiter)
{
    pthread_t queued;
    order = shared_waiter;
    arriving = 0;
    intercept = 1;
    if (shared_owner) RtlAcquireSRWLockShared(&lock);
    else RtlAcquireSRWLockExclusive(&lock);
    assert(!pthread_create(&queued, NULL, shared_waiter ? reader : writer, (void *)1));
    while (!__atomic_load_n(&arriving, __ATOMIC_ACQUIRE)) sched_yield();
    if (shared_owner) RtlReleaseSRWLockShared(&lock);
    else RtlReleaseSRWLockExclusive(&lock);
    if (!shared_waiter) assert(!RtlTryAcquireSRWLockShared(&lock));
    WriteRelease(&intercept, 0);
    assert(!pthread_join(queued, NULL));
    assert(!lock.Ptr && order == 1 && !alerts[1].pending);
}

static void *sleep_shared(void *arg)
{
    self = (uintptr_t)arg;
    RtlAcquireSRWLockShared(&lock);
    assert(!RtlSleepConditionVariableSRW(&cv, &lock, NULL, RTL_CONDITION_VARIABLE_LOCKMODE_SHARED));
    assert(!RtlTryAcquireSRWLockExclusive(&lock));
    RtlReleaseSRWLockShared(&lock);
    return NULL;
}

static void check_condition(void)
{
    pthread_t ids[WORKERS];
    LARGE_INTEGER poll = 0;
    self = 1;
    RtlInitializeConditionVariable(&cv);
    RtlAcquireSRWLockExclusive(&lock);
    assert(RtlSleepConditionVariableSRW(&cv, &lock, &poll, 0) == STATUS_TIMEOUT);
    assert(!RtlTryAcquireSRWLockShared(&lock));
    RtlReleaseSRWLockExclusive(&lock);
    self = 0;
    for (unsigned i = 0; i < WORKERS; ++i) {
        assert(!pthread_create(&ids[i], NULL, sleep_shared, (void *)(uintptr_t)(i + 1)));
        wait_registered(i + 1);
    }
    RtlWakeConditionVariable(&cv);
    assert(!pthread_join(ids[0], NULL));
    RtlWakeAllConditionVariable(&cv);
    for (unsigned i = 1; i < WORKERS; ++i) assert(!pthread_join(ids[i], NULL));
    assert(!lock.Ptr);
}

static void *stress(void *arg)
{
    self = (uintptr_t)arg;
    unsigned last = 0;
    pthread_barrier_wait(&start);
    for (unsigned i = 0; i < STEPS; ++i) {
        if ((i + self) % 3 == 0) {
            if (!(i & 1) || !RtlTryAcquireSRWLockExclusive(&lock)) RtlAcquireSRWLockExclusive(&lock);
            assert(writes >= last);
            last = ++writes;
            RtlReleaseSRWLockExclusive(&lock);
        } else {
            if (!(i & 1) || !RtlTryAcquireSRWLockShared(&lock)) RtlAcquireSRWLockShared(&lock);
            assert(writes >= last);
            last = writes;
            if (!(i & 127)) sched_yield();
            assert(last == writes);
            RtlReleaseSRWLockShared(&lock);
        }
    }
    return NULL;
}

int main(void)
{
    pthread_t ids[WORKERS];
    RtlInitializeSRWLock(&lock);
    for (unsigned i = 1; i <= WORKERS; ++i) {
        assert(!pthread_mutex_init(&alerts[i].lock, NULL));
        assert(!pthread_cond_init(&alerts[i].ready, NULL));
    }
    check_writer_preference();
    check_release_race(0, 0);
    check_release_race(1, 0);
    check_release_race(0, 1);
    check_condition();
    assert(!pthread_barrier_init(&start, NULL, WORKERS));
    for (unsigned i = 0; i < WORKERS; ++i)
        assert(!pthread_create(&ids[i], NULL, stress, (void *)(uintptr_t)(i + 1)));
    for (unsigned i = 0; i < WORKERS; ++i) assert(!pthread_join(ids[i], NULL));
    for (unsigned i = 0; i < WORKERS; ++i) {
        assert(!pthread_mutex_destroy(&alerts[i + 1].lock));
        assert(!pthread_cond_destroy(&alerts[i + 1].ready));
    }
    assert(!pthread_barrier_destroy(&start));
    assert(writes == WORKERS * STEPS / 3 && !lock.Ptr);
    puts("Wine SRW: reader/writer registration races, priority, condition wake, timeout and 36000 mixed acquisitions passed");
}
