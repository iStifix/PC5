/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <assert.h>
#include <sched.h>
#include <signal.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !PC5_TRACE
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

typedef void *HANDLE;
typedef uintptr_t ULONG_PTR;
typedef int BOOL, BOOLEAN, EVENT_TYPE, WAIT_TYPE, NTSTATUS;
typedef int32_t LONG;
typedef int64_t LONGLONG;
typedef uint64_t ULONGLONG;
static _Thread_local struct thread_data { uint32_t tid; } test_thread = {4};
static struct thread_data *get_thread_data(void) { return &test_thread; }
#if PC5_TRACE
static _Thread_local ULONGLONG trace_time;
static ULONGLONG ps5_now_us(void)
{
    if (trace_time) return trace_time;
    static ULONGLONG ticks;
    return __atomic_add_fetch(&ticks, 1, __ATOMIC_RELAXED);
}
#endif
typedef uint32_t ULONG, DWORD, ACCESS_MASK, data_size_t;
typedef int SEMAPHORE_INFORMATION_CLASS, EVENT_INFORMATION_CLASS;
typedef struct { LONG CurrentCount, MaximumCount; } SEMAPHORE_BASIC_INFORMATION;
typedef struct { EVENT_TYPE EventType; LONG EventState; } EVENT_BASIC_INFORMATION;
enum { EventBasicInformation = 0, SemaphoreBasicInformation = 0,
       EVENT_QUERY_STATE = 1, SEMAPHORE_QUERY_STATE = 1, MAXIMUM_ALLOWED = 0x02000000,
       MAXIMUM_WAIT_OBJECTS = 64, STATUS_INVALID_INFO_CLASS = 110, STATUS_INFO_LENGTH_MISMATCH,
       STATUS_NOT_IMPLEMENTED, STATUS_INVALID_HANDLE };
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
typedef struct { void *ObjectName; ULONG Attributes; } OBJECT_ATTRIBUTES;
enum { FALSE, TRUE, WaitAny, SET_EVENT, STATUS_TIMEOUT, STATUS_SEMAPHORE_LIMIT_EXCEEDED, SERVER_PATH,
       STATUS_INVALID_PARAMETER, NotificationEvent, SynchronizationEvent };
enum { STATUS_SUCCESS = 0, STATUS_WAIT_0 = 0, OBJ_INHERIT = 2, OBJ_PROTECT_CLOSE = 1,
       SYNCHRONIZE = 0x100000, EVENT_MODIFY_STATE = 2, SEMAPHORE_MODIFY_STATE = 2 };
#define __PROSPERO__ 1
#define WINAPI
#define SECS_1601_TO_1970 11644473600LL
#define TRACE(...) ((void)0)
#define wine_server_obj_handle(h) ((uintptr_t)(h))
#define wine_server_ptr_handle(h) ((HANDLE)(h))
#define wine_server_add_data(req, obj, len) ((void)(len))

struct object_attributes { int unused; };
static int wine_server_alloc_object_attributes(const OBJECT_ATTRIBUTES *attr,
                                               struct object_attributes **obj, data_size_t *len)
{
    (void)attr;
    *obj = NULL;
    *len = 0;
    return 0;
}

enum operation { create_event, create_semaphore, release_semaphore, event_op };
struct request {
    enum operation operation;
    uintptr_t handle;
    ULONG count, access, manual_reset, initial_state, initial, max, op;
};
#define SERVER_START_REQ(op) do { struct request request = {.operation = op}; \
    struct request *req = &request, *reply = req; (void)reply; do
#define SERVER_END_REQ while (0); } while (0)
static int wine_server_call(struct request *req);
static NTSTATUS NtClose(HANDLE handle);
static uintptr_t shared;
static uintptr_t *shared_sync_slot(uintptr_t handle, int allocate)
{
    assert(!allocate);
    return (handle == 4) ? &shared : NULL;
}

static unsigned int broadcasts;
static int count_broadcast(pthread_cond_t *cond)
{
    __atomic_fetch_add(&broadcasts, 1, __ATOMIC_RELAXED);
    return pthread_cond_broadcast(cond);
}

#define pthread_cond_broadcast count_broadcast
#define ULongToHandle(x) ((HANDLE)(uintptr_t)(x))
#define TIMEOUT_INFINITE INT64_MAX
#define TICKSPERSEC 10000000
#define STATUS_INVALID_CID 100
#define STATUS_ALERTED 101
#define STATUS_INTERNAL_ERROR 102
static LONGLONG monotonic_ticks(void)
{
    struct timespec now;
    assert(!clock_gettime(CLOCK_MONOTONIC, &now));
    return (LONGLONG)now.tv_sec * TICKSPERSEC + now.tv_nsec / 100;
}
static unsigned signals;
#if PC5_TRACE
static ULONGLONG get_absolute_timeout(const LARGE_INTEGER *timeout)
{
    assert(timeout->QuadPart <= 0);
    return monotonic_ticks() - timeout->QuadPart;
}
static LONGLONG update_timeout(ULONGLONG end) { return (LONGLONG)end - monotonic_ticks(); }
static int count_signal(pthread_cond_t *cond)
{
    __atomic_fetch_add(&signals, 1, __ATOMIC_RELAXED);
    return pthread_cond_signal(cond);
}
#else
enum { UMTX_ABSTIME = 1, UMTX_OP_WAKE = 3, UMTX_OP_WAIT_UINT = 11 };
struct _umtx_time {
    struct timespec _timeout;
    uint32_t _flags, _clockid;
};
static int _umtx_op(void *word, int op, unsigned long value, void *size, void *timeout);
#endif
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define FIXME(...) ((void)0)
#define MAP_FAILED ((void *)-1)
enum { PROT_READ = 1, PROT_WRITE = 2 };
static void *anon_mmap_alloc(size_t size, int prot);
static int munmap(void *block, size_t size);
#define pthread_cond_signal count_signal
#define WaitAll 0
static _Thread_local LONGLONG server_budget;
static _Thread_local ULONGLONG fake_start, fake_elapsed;
static _Thread_local unsigned budget_reads;
static _Thread_local HANDLE publish_wait;
static int publish_on_wait(pthread_cond_t *cond, pthread_mutex_t *lock, const struct timespec *until);
static ULONGLONG monotonic_counter(void)
{
    ++budget_reads;
    return fake_start ? fake_start : (ULONGLONG)monotonic_ticks();
}
#define pthread_cond_timedwait publish_on_wait
static _Thread_local pthread_mutex_t *pause_before_lock;
static _Thread_local unsigned stripe_locks;
static unsigned lock_phase;
static int observe_slot_lock(pthread_mutex_t *lock)
{
    ++stripe_locks;
    if (pause_before_lock == lock) {
        pause_before_lock = NULL;
        __atomic_store_n(&lock_phase, 1, __ATOMIC_RELEASE);
        while (__atomic_load_n(&lock_phase, __ATOMIC_ACQUIRE) != 2)
            sched_yield();
    }
    return pthread_mutex_lock(lock);
}
#define pthread_mutex_lock observe_slot_lock
#include "sync.inc"
#undef pthread_mutex_lock
#undef pthread_cond_timedwait
#undef pthread_cond_signal
#undef pthread_cond_broadcast

#define H(x) ((HANDLE)(uintptr_t)(x))
#if !PC5_TRACE
/* Map the PS5 wait ABI to the host kernel's compare-and-sleep operation.
 * The hooks inject failures and a sender between publication and sleep. */
enum umtx_script { REAL, RETRY, TIMED_RACE, EARLY_WAKE, HARD_ERROR };
static _Thread_local enum umtx_script script;
static _Thread_local struct _umtx_time saved;
static _Thread_local unsigned steps, interrupt_wake;
static int _umtx_op(void *word, int op, unsigned long value, void *size, void *timeout)
{
    const struct _umtx_time *limit = timeout;
    assert(!((uintptr_t)word & 3));
    if (op == UMTX_OP_WAKE) {
        assert(value == 1 && !size && !limit);
        if (interrupt_wake) {
            interrupt_wake = 0;
            errno = EINTR;
            return -1;
        }
        __atomic_fetch_add(&signals, 1, __ATOMIC_RELAXED);
        return syscall(SYS_futex, word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0) < 0 ? -1 : 0;
    }
    assert(op == UMTX_OP_WAIT_UINT && value == PS5_SLEEPING);
    assert((uintptr_t)size == (limit ? sizeof(*limit) : 0));
    assert(word == &get_tid_alert_entry(H(test_thread.tid))->p.alerted);
    unsigned *slot = ps5_park_slot(test_thread.tid);
    if (slot) assert((__atomic_load_n(slot, __ATOMIC_RELAXED) & 7) == PS5_ALERT + 1);
    int flags = FUTEX_WAIT_BITSET_PRIVATE;
    if (limit) {
        assert(limit->_flags == UMTX_ABSTIME);
        assert(limit->_timeout.tv_nsec >= 0 && limit->_timeout.tv_nsec < 1000000000);
        if (limit->_clockid == CLOCK_REALTIME) flags |= FUTEX_CLOCK_REALTIME;
        else assert(limit->_clockid == CLOCK_MONOTONIC);
    }
    if (script == RETRY) {
        static const int errors[] = {EINTR, EAGAIN, EBUSY, 0, ETIMEDOUT};
        assert(limit && steps < ARRAY_SIZE(errors));
        if (!steps) saved = *limit;
        assert(limit->_clockid == saved._clockid && limit->_timeout.tv_sec == saved._timeout.tv_sec &&
               limit->_timeout.tv_nsec == saved._timeout.tv_nsec);
        errno = errors[steps++];
        return errno ? -1 : 0;
    }
    if (script == HARD_ERROR) {
        errno = EINVAL;
        return -1;
    }
    if (script == TIMED_RACE || script == EARLY_WAKE) {
        assert(!steps++);
        assert(!NtAlertThreadByThreadId(H(test_thread.tid)));
        assert(!NtAlertThreadByThreadId(H(test_thread.tid)));
        if (script == TIMED_RACE) {
            assert(limit);
            errno = ETIMEDOUT;
            return -1;
        }
        assert(!limit);
    }
    return syscall(SYS_futex, word, flags, value, limit ? &limit->_timeout : NULL, NULL, FUTEX_BITSET_MATCH_ANY);
}

static void test_umtx_alerts(void)
{
    LARGE_INTEGER poll = {0}, relative = {-100000}, absolute = {SECS_1601_TO_1970 * TICKSPERSEC + 1};
    LARGE_INTEGER infinite = {TIMEOUT_INFINITE}, huge = {INT64_MIN};
    union tid_alert_entry *entry = get_tid_alert_entry(H(4));
    assert(sizeof(*entry) == 64 && sizeof(entry->p.alerted) == 4);
    const unsigned before = signals, locks = stripe_locks;
    script = RETRY;
    steps = 0;
    assert(NtWaitForAlertByThreadId(NULL, &relative) == STATUS_TIMEOUT);
    assert(steps == 5 && saved._clockid == CLOCK_MONOTONIC && entry->p.alerted == PS5_CLEAR);
    steps = 0;
    assert(NtWaitForAlertByThreadId(NULL, &huge) == STATUS_TIMEOUT);
    assert(steps == 5 && saved._clockid == CLOCK_MONOTONIC && saved._timeout.tv_sec > INT32_MAX);
    steps = 0;
    assert(NtWaitForAlertByThreadId(NULL, &absolute) == STATUS_TIMEOUT);
    assert(steps == 5 && saved._clockid == CLOCK_REALTIME && !saved._timeout.tv_sec && saved._timeout.tv_nsec == 100);
    assert(!NtAlertThreadByThreadId(H(4)));
    assert(NtWaitForAlertByThreadId(NULL, &poll) == STATUS_ALERTED && signals == before);
    script = EARLY_WAKE;
    steps = 0;
    interrupt_wake = 1;
    assert(NtWaitForAlertByThreadId(NULL, &infinite) == STATUS_ALERTED);
    assert(steps == 1 && !interrupt_wake && signals == before + 1 && entry->p.alerted == PS5_CLEAR);
    script = TIMED_RACE;
    steps = 0;
    assert(NtWaitForAlertByThreadId(NULL, &relative) == STATUS_ALERTED);
    assert(steps == 1 && signals == before + 2 && entry->p.alerted == PS5_CLEAR);
    assert(NtWaitForAlertByThreadId(NULL, &poll) == STATUS_TIMEOUT);
    script = HARD_ERROR;
    assert(NtWaitForAlertByThreadId(NULL, NULL) == STATUS_INTERNAL_ERROR);
    assert(entry->p.alerted == PS5_CLEAR && locks == stripe_locks);
    assert(!(__atomic_load_n(ps5_park_slot(4), __ATOMIC_RELAXED) & 7));
    script = REAL;
    assert(NtWaitForAlertByThreadId(NULL, &absolute) == STATUS_TIMEOUT);
    puts("PS5 alert word, absolute deadlines, interruption, spurious wake, timeout race and release diagnostics passed");
}
#endif
#define ACCESS (SYNCHRONIZE | EVENT_MODIFY_STATE)
static uintptr_t next_handle = 4;
static unsigned int server_count, transfers;
static int probe_transfer, transfer_locked;
static uintptr_t reject_transfer, last_closed;

static NTSTATUS NtClose(HANDLE handle)
{
    last_closed = (uintptr_t)handle;
    ps5_fast_sem_close(handle);
    return STATUS_SUCCESS;
}

/* The server hook stalls a transfer while a second thread tries the same
 * stripe. This forces the old publication window without sleeps or timing. */
static void *try_reset(void *arg)
{
    pthread_mutex_t *lock = ps5_fast_sem_lock(ps5_fast_sem_slot(arg));
    int status = pthread_mutex_trylock(lock);
    assert(!status || status == EBUSY);
    transfer_locked = status == EBUSY;
    if (!status) {
        pthread_mutex_unlock(lock);
        assert(NtResetEvent(arg, NULL) == SERVER_PATH);
        server_count = 0;
    }
    return NULL;
}

static int wine_server_call(struct request *req)
{
    pthread_t worker;
    if (req->operation == create_event || req->operation == create_semaphore) {
        req->handle = next_handle;
        server_count = req->initial_state + req->initial;
        return 0;
    }
    if (req->handle == reject_transfer) return STATUS_INVALID_HANDLE;
    if (probe_transfer) {
        assert(!pthread_create(&worker, NULL, try_reset, H(req->handle)));
        assert(!pthread_join(worker, NULL));
    }
    assert(req->handle == next_handle);
    if (req->operation == event_op) {
        assert(req->op == SET_EVENT);
        server_count = 1;
    } else {
        assert(req->operation == release_semaphore);
        server_count += req->count;
    }
    transfers++;
    return 0;
}

static void test_repeated_set(EVENT_TYPE type)
{
    LARGE_INTEGER poll = {0}, brief = {-10000};
    HANDLE pair[2];
    LONG previous;

    next_handle = 4;
    assert(!NtCreateEvent(&pair[0], ACCESS, NULL, NotificationEvent, FALSE));
    next_handle = 8;
    assert(!NtCreateEvent(&pair[1], ACCESS, NULL, type, FALSE));

    /* A blocking WaitAny links the second event to the first stripe. */
    assert(NtWaitForMultipleObjects(2, pair, WaitAny, FALSE, &brief) == STATUS_TIMEOUT);
    broadcasts = 0;
    assert(!NtSetEvent(pair[1], &previous) && !previous);
    assert(broadcasts == 0);
    assert(!NtSetEvent(H(9), &previous) && previous == 1);
    assert(broadcasts == 0);
    assert(NtWaitForMultipleObjects(2, pair, WaitAny, FALSE, &poll) == 1);
    if (type == NotificationEvent) {
        assert(!NtWaitForSingleObject(pair[1], FALSE, &poll));
        assert(!NtSetEvent(pair[1], NULL) && broadcasts == 0);
        assert(!NtResetEvent(pair[1], &previous) && previous == 1);
    }
    assert(NtWaitForSingleObject(pair[1], FALSE, &poll) == STATUS_TIMEOUT);
    assert(!NtSetEvent(pair[1], &previous) && !previous);
    assert(broadcasts == 0);
    ps5_fast_sem_close(pair[1]);
    ps5_fast_sem_close(pair[0]);
}

static void *wait_pair(void *arg)
{
    HANDLE *pair = arg;
    LARGE_INTEGER deadline = {-30000000};
    assert(NtWaitForMultipleObjects(2, pair, WaitAny, FALSE, &deadline) == 1);
    return NULL;
}

static void *wait_single(void *arg)
{
    assert(!NtWaitForSingleObject(arg, FALSE, NULL));
    return NULL;
}

static void test_live_waiters(void)
{
    HANDLE pair[2];
    pthread_t threads[2];
    next_handle = 4;
    assert(!NtCreateEvent(&pair[0], ACCESS, NULL, NotificationEvent, FALSE));
    next_handle = 8;
    assert(!NtCreateEvent(&pair[1], ACCESS, NULL, NotificationEvent, FALSE));
    unsigned int first = ps5_fast_sem_stripe(ps5_fast_sem_slot(pair[0]));
    unsigned int second = ps5_fast_sem_stripe(ps5_fast_sem_slot(pair[1]));
    broadcasts = 0;
    assert(!pthread_create(&threads[0], NULL, wait_pair, pair));
    assert(!pthread_create(&threads[1], NULL, wait_single, pair[1]));
    while (!__atomic_load_n(&ps5_sleepers[first].count, __ATOMIC_RELAXED) ||
           !__atomic_load_n(&ps5_sleepers[second].count, __ATOMIC_RELAXED))
        sched_yield();
    assert(!NtSetEvent(pair[1], NULL));
    assert(!pthread_join(threads[0], NULL));
    assert(!pthread_join(threads[1], NULL));
    assert(broadcasts == 2);
    assert(!ps5_sleepers[first].count && !ps5_sleepers[second].count);
    assert(!NtResetEvent(pair[1], NULL));
    assert(!NtSetEvent(pair[1], NULL) && broadcasts == 2);
    ps5_fast_sem_close(pair[1]);
    ps5_fast_sem_close(pair[0]);
}

/* The first two allocations rendezvous inside the allocator. Both readers
 * must have observed the empty slot before either can publish its block. */
static union tid_alert_entry mappings[4][TID_ALERT_BLOCK_SIZE];
static unsigned allocated;
static void *discarded;

static void *anon_mmap_alloc(size_t size, int prot)
{
    unsigned index = __atomic_fetch_add(&allocated, 1, __ATOMIC_ACQ_REL);
    assert(size == 65536 && prot == (PROT_READ | PROT_WRITE));
    assert(index < ARRAY_SIZE(mappings));
    while (__atomic_load_n(&allocated, __ATOMIC_ACQUIRE) < 2)
        sched_yield();
    return mappings[index];
}

static int munmap(void *block, size_t size)
{
    assert(size == 65536);
    assert(!__atomic_exchange_n(&discarded, block, __ATOMIC_RELAXED));
    return 0;
}

static void *lookup_alert(void *tid)
{
    return get_tid_alert_entry(tid);
}

static void test_alert_blocks(void)
{
    const uintptr_t stride = 4 * TID_ALERT_BLOCK_SIZE;
    const uintptr_t last = ARRAY_SIZE(tid_alert_blocks) * stride;
    pthread_t worker;
    void *other;
    union tid_alert_entry *first;

    assert(!is_alert_tid_valid(H(0)) && !get_tid_alert_entry(H(0)));
    assert(!is_alert_tid_valid(H(last + 4)));
    assert(NtAlertThreadByThreadId(H(last + 4)) == STATUS_INVALID_CID);
    assert(!allocated);

    assert(!pthread_create(&worker, NULL, lookup_alert, H(4)));
    first = get_tid_alert_entry(H(4));
    assert(!pthread_join(worker, &other));
    assert(allocated == 2 && first == other);
    assert((first == mappings[0] && discarded == mappings[1]) ||
           (first == mappings[1] && discarded == mappings[0]));
    assert(get_tid_alert_entry(H(4)) == first);
    assert(get_tid_alert_entry(H(stride)) == first + TID_ALERT_BLOCK_SIZE - 1);
    assert(allocated == 2);

    assert(get_tid_alert_entry(H(stride + 4)) == mappings[2]);
    assert(is_alert_tid_valid(H(last)));
    assert(get_tid_alert_entry(H(last)) == &mappings[3][TID_ALERT_BLOCK_SIZE - 1]);
    assert(allocated == 4);
}

static void *alert_waiter(void *unused)
{
    (void)unused;
    assert(NtWaitForAlertByThreadId(NULL, NULL) == STATUS_ALERTED);
    return NULL;
}

enum { HANDOFF_ROUNDS = 4096 };

static void *alert_peer(void *unused)
{
    (void)unused;
    test_thread.tid = 8;
    for (unsigned i = 0; i < HANDOFF_ROUNDS; ++i) {
        assert(NtWaitForAlertByThreadId(NULL, NULL) == STATUS_ALERTED);
        assert(!NtAlertThreadByThreadId(H(4)));
    }
    return NULL;
}

static void test_alert_handoff(void)
{
    union tid_alert_entry *peer = get_tid_alert_entry(H(8));
    pthread_t worker;
    LARGE_INTEGER poll = {0}, brief = {-100}, deadline = {-30000000};
#if PC5_TRACE
    assert(!pthread_mutex_init(&peer->p.lock, NULL));
    assert(!pthread_cond_init(&peer->p.cond, NULL));
#endif
    assert(!pthread_create(&worker, NULL, alert_peer, NULL));
    for (unsigned i = 0; i < HANDOFF_ROUNDS; ++i) {
        assert(!NtAlertThreadByThreadId(H(8)));
        /* A timeout may win the race, but the reply must be delivered
         * exactly once before the next request is issued. */
        NTSTATUS status = NtWaitForAlertByThreadId(NULL, (i & 1) ? &brief : &poll);
        if (status == STATUS_TIMEOUT)
            status = NtWaitForAlertByThreadId(NULL, &deadline);
        assert(status == STATUS_ALERTED);
        assert(NtWaitForAlertByThreadId(NULL, &poll) == STATUS_TIMEOUT);
    }
    assert(!pthread_join(worker, NULL));
    assert(!peer->p.alerted);
#if PC5_TRACE
    assert(!pthread_cond_destroy(&peer->p.cond));
    assert(!pthread_mutex_destroy(&peer->p.lock));
#endif
}

static void *alert_burst(void *arg)
{
    test_thread.tid = (uintptr_t)arg;
    for (unsigned i = 0; i < 1024; ++i)
        assert(!NtAlertThreadByThreadId(H(4)));
    return NULL;
}

static void test_concurrent_alerts(void)
{
    pthread_t writers[4];
    LARGE_INTEGER poll = {0};
    unsigned before = signals;
    for (unsigned i = 0; i < 4; ++i)
        assert(!pthread_create(&writers[i], NULL, alert_burst, H(8 + i * 4)));
    for (unsigned i = 0; i < 4; ++i)
        assert(!pthread_join(writers[i], NULL));
    assert(signals == before);
    assert(NtWaitForAlertByThreadId(NULL, &poll) == STATUS_ALERTED);
    assert(NtWaitForAlertByThreadId(NULL, &poll) == STATUS_TIMEOUT);
}

static void test_sleeping_senders(void)
{
    union tid_alert_entry *target = get_tid_alert_entry(H(4));
    pthread_t waiter, writers[4];
    LARGE_INTEGER poll = {0};
    unsigned before = signals;

    assert(!pthread_create(&waiter, NULL, alert_waiter, NULL));
    while (__atomic_load_n(&target->p.alerted, __ATOMIC_ACQUIRE) != PS5_SLEEPING)
        sched_yield();
    for (unsigned i = 0; i < 4; ++i)
        assert(!pthread_create(&writers[i], NULL, alert_burst, H(8 + i * 4)));
    for (unsigned i = 0; i < 4; ++i)
        assert(!pthread_join(writers[i], NULL));
    assert(!pthread_join(waiter, NULL));
    assert(signals == before + 1);
#if PC5_TRACE
    assert(!target->p.signal_us);
#endif
    /* Later senders may have installed one more pending alert. */
    NTSTATUS pending = NtWaitForAlertByThreadId(NULL, &poll);
    assert(pending == STATUS_ALERTED || pending == STATUS_TIMEOUT);
    assert(NtWaitForAlertByThreadId(NULL, &poll) == STATUS_TIMEOUT);
}

static void test_wait_registration(void)
{
    LARGE_INTEGER brief = {-10000}, poll = {0};
    HANDLE pair[2];
    next_handle = 256;
    assert(!NtCreateEvent(&pair[1], ACCESS, NULL, NotificationEvent, FALSE));
    struct ps5_fast_sem *secondary = ps5_fast_sem_slot(pair[1]);
    for (unsigned i = 1; i < 64; ++i) {
        next_handle = i * 4;
        assert(!NtCreateEvent(&pair[0], ACCESS, NULL, NotificationEvent, FALSE));
        assert(NtWaitForMultipleObjects(2, pair, WaitAny, FALSE, &brief) == STATUS_TIMEOUT);
        assert(!secondary->linked && secondary->state == 1);
        ps5_fast_sem_close(pair[0]);
    }
    next_handle = 4;
    assert(!NtCreateEvent(&pair[0], ACCESS, NULL, NotificationEvent, FALSE));
    pthread_t workers[2];
    for (unsigned i = 0; i < 2; ++i)
        assert(!pthread_create(&workers[i], NULL, wait_pair, pair));
    while (__atomic_load_n(&ps5_sleepers[1].count, __ATOMIC_RELAXED) != 2) sched_yield();
    assert(!NtSetEvent(pair[1], NULL));
    for (unsigned i = 0; i < 2; ++i) assert(!pthread_join(workers[i], NULL));
    assert(!secondary->linked);
    assert(!NtWaitForMultipleObjects(1, pair + 1, WaitAny, FALSE, &poll));
    assert(!NtWaitForMultipleObjects(1, pair + 1, WaitAll, FALSE, &poll));
    assert(secondary->state == 1);
    ULONGLONG generation = secondary->generation;
    ps5_fast_sem_close(pair[1]);
    next_handle = 256;
    assert(!NtCreateEvent(&pair[1], ACCESS, NULL, SynchronizationEvent, TRUE));
    assert(secondary->generation != generation);
    pthread_mutex_lock(ps5_fast_sem_lock(secondary));
    ps5_fast_link_locked(secondary, 1);
    ps5_fast_link_locked(secondary, 1);
    ps5_fast_unlink_locked(secondary, 1, generation);
    ps5_fast_unlink_locked(secondary, 1, secondary->generation);
    assert(secondary->linked == 2);
    ps5_fast_unlink_locked(secondary, 1, secondary->generation);
    assert(!secondary->linked);
    pthread_mutex_unlock(ps5_fast_sem_lock(secondary));
    assert(!NtWaitForMultipleObjects(1, pair + 1, WaitAll, FALSE, &poll));
    assert(NtWaitForMultipleObjects(1, pair + 1, WaitAny, FALSE, &poll) == STATUS_TIMEOUT);
    ps5_fast_sem_close(pair[1]);
    ps5_fast_sem_close(pair[0]);
}

#if PC5_TRACE
static void test_dense_wait_slice(void)
{
    struct ps5_wait_writer *writer = &ps5_wait_writers[1];
    struct ps5_wait_bucket *stats = &ps5_wait_stats[PS5_SINGLE][1];
    const unsigned int before = ps5_path_write;
    const unsigned long long samples = stats->samples;
    unsigned long long calls = writer->calls[PS5_SINGLE];

    assert(!ps5_trace_wait_slice(1079999));
    assert(ps5_trace_wait_slice(1080000));
    assert(ps5_trace_wait_slice(1099999));
    assert(!ps5_trace_wait_slice(1100000));
    /* Pick two consecutive calls outside the regular sample schedule. */
    while (!(((unsigned int)(calls + 1) * 2654435769u) >> 27) ||
           !(((unsigned int)(calls + 2) * 2654435769u) >> 27)) ++calls;
    writer->owner = (uintptr_t)&test_thread;
    writer->calls[PS5_SINGLE] = calls;
    trace_time = 1080000;
    PS5_TIME_WAIT(PS5_SINGLE, trace_time += 150);
    assert(ps5_path_write == before + 1 && stats->samples == samples);
    assert(ps5_paths[before % PS5_WAIT_PATHS].start == 1080000);
    assert(ps5_paths[before % PS5_WAIT_PATHS].end == 1080150);
    trace_time = 1120000;
    PS5_TIME_WAIT(PS5_SINGLE, trace_time += 150);
    assert(ps5_path_write == before + 1 && stats->samples == samples);
    assert(writer->calls[PS5_SINGLE] == calls + 2);
    trace_time = 0;
    ps5_path_read = ps5_path_write;
    puts("Dense wait slice boundaries and independent aggregate sampling passed");
}

static void test_wait_samples(void)
{
    struct ps5_wait_signal note = { .stamp = 10100, .sender = 8 };
    struct ps5_wait_bucket *bucket = NULL;
    unsigned int start = ps5_path_write;
    unsigned int before = ps5_path_lost;
    struct ps5_wait_writer *writer = &ps5_wait_writers[1];
    unsigned long long local = writer->calls[PS5_ALERT];
    unsigned long long shared = ps5_wait_stats[PS5_ALERT][1].calls;
    /* The same stripe can serve another thread while its owner sleeps. */
    writer->owner = (uintptr_t)&test_thread;
    ps5_wait_start(PS5_ALERT, &bucket);
    assert(writer->calls[PS5_ALERT] == local + 1);
    writer->owner = (uintptr_t)&note;
    ps5_wait_start(PS5_ALERT, &bucket);
    assert(ps5_wait_stats[PS5_ALERT][1].calls == shared + 1);
    writer->owner = (uintptr_t)&test_thread;
    ps5_save_path(PS5_ALERT, 10000, 10125, 55, 90, &note);
    struct ps5_wait_path p = ps5_paths[start % PS5_WAIT_PATHS];
    assert(p.tid == 4 && p.thread == (uintptr_t)pthread_self());
    assert(p.start == 10000 && p.end == 10125 && p.sender == 8 && p.signal == 10100);
    ps5_save_path(PS5_SERVER, 900000, 900400, 55, 90, NULL);
    assert(ps5_path_write == start + 1);
    ps5_save_path(PS5_SERVER, 999900, 1000100, 55, 90, NULL);
    assert(ps5_path_write == start + 2);
    ps5_report_paths();
    assert(ps5_path_write == ps5_path_read);
    ps5_path_write = ps5_path_read = ~0u - 304;
    for (unsigned i = 0; i <= PS5_WAIT_PATHS; ++i)
        ps5_save_path(PS5_SINGLE, 1000, 2000, i, i + 1, NULL);
    assert(ps5_path_write - ps5_path_read == PS5_WAIT_PATHS && ps5_path_lost == before + 1);
    for (unsigned i = 0; i < PS5_WAIT_PATHS; ++i)
        assert(ps5_paths[(ps5_path_read + i) % PS5_WAIT_PATHS].cpu0 == i);
    ps5_path_read = ps5_path_write;
}
#endif

struct exchange_pair {
    unsigned int tid;
    unsigned int rounds;
    unsigned int ready;
};

static void *running_producer(void *arg)
{
    struct exchange_pair *pair = arg;
    test_thread.tid = pair->tid + 4;
    for (unsigned int i = 1; i <= pair->rounds; ++i) {
        while (__atomic_load_n(&pair->ready, __ATOMIC_ACQUIRE) != i)
            __asm__ __volatile__("pause");
        assert(!NtAlertThreadByThreadId(H(pair->tid)));
    }
    return NULL;
}

static void test_running_sender(void)
{
    enum { ROUNDS = 4096 };
    struct exchange_pair pair = {4, ROUNDS, 0};
    pthread_t worker;
    LARGE_INTEGER poll = {0};
    union tid_alert_entry *entry = get_tid_alert_entry(H(4));

    /* No timing assumptions: either an early alert or an ordinary wake is
     * valid. The producer cannot advance until we request another alert. */
    assert(!pthread_create(&worker, NULL, running_producer, &pair));
    for (unsigned int i = 1; i <= pair.rounds; ++i) {
        __atomic_store_n(&pair.ready, i, __ATOMIC_RELEASE);
        assert(NtWaitForAlertByThreadId(NULL, NULL) == STATUS_ALERTED);
        assert(NtWaitForAlertByThreadId(NULL, &poll) == STATUS_TIMEOUT);
    }
    assert(!pthread_join(worker, NULL));
    assert(entry->p.alerted == PS5_CLEAR);
#if PC5_TRACE
    assert(!entry->p.signal_us);
#endif
}

static void test_alerts(void)
{
    union tid_alert_entry *target = get_tid_alert_entry(H(4));
    LARGE_INTEGER poll = {0}, brief = {-10000};
    pthread_t thread;
#if PC5_TRACE
    assert(!pthread_mutex_init(&target->p.lock, NULL));
    assert(!pthread_cond_init(&target->p.cond, NULL));
    /* Early alerts and zero-time polls must work even with the mutex held. */
    pthread_mutex_lock(&target->p.lock);
#endif
    assert(!NtAlertThreadByThreadId(H(4)));
    assert(!NtAlertThreadByThreadId(H(4)));
    assert(!signals);
    assert(NtWaitForAlertByThreadId(NULL, &poll) == STATUS_ALERTED);
    assert(NtWaitForAlertByThreadId(NULL, &poll) == STATUS_TIMEOUT);
#if PC5_TRACE
    pthread_mutex_unlock(&target->p.lock);
#endif
    assert(NtWaitForAlertByThreadId(NULL, &brief) == STATUS_TIMEOUT);
    assert(target->p.alerted == PS5_CLEAR);
    for (unsigned i = 0; i < 64; ++i) {
        assert(!pthread_create(&thread, NULL, alert_waiter, NULL));
        while (__atomic_load_n(&target->p.alerted, __ATOMIC_ACQUIRE) != PS5_SLEEPING)
            sched_yield();
        assert(!NtAlertThreadByThreadId(H(4)));
        assert(!pthread_join(thread, NULL));
        assert(!target->p.alerted);
#if PC5_TRACE
        assert(!target->p.signal_us);
#endif
    }
    assert(signals == 64);
#if PC5_TRACE
    assert(ps5_wait_stats[PS5_WAKE][1].samples);
    unsigned long long total = 0;
    for (unsigned i = 0; i < 5; ++i) total += ps5_wait_stats[PS5_WAKE][1].bins[i];
    assert(total == ps5_wait_stats[PS5_WAKE][1].samples);
    assert(ps5_wait_stats[PS5_PRESIGNAL][1].calls == 1);
    assert(ps5_wait_stats[PS5_COALESCED][1].calls == 1);
#endif
    test_alert_handoff();
    test_concurrent_alerts();
    test_sleeping_senders();
    test_running_sender();
#if PC5_TRACE
    pthread_cond_destroy(&target->p.cond);
    pthread_mutex_destroy(&target->p.lock);
#else
    test_umtx_alerts();
#endif
}

static void test_local_query(void)
{
    EVENT_BASIC_INFORMATION event = {0};
    SEMAPHORE_BASIC_INFORMATION sem = {0};
    HANDLE h;
    ULONG length = 77;
    unsigned initial = transfers;
    next_handle = 4;
    assert(!NtCreateEvent(&h, ACCESS | EVENT_QUERY_STATE, NULL, NotificationEvent, TRUE));
    assert(NtQueryEvent(h, 7, &event, sizeof(event), &length) == STATUS_INVALID_INFO_CLASS);
    assert(NtQueryEvent(h, 0, &event, 1, &length) == STATUS_INFO_LENGTH_MISMATCH);
    assert(length == 77 && !event.EventState);
    assert(!NtQueryEvent(H(7), 0, &event, sizeof(event), &length));
    assert(event.EventType == NotificationEvent && event.EventState == 1 && length == sizeof(event));
    assert(!NtResetEvent(h, NULL));
    assert(!NtQueryEvent(h, 0, &event, sizeof(event), NULL) && !event.EventState);
    ps5_fast_sem_close(h);
    assert(!NtCreateSemaphore(&h, ACCESS | SEMAPHORE_QUERY_STATE, NULL, 2, 5));
    assert(!NtQuerySemaphore(H(5), 0, &sem, sizeof(sem), &length));
    assert(length == sizeof(sem) && sem.CurrentCount == 2 && sem.MaximumCount == 5);
    assert(ps5_fast_sem_slot(h)->state == 1 && transfers == initial);
    length = 77;
    assert(NtQueryEvent(h, 0, &event, sizeof(event), &length) == SERVER_PATH);
    assert(length == 77 && ps5_fast_sem_slot(h)->state == 2);
    ps5_fast_sem_close(h);
    assert(!NtCreateEvent(&h, ACCESS, NULL, SynchronizationEvent, FALSE));
    assert(NtQueryEvent(h, 0, &event, sizeof(event), &length) == SERVER_PATH);
    assert(length == 77);
    ps5_fast_sem_close(h);
}

struct claim_args { HANDLE pair[2]; NTSTATUS result; };
static void *claim_all(void *ptr)
{
    struct claim_args *a = ptr;
    LARGE_INTEGER deadline = {-5000000};
    a->result = NtWaitForMultipleObjects(2, a->pair, WaitAll, FALSE, &deadline);
    return NULL;
}

/* Simulate another thread transferring the pending object in the unlocked
 * part of a timed wait. Capture the budget passed to the server boundary. */
static int publish_on_wait(pthread_cond_t *cond, pthread_mutex_t *lock, const struct timespec *until)
{
    if (!publish_wait) return pthread_cond_timedwait(cond, lock, until);
    HANDLE handle = publish_wait;
    publish_wait = NULL;
    assert(!pthread_mutex_unlock(lock));
    ps5_fast_sem_demote(handle);
    fake_start += fake_elapsed;
    assert(!pthread_mutex_lock(lock));
    return 0;
}

static void test_ready_wait_clock(void)
{
    const LARGE_INTEGER relative = {-10000};
    const LARGE_INTEGER poll = {0};
    HANDLE h;
    next_handle = 4;
    assert(!NtCreateEvent(&h, ACCESS, NULL, SynchronizationEvent, TRUE));
    budget_reads = 0;
    assert(!NtWaitForSingleObject(h, FALSE, &relative));
    assert(!budget_reads);
    assert(NtWaitForSingleObject(h, FALSE, &poll) == STATUS_TIMEOUT);
    assert(!budget_reads);
    assert(NtWaitForSingleObject(h, FALSE, &relative) == STATUS_TIMEOUT);
    assert(budget_reads == 1);
    ps5_fast_sem_close(h);
    assert(!NtCreateSemaphore(&h, ACCESS, NULL, 2, 2));
    budget_reads = 0;
    assert(!NtWaitForSingleObject(h, FALSE, &relative));
    assert(!NtWaitForSingleObject(h, FALSE, &relative));
    assert(!budget_reads);
    assert(NtWaitForSingleObject(h, FALSE, &poll) == STATUS_TIMEOUT);
    ps5_fast_sem_close(h);
    puts("Ready event and semaphore waits skipped deadline reads");
}

static void test_handoff_budget(void)
{
    static const struct { LONGLONG timeout; ULONGLONG elapsed; LONGLONG expected; } cases[] = {
        {-10000, 0, -10000}, {-10000, 7500, -2500}, {-10000, 9999, -1},
        {-10000, 10000, 0}, {-10000, 11000, 0},
        {INT64_MIN, 1, INT64_MIN + 1},
        {INT64_MAX - 1, 7500, INT64_MAX - 1}
    };
    for (unsigned n = 1; n <= 2; ++n) {
        for (unsigned i = 0; i < ARRAY_SIZE(cases); ++i) {
            LARGE_INTEGER timeout = {cases[i].timeout};
            HANDLE handles[2];
            for (unsigned j = 0; j < n; ++j) {
                next_handle = 4 * (j + 1);
                assert(!NtCreateEvent(handles+j, ACCESS, NULL, SynchronizationEvent, FALSE));
            }
            fake_start = 100;
            fake_elapsed = cases[i].elapsed;
            server_budget = 42;
            publish_wait = handles[n - 1];
            NTSTATUS status = n == 1 ? NtWaitForSingleObject(handles[0], FALSE, &timeout)
                                     : NtWaitForMultipleObjects(n, handles, WaitAny, FALSE, &timeout);
            assert(status == SERVER_PATH && !publish_wait);
            assert(timeout.QuadPart == cases[i].timeout && server_budget == cases[i].expected);
            fake_start = 0;
            for (unsigned j = 0; j < n; ++j) ps5_fast_sem_close(handles[j]);
        }
    }
    puts("Relative handoff budgets, exact deadline, INT64_MIN and absolute deadlines passed");
}

static void test_wait_set_owners(void)
{
    HANDLE set[MAXIMUM_WAIT_OBJECTS];
    const LARGE_INTEGER brief = {-40000};
    for (unsigned i = 0; i < ARRAY_SIZE(set); ++i) set[i] = H(4 * (i + 1));
    /* Server-only sets need neither local initialization nor any locks.
     * The client must still pass the original budget to the server. */
    stripe_locks = budget_reads = 0;
    assert(NtWaitForMultipleObjects(64, set, WaitAll, FALSE, &brief) == SERVER_PATH);
    assert(server_budget == brief.QuadPart);
    printf("Server-only set, stripe locks=%u, budget reads=%u\n", stripe_locks, budget_reads);
    assert(!stripe_locks && !budget_reads);

    /* A mixed set still has to export the private count exactly once. */
    next_handle = 4;
    assert(!NtCreateSemaphore(set, ACCESS, NULL, 1, 2));
    set[0] = H(5);
    unsigned before = transfers;
    stripe_locks = budget_reads = 0;
    assert(NtWaitForMultipleObjects(2, set, WaitAny, FALSE, &brief) == SERVER_PATH);
    assert(stripe_locks == 1 && !budget_reads && server_budget == brief.QuadPart);
    assert(transfers == before + 1 && server_count == 1);
    stripe_locks = 0;
    assert(NtWaitForMultipleObjects(2, set, WaitAny, FALSE, &brief) == SERVER_PATH);
    assert(!stripe_locks && !budget_reads && transfers == before + 1);
    ps5_fast_sem_close(set[0]);
}

static void test_local_sets(void)
{
    HANDLE h[MAXIMUM_WAIT_OBJECTS];
    LARGE_INTEGER poll = {0};
    struct claim_args a[2] = {0};
    pthread_t workers[2];
    for (unsigned i = 0; i < MAXIMUM_WAIT_OBJECTS; ++i) {
        next_handle = 4 * (64 - i);
        assert(!NtCreateEvent(h+i, ACCESS, NULL, SynchronizationEvent, i != 63));
    }
    assert(NtWaitForMultipleObjects(64, h, WaitAll, FALSE, &poll) == STATUS_TIMEOUT);
    for (unsigned i = 0; i < 63; ++i) assert(ps5_fast_sem_slot(h[i])->count == 1);
    assert(!NtSetEvent(h[63], NULL));
    assert(!NtWaitForMultipleObjects(64, h, WaitAll, FALSE, &poll));
    assert(NtWaitForMultipleObjects(64, h, WaitAny, FALSE, &poll) == STATUS_TIMEOUT);
    assert(!NtSetEvent(h[51], NULL) && !NtSetEvent(h[33], NULL));
    assert(NtWaitForMultipleObjects(64, h, WaitAny, FALSE, &poll) == 33);
    assert(NtWaitForMultipleObjects(64, h, WaitAny, FALSE, &poll) == 51);
    for (unsigned i = 0; i < 64; ++i) ps5_fast_sem_close(h[i]);

    next_handle = 4;
    assert(!NtCreateEvent(&h[0], ACCESS, NULL, NotificationEvent, TRUE));
    next_handle = 8;
    assert(!NtCreateSemaphore(&h[1], ACCESS, NULL, 0, 2));
    for (unsigned i = 0; i < 2; ++i) {
        a[i].pair[0] = h[i];
        a[i].pair[1] = h[1-i];
        assert(!pthread_create(&workers[i], NULL, claim_all, a+i));
    }
    for (int i = 1; i <= 2; ++i) {
        LONGLONG end = monotonic_ticks() + 2 * TICKSPERSEC;
        while (!__atomic_load_n(&ps5_sleepers[i].count, __ATOMIC_RELAXED)) {
            assert(monotonic_ticks() < end);
            sched_yield();
        }
    }
    assert(!NtReleaseSemaphore(h[1], 1, NULL));
    for (int i = 0; i < 2; ++i) assert(!pthread_join(workers[i], NULL));
    assert((a[0].result == STATUS_WAIT_0 && a[1].result == STATUS_TIMEOUT) ||
           (a[1].result == STATUS_WAIT_0 && a[0].result == STATUS_TIMEOUT));
    assert(!NtWaitForSingleObject(h[0], FALSE, &poll));
    assert(!ps5_fast_sem_slot(h[0])->linked && !ps5_fast_sem_slot(h[1])->linked);
    ps5_fast_sem_close(h[1]);
    ps5_fast_sem_close(h[0]);
    next_handle = 4;
    assert(!NtCreateEvent(h, ACCESS, NULL, NotificationEvent, TRUE));
    next_handle = 260;
    assert(!NtCreateSemaphore(h+1, ACCESS, NULL, 1, 1));
    assert(!NtWaitForMultipleObjects(2, h, WaitAll, FALSE, &poll));
    assert(!ps5_fast_sem_slot(h[1])->count && ps5_fast_sem_slot(h[0])->count);
    ps5_fast_sem_close(h[1]);
    ps5_fast_sem_close(h[0]);
}

static void test_rejected_handoff(void)
{
    const uintptr_t saved = next_handle;
    const LARGE_INTEGER poll = {0};
    HANDLE h, pair[2];
    unsigned before = transfers;

    next_handle = 4;
    assert(!NtCreateEvent(&h, ACCESS, NULL, SynchronizationEvent, TRUE));
    struct ps5_fast_sem *slot = ps5_fast_sem_slot(h);
    ULONGLONG generation = slot->generation;
    slot->linked = 2;
    reject_transfer = next_handle;
    assert(NtWaitForSingleObject(H(5), TRUE, &poll) == STATUS_INVALID_HANDLE);
    assert(slot->state == 1 && slot->count == 1 && slot->generation == generation);
    assert(slot->linked == 2 && !server_count && transfers == before);
    slot->linked = 0;
    assert(!NtWaitForSingleObject(h, FALSE, &poll));
    assert(NtWaitForSingleObject(h, FALSE, &poll) == STATUS_TIMEOUT);
    assert(!NtSetEvent(h, NULL));
    reject_transfer = 0;
    assert(!ps5_fast_sem_demote(h));
    assert(!ps5_fast_sem_demote(h));
    assert(transfers == before + 1 && server_count == 1);
    ps5_fast_sem_close(h);

    assert(!NtCreateEvent(&pair[0], ACCESS, NULL, NotificationEvent, FALSE));
    next_handle = 8;
    assert(!NtCreateSemaphore(&pair[1], ACCESS, NULL, 2, 3));
    reject_transfer = next_handle;
    assert(NtWaitForMultipleObjects(2, pair, WaitAll, TRUE, &poll) == STATUS_INVALID_HANDLE);
    assert(ps5_fast_sem_slot(pair[0])->state == 2);
    slot = ps5_fast_sem_slot(pair[1]);
    assert(slot->state == 1 && slot->count == 2 && !server_count);
    assert(!NtWaitForSingleObject(pair[1], FALSE, &poll));
    reject_transfer = 0;
    assert(!ps5_fast_sem_demote(pair[1]));
    assert(server_count == 1 && transfers == before + 2);
    ps5_fast_sem_close(pair[0]);
    ps5_fast_sem_close(pair[1]);

    assert(!NtCreateSemaphore(&h, ACCESS, NULL, 2, 3));
    next_handle += 4 * PS5_FSEM_SLOTS;
    reject_transfer = next_handle;
    HANDLE other = NULL;
    assert(NtCreateEvent(&other, ACCESS, NULL, NotificationEvent, TRUE) == STATUS_INVALID_HANDLE);
    assert(!other && last_closed == next_handle);
    last_closed = 0;
    assert(NtCreateSemaphore(&other, ACCESS, NULL, 1, 2) == STATUS_INVALID_HANDLE);
    assert(!other && last_closed == next_handle);
    assert(slot->handle == h && slot->state == 1 && slot->count == 2);
    ps5_fast_sem_close(h);
    reject_transfer = 0;
    next_handle = saved;
    puts("Rejected transfers preserved private signals, links, mixed ownership and colliding handles");
}

static void *set_across_handoff(void *arg)
{
    pause_before_lock = ps5_fast_sem_lock(ps5_fast_sem_slot(arg));
    assert(NtSetEvent(arg, NULL) == SERVER_PATH);
    assert(!pause_before_lock);
    return NULL;
}

static void test_slot_ownership(void)
{
    HANDLE event, sem;
    const LARGE_INTEGER poll = {0};
    LARGE_INTEGER timeout = {-100000};
    HANDLE foreign = H(4 + 4 * PS5_FSEM_SLOTS);
    const uintptr_t saved = next_handle;
    next_handle = 4;
    assert(!NtCreateEvent(&event, ACCESS | EVENT_QUERY_STATE, NULL, SynchronizationEvent, TRUE));
    struct ps5_fast_sem *s = ps5_fast_sem_slot(event);
    assert(s == ps5_fast_sem_slot(foreign));
    EVENT_BASIC_INFORMATION info;
    assert(!pthread_mutex_lock(ps5_fast_sem_lock(s)));
    /* Holding the colliding stripe makes any unnecessary acquisition hang
     * until the harness timeout. No timing-dependent assertions are needed. */
    assert(NtSetEvent(foreign, NULL) == SERVER_PATH);
    assert(NtResetEvent(H((uintptr_t)foreign | 3), NULL) == SERVER_PATH);
    assert(NtQueryEvent(foreign, 0, &info, sizeof(info), NULL) == SERVER_PATH);
    assert(NtReleaseSemaphore(foreign, 1, NULL) == SERVER_PATH);
    assert(NtWaitForSingleObject(foreign, FALSE, &timeout) == SERVER_PATH);
    assert(server_budget == timeout.QuadPart);
    assert(!ps5_fast_sem_demote(foreign));
    ps5_fast_sem_close(foreign);
    assert(!pthread_mutex_unlock(ps5_fast_sem_lock(s)));

    assert(!NtWaitForSingleObject(H(7), FALSE, &poll));
    pthread_t setter;
    /* Stop a setter after the owner lookup. The transfer commits before
     * the setter can lock, so it must recheck state and use the server. */
    assert(!pthread_create(&setter, NULL, set_across_handoff, H(6)));
    while (__atomic_load_n(&lock_phase, __ATOMIC_ACQUIRE) != 1)
        sched_yield();
    assert(!ps5_fast_sem_demote(H(5)));
    __atomic_store_n(&lock_phase, 2, __ATOMIC_RELEASE);
    assert(!pthread_join(setter, NULL));
    assert(!s->count);
    assert(!pthread_mutex_lock(ps5_fast_sem_lock(s)));
    assert(NtWaitForSingleObject(H(6), FALSE, &poll) == SERVER_PATH);
    assert(NtSetEvent(event, NULL) == SERVER_PATH);
    assert(!ps5_fast_sem_demote(H(7)));
    assert(!pthread_mutex_unlock(ps5_fast_sem_lock(s)));
    ps5_fast_sem_close(H(6));
    assert(!NtCreateSemaphore(&sem, ACCESS, NULL, 1, 2));
    assert(sem == event);
    assert(!NtWaitForSingleObject(H(5), FALSE, &poll));
    assert(NtWaitForSingleObject(sem, FALSE, &poll) == STATUS_TIMEOUT);
    ps5_fast_sem_close(sem);
    next_handle = saved;
}

/* Time just the local decision. The harness stops at the server boundary. */
static void measure_slot(const char *kind, HANDLE base, BOOL local)
{
    const unsigned int rounds = 300000;
    LARGE_INTEGER poll = {0};
    unsigned int done = 0;
    LONGLONG start = monotonic_ticks();

    for (unsigned int i = 0; i < rounds; ++i) {
        HANDLE tagged = H((uintptr_t)base | (i & 3));
        done += NtSetEvent(tagged, NULL) == (local ? STATUS_SUCCESS : SERVER_PATH);
        done += NtWaitForSingleObject(tagged, FALSE, &poll) == (local ? STATUS_WAIT_0 : SERVER_PATH);
        done += NtResetEvent(tagged, NULL) == (local ? STATUS_SUCCESS : SERVER_PATH);
        if (!local) done += !ps5_fast_sem_demote(tagged);
    }
    LONGLONG elapsed = monotonic_ticks() - start;
    assert(done == rounds * (local ? 3u : 4u));
    printf("%s %.3f ns/op\n", kind, 100.0 * elapsed / (rounds * (local ? 3 : 4)));
}

static void *enter_threaded_mode(void *arg)
{
    return arg;
}

static void benchmark_slots(void)
{
    HANDLE event;
    pthread_t worker;
    assert(!pthread_create(&worker, NULL, enter_threaded_mode, NULL));
    assert(!pthread_join(worker, NULL));
    next_handle = 4;
    assert(!NtCreateEvent(&event, ACCESS, NULL, SynchronizationEvent, FALSE));
    measure_slot("empty", H(8), FALSE);
    measure_slot("collision", H(4 + 4 * PS5_FSEM_SLOTS), FALSE);
    measure_slot("private", event, TRUE);
    LONGLONG start = monotonic_ticks();
    for (unsigned int i = 0; i < 300000; ++i)
        ps5_fast_sem_close(H(4 + 4 * PS5_FSEM_SLOTS + (i & 3)));
    printf("foreign_close %.3f ns/op\n", (monotonic_ticks() - start) / 3000.0);
    assert(!ps5_fast_sem_demote(event));
    measure_slot("server", event, FALSE);
    ps5_fast_sem_close(event);
}

static void test_local_handoff(void)
{
    const LARGE_INTEGER poll = {0}, relative = {-500000};
    const uintptr_t saved = next_handle;
    const unsigned initial = transfers;
    HANDLE a, b;
    for (unsigned int stride = 1; stride <= PS5_FSEM_LOCKS; stride *= PS5_FSEM_LOCKS) {
        next_handle = 4;
        assert(!NtCreateEvent(&a, ACCESS, NULL, SynchronizationEvent, FALSE));
        next_handle = 4 + 4 * stride;
        assert(!NtCreateEvent(&b, ACCESS, NULL, SynchronizationEvent, TRUE));
        assert(!NtSignalAndWaitForSingleObject(H(7), H(next_handle | 2), FALSE, &relative));
        assert(!NtSignalAndWaitForSingleObject(b, a, FALSE, NULL));
        assert(!NtSignalAndWaitForSingleObject(a, b, FALSE, &poll));
        assert(!NtWaitForSingleObject(a, FALSE, &poll));
        assert(NtWaitForSingleObject(a, FALSE, &poll) == STATUS_TIMEOUT);
        assert(transfers == initial);
        ps5_fast_sem_close(a);
        ps5_fast_sem_close(b);
    }
    next_handle = 4;
    assert(!NtCreateSemaphore(&a, ACCESS, NULL, 0, 2));
    next_handle = 8;
    assert(!NtCreateEvent(&b, ACCESS, NULL, NotificationEvent, TRUE));
    assert(!NtSignalAndWaitForSingleObject(a, b, FALSE, NULL));
    assert(!NtSignalAndWaitForSingleObject(a, b, FALSE, NULL));
    assert(!NtWaitForSingleObject(b, FALSE, &poll));
    assert(!NtWaitForSingleObject(a, FALSE, &poll));
    assert(!NtWaitForSingleObject(a, FALSE, &poll));
    assert(NtWaitForSingleObject(a, FALSE, &poll) == STATUS_TIMEOUT);
    assert(!NtReleaseSemaphore(a, 1, NULL));
    assert(!NtSignalAndWaitForSingleObject(b, a, FALSE, &poll));
    assert(NtWaitForSingleObject(a, FALSE, &poll) == STATUS_TIMEOUT);
    assert(transfers == initial);
    ps5_fast_sem_close(a);
    ps5_fast_sem_close(b);
    next_handle = saved;
}
static void test_handoff_fallback(void)
{
    const LARGE_INTEGER poll = {0}, delay = {-5000};
    const uintptr_t saved = next_handle;
    HANDLE a, b;

    /* These cases reach the server before making either local change. */
    for (unsigned int i = 0; i < 5; ++i) {
        next_handle = 4;
        assert(!NtCreateEvent(&a, ACCESS, NULL, SynchronizationEvent, FALSE));
        next_handle = 8;
        assert(!NtCreateEvent(&b, ACCESS, NULL, SynchronizationEvent, i != 0));
        struct ps5_fast_sem *first = ps5_fast_sem_slot(a);
        struct ps5_fast_sem *second = ps5_fast_sem_slot(b);
        unsigned int stripe = ps5_fast_sem_stripe(second);
        if (i == 2) first->linked = (ULONGLONG)1 << stripe;
        if (i == 3) ps5_fast_change_sleepers(stripe, 1);
        if (i == 4) reject_transfer = next_handle;
        NTSTATUS result = NtSignalAndWaitForSingleObject(a, b, i == 1 || i == 4, &delay);
        if (i == 3) ps5_fast_change_sleepers(stripe, -1);
        assert(!first->count && first->state == 2);
        if (i == 4) {
            assert(result == STATUS_INVALID_HANDLE && second->state == 1);
            assert(!NtWaitForSingleObject(b, FALSE, &poll));
            reject_transfer = 0;
        } else {
            assert(result == SERVER_PATH && server_budget == delay.QuadPart);
            assert(second->state == 2 && server_count == (i != 0));
        }
        ps5_fast_sem_close(a);
        ps5_fast_sem_close(b);
    }
    next_handle = 4;
    assert(!NtCreateSemaphore(&a, ACCESS, NULL, 1, 1));
    next_handle = 8;
    assert(!NtCreateEvent(&b, ACCESS, NULL, SynchronizationEvent, TRUE));
    next_handle = 4;
    reject_transfer = next_handle;
    assert(NtSignalAndWaitForSingleObject(a, b, FALSE, NULL) == STATUS_INVALID_HANDLE);
    assert(ps5_fast_sem_slot(a)->count == 1 && ps5_fast_sem_slot(b)->count == 1);
    reject_transfer = 0;
    ps5_fast_sem_close(a);
    ps5_fast_sem_close(b);
    assert(!NtCreateEvent(&a, ACCESS, NULL, SynchronizationEvent, TRUE));
    assert(NtSignalAndWaitForSingleObject(a, H(7), FALSE, &poll) == SERVER_PATH);
    assert(server_count == 1);
    ps5_fast_sem_close(a);
    next_handle = saved;
}

/* The isolated server models two resolved events and one mutex. Measure
 * it both with and without server_select's signal mask calls. Neither
 * variant includes request framing, IPC or scheduler transitions. */
static pthread_mutex_t pair_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned int pair_events[2];
static sigset_t pair_mask;

static NTSTATUS pair_server(HANDLE signal, HANDLE wait, unsigned int stride, BOOL masked)
{
    sigset_t previous;
    unsigned int s = ((uintptr_t)signal >> 2) - 1;
    unsigned int w = ((uintptr_t)wait >> 2) - 1;
    assert((!s && w == stride) || (!w && s == stride));
    s = !!s;
    w = !!w;
    if (masked) assert(!pthread_sigmask(SIG_BLOCK, &pair_mask, &previous));
    assert(!pthread_mutex_lock(&pair_lock));
    pair_events[s] = 1;
    assert(pair_events[w]);
    pair_events[w] = 0;
    assert(!pthread_mutex_unlock(&pair_lock));
    if (masked) assert(!pthread_sigmask(SIG_SETMASK, &previous, NULL));
    return STATUS_WAIT_0;
}

static void benchmark_handoff(unsigned int stride, BOOL masked)
{
    const unsigned int rounds = 600000;
    const LARGE_INTEGER poll = {0};
    HANDLE a, b;
    pthread_t worker;
    assert(!pthread_create(&worker, NULL, enter_threaded_mode, NULL));
    assert(!pthread_join(worker, NULL));
    next_handle = 4;
    assert(!NtCreateEvent(&a, ACCESS, NULL, SynchronizationEvent, FALSE));
    next_handle = 4 + 4 * stride;
    assert(!NtCreateEvent(&b, ACCESS, NULL, SynchronizationEvent, TRUE));
    unsigned int local = 0;
    LONGLONG start = monotonic_ticks();
    for (unsigned int i = 0; i < rounds; ++i) {
        NTSTATUS status = NtSignalAndWaitForSingleObject(a, b, FALSE, &poll);
        if (status == SERVER_PATH) {
            if (!i) pair_events[1] = server_count;
            status = pair_server(a, b, stride, masked);
        } else ++local;
        assert(status == STATUS_WAIT_0);
        HANDLE swap = a;
        a = b;
        b = swap;
    }
    LONGLONG elapsed = monotonic_ticks() - start;
    assert(local == 0 || local == rounds);
    if (local) assert(!ps5_fast_sem_slot(a)->count && ps5_fast_sem_slot(b)->count);
    else assert(!pair_events[0] && pair_events[1]);
    printf("handoff stride=%u %.3f ns/op local=%u masked=%d\n",
           stride, 100.0 * elapsed / rounds, local, masked);
    ps5_fast_sem_close(a);
    ps5_fast_sem_close(b);
}

#if !PC5_TRACE
static void test_park_samples(void)
{
    unsigned int *slot = ps5_park_slot(4);
    assert(slot && !*slot && !ps5_park_slot(0) && !ps5_park_slot(5));
    assert(ps5_park_slot(1024) && !ps5_park_slot(1028));
    unsigned int first = ps5_park_start(slot, PS5_ALERT);
    unsigned int a = *slot;
    assert(!first && (a & 7) == PS5_ALERT + 1);
    ps5_report_wait_stats();
    ps5_report_wait_stats();
    assert(a == *slot);
    PS5_TIME_WAIT(PS5_SINGLE, assert((*slot & 7) == PS5_SINGLE + 1));
    assert(*slot != a && (*slot & 7) == PS5_ALERT + 1);
    ps5_park_end(slot, first);
    assert(!(*slot & 7));
    *slot = ~7u;
    PS5_TIME_WAIT(PS5_SERVER, assert(*slot == PS5_SERVER + 1));
    assert(!*slot);
    test_thread.tid = 1028;
    int ran = 0;
    PS5_TIME_WAIT(PS5_MULTI, ++ran);
    assert(ran == 1 && !*slot);
    test_thread.tid = 4;
}
#endif

#include "test-native-sync.h"

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--bench-handoff")) {
        assert(!sigemptyset(&pair_mask));
        assert(!sigaddset(&pair_mask, SIGUSR1));
        for (int masked = 0; masked <= 1; ++masked) {
            benchmark_handoff(1, masked);
            benchmark_handoff(PS5_FSEM_LOCKS, masked);
        }
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--bench-slots")) {
        benchmark_slots();
        return 0;
    }
    LARGE_INTEGER poll = {0};
    OBJECT_ATTRIBUTES attr = {NULL, OBJ_PROTECT_CLOSE};
    HANDLE h, pair[2];
    ULONG previous;
    LONG state;
    unsigned int tag;
    struct ps5_fast_sem *slot = ps5_fast_sem_slot(H(4));

    assert(!NtCreateEvent(&h, ACCESS, NULL, NotificationEvent, TRUE));
    probe_transfer = 1;
    ps5_fast_sem_demote(h);
    assert(transfer_locked && transfers == 1 && server_count == 1);
    probe_transfer = 0;
    ps5_fast_sem_demote(h);
    assert(transfers == 1);
    ps5_fast_sem_close(h);

    for (tag = 0; tag < 4; tag++) {
        HANDLE alias = H(4 | tag);
        assert(!NtCreateEvent(&h, ACCESS, NULL, SynchronizationEvent, FALSE));
        assert(!NtSetEvent(alias, &state) && !state);
        assert(!NtWaitForSingleObject(h, FALSE, &poll));
        assert(NtWaitForSingleObject(alias, FALSE, &poll) == STATUS_TIMEOUT);
        assert(!NtSetEvent(h, NULL));
        assert(!NtResetEvent(alias, &state) && state == 1);
        assert(!NtSetEvent(alias, NULL));
        ps5_fast_sem_close(alias);
        assert(!slot->handle && !slot->state);
        shared = 0xabcd;
        server_clear_shared_sync_slot(alias);
        assert(!shared);

        assert(!NtCreateSemaphore(&h, ACCESS, NULL, 1, 3));
        assert(!NtReleaseSemaphore(alias, 0, &previous) && previous == 1);
        assert(NtReleaseSemaphore(alias, UINT32_MAX, &previous) == STATUS_SEMAPHORE_LIMIT_EXCEEDED);
        assert(!NtReleaseSemaphore(alias, 2, &previous) && previous == 1);
        assert(!NtWaitForSingleObject(alias, FALSE, &poll));
        ps5_fast_sem_demote(alias);
        assert(server_count == 2 && slot->state == 2);
        ps5_fast_sem_close(h);

        assert(!NtCreateEvent(&h, ACCESS, NULL, NotificationEvent, TRUE));
        ps5_fast_sem_demote(alias);
        assert(server_count == 1 && slot->state == 2);
        ps5_fast_sem_close(alias);
    }

    assert(!NtCreateEvent(&h, SYNCHRONIZE, NULL, NotificationEvent, TRUE));
    assert(!slot->state && server_count == 1);
    assert(!NtCreateSemaphore(&h, SEMAPHORE_MODIFY_STATE, NULL, 2, 3));
    assert(!slot->state && server_count == 2);
    assert(!NtCreateEvent(&h, ACCESS, &attr, NotificationEvent, TRUE));
    assert(!slot->state && server_count == 1);

    assert(!NtCreateEvent(&h, ACCESS, NULL, NotificationEvent, FALSE));
    pair[0] = H(5);
    next_handle = 8;
    assert(!NtCreateEvent(&h, ACCESS, NULL, NotificationEvent, TRUE));
    pair[1] = H(9);
    assert(NtWaitForMultipleObjects(2, pair, WaitAny, FALSE, &poll) == 1);
    assert(!NtResetEvent(h, NULL));
    assert(NtWaitForMultipleObjects(2, pair, WaitAny, FALSE, &poll) == STATUS_TIMEOUT);
    ps5_fast_sem_close(pair[0]);
    ps5_fast_sem_close(pair[1]);
#if PC5_TRACE
    assert(!ps5_wait_enabled);
    ps5_report_wait_stats();
    test_wait_samples();
    test_dense_wait_slice();
#else
    test_park_samples();
#endif
    test_alert_blocks();
    test_alerts();
    test_live_waiters();
    test_wait_registration();
#if PC5_TRACE
    assert(ps5_wait_stats[PS5_SINGLE][1].calls + ps5_wait_writers[1].calls[PS5_SINGLE]);
    assert(ps5_wait_stats[PS5_MULTI][1].calls + ps5_wait_writers[1].calls[PS5_MULTI]);
    for (unsigned i = 0; i < 256; ++i)
        PS5_TIME_WAIT(PS5_SERVER, (void)0);
    assert(ps5_wait_stats[PS5_SERVER][1].samples > 0);
    assert(ps5_wait_stats[PS5_SERVER][1].samples == ps5_wait_stats[PS5_SERVER][1].elapsed_us);
#endif
    test_repeated_set(NotificationEvent);
    test_repeated_set(SynchronizationEvent);
    test_local_query();
    test_ready_wait_clock();
    test_handoff_budget();
    test_rejected_handoff();
    test_slot_ownership();
    test_local_handoff();
    test_handoff_fallback();
    test_local_sets();
    test_wait_set_owners();
    test_native_sync();
    puts("Local event/semaphore queries, 64-object WaitAny/WaitAll and contended claims passed");
    puts("PS5 alert publication, TID bounds, thread alerts, event transfer, repeated sets, tagged reuse, access and semaphore bounds passed");
    return 0;
}
