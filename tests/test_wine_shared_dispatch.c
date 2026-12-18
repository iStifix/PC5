/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include "wine/ps5_sync_backend.h"

#define WINE_INPROCESS_SERVER 1
#define STATUS_SUCCESS 0
#define STATUS_NOT_IMPLEMENTED 0xc0000002u
#define SYNCHRONIZE 0x100000
#define SEMAPHORE_QUERY_STATE 1
#define EVENT_QUERY_STATE 1
#define EVENT_MODIFY_STATE 2
#define SEMAPHORE_MODIFY_STATE 2
#define NotificationEvent 0
#define SynchronizationEvent 1
#define TRUE 1
#define FALSE 0
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_FAILED ((void *)-1)
typedef unsigned int HANDLE, obj_handle_t;
typedef int BOOL;
typedef int64_t timeout_t;
typedef struct { int64_t QuadPart; } LARGE_INTEGER;
typedef struct { int EventType, EventState; } EVENT_BASIC_INFORMATION;
typedef struct { int CurrentCount, MaximumCount; } SEMAPHORE_BASIC_INFORMATION;

static struct thread_data { unsigned int tid; } caller = { 23 };
static struct pw_sync_word objects[2], *selected;
static unsigned int rights, lookups, probes, depth;
static int ready = 1, lookup_status;
static uint64_t ticks;
static int signal_on_spin;
static int fd_cache_mutex;

static int lookup(uint32_t version, uint32_t tid, uint64_t teb, uint32_t handle,
                  struct pw_sync_word **word, uint32_t *access)
{
    assert(depth == 1 && version == PW_SYNC_BACKEND_VERSION && handle == 4);
    assert(tid == caller.tid && teb == 123);
    ++lookups;
    *access = rights;
    *word = selected;
    return lookup_status;
}

static const struct pw_sync_backend api = {1, sizeof(api), sizeof(*selected), sizeof(void *), &ready, lookup};
static const struct pw_sync_backend *shared_sync_backend = &api;
#define get_thread_data() (&caller)
#define wine_server_obj_handle(h) (h)
#define inprocess_teb() 123
#define anon_mmap_alloc(size, prot) MAP_FAILED
#define sigset_t int
#define server_enter_uninterrupted_section(lock, mask) \
    do { assert((lock) == &fd_cache_mutex && depth == 0); *(mask) = ++depth; } while (0)
#define server_leave_uninterrupted_section(lock, mask) \
    do { assert((lock) == &fd_cache_mutex && *(mask) == 1); --depth; } while (0)

static unsigned int server_try_fast_mutex(HANDLE h, int release, const LARGE_INTEGER *limit, int *old)
{
    assert(h && !release && !old && !depth);
    (void)limit;
    ++probes;
    return STATUS_NOT_IMPLEMENTED;
}

static uint64_t ps5_now_us(void)
{
    if (signal_on_spin && !ticks)
        __atomic_store_n(&selected->word, 1, __ATOMIC_RELEASE);
    return ++ticks;
}

#include "dispatch.inc"

static void publish(int index, unsigned int kind, unsigned int count, unsigned int access)
{
    server_clear_shared_sync_slot(4);
    selected = &objects[index];
    pw_sync_word_init(selected, kind, count, kind == PW_SYNC_SEMAPHORE ? 7 : 1);
    __atomic_store_n(&selected->word, count, __ATOMIC_RELEASE);
    rights = access;
    lookup_status = PW_SYNC_LOOKUP_READY;
}

int main(void)
{
    EVENT_BASIC_INFORMATION event = { 5, 6 };
    SEMAPHORE_BASIC_INFORMATION sem = { 8, 9 };
    LARGE_INTEGER poll = {0}, relative = {-100}, rest = {0};
    const LARGE_INTEGER *limit = &poll;
    unsigned int old = 99, known;
    const unsigned int all = SYNCHRONIZE | EVENT_MODIFY_STATE | EVENT_QUERY_STATE;

    publish(0, PW_SYNC_AUTO_EVENT, 0, all);
    assert(!server_query_shared_sync(4, FALSE, &event));
    assert(lookups == 0 && event.EventType == 5 && event.EventState == 6);
    assert(server_wait_shared_object(4, &limit, &rest) == STATUS_NOT_IMPLEMENTED);
    assert(lookups == 1 && !probes && !ticks && !depth);
    assert(server_modify_shared_sync(4, PW_SYNC_SET, 0, &old) == STATUS_SUCCESS && !old);
    assert(server_query_shared_sync(4, FALSE, &event));
    assert(event.EventType == SynchronizationEvent && event.EventState == 1);
    assert(!server_query_shared_sync(4, TRUE, &sem) && sem.CurrentCount == 8);
    assert(server_wait_shared_object(4, &limit, &rest) == STATUS_SUCCESS && !selected->word);
    assert(lookups == 1 && !probes);
    limit = &relative;
    signal_on_spin = 1;
    assert(server_wait_shared_object(4, &limit, &rest) == STATUS_SUCCESS && !selected->word);
    signal_on_spin = 0;
    assert(server_wait_shared_object(4, &limit, &rest) == STATUS_NOT_IMPLEMENTED);
    assert(limit == &rest && !rest.QuadPart && !probes);
    limit = &poll;
    selected->word = PW_SYNC_WORD_SLOW | 1;
    assert(!server_query_shared_sync(4, FALSE, &event));
    assert(server_wait_shared_object(4, &limit, &rest) == STATUS_NOT_IMPLEMENTED && !probes);
    selected->word = 2;
    assert(!server_query_shared_sync(4, FALSE, &event));
    server_clear_shared_sync_slot(7);
    assert(!server_query_shared_sync(4, FALSE, &event));

    publish(1, PW_SYNC_MANUAL_EVENT, 1, SYNCHRONIZE);
    assert(server_wait_shared_object(4, &limit, &rest) == STATUS_SUCCESS && selected->word == 1);
    assert(!server_query_shared_sync(4, FALSE, &event));
    assert(server_modify_shared_sync(4, PW_SYNC_RESET, 0, &old) == STATUS_NOT_IMPLEMENTED);
    assert(selected->word == 1 && old == 0);
    publish(0, PW_SYNC_MANUAL_EVENT, 1, EVENT_QUERY_STATE);
    assert(server_wait_shared_object(4, &limit, &rest) == STATUS_NOT_IMPLEMENTED && !probes);
    assert(server_query_shared_sync(4, FALSE, &event));
    assert(event.EventType == NotificationEvent && event.EventState == 1);
    assert(!server_query_shared_sync(5, FALSE, &event));
    ready = 0;
    assert(!server_query_shared_sync(4, FALSE, &event));
    ready = 1;
    caller.tid = 0;
    assert(!server_query_shared_sync(4, FALSE, &event));
    caller.tid = 23;

    publish(1, PW_SYNC_SEMAPHORE, 2, all);
    assert(server_modify_shared_sync(4, PW_SYNC_RELEASE, 3, &old) == STATUS_SUCCESS && old == 2);
    assert(server_query_shared_sync(4, TRUE, &sem));
    assert(sem.CurrentCount == 5 && sem.MaximumCount == 7 && selected->word == 5);
    assert(server_wait_shared_object(4, &limit, &rest) == STATUS_SUCCESS && selected->word == 4);
    assert(!server_query_shared_sync(4, FALSE, &event));
    assert(server_modify_shared_sync(4, PW_SYNC_RELEASE, 4, &old) == STATUS_NOT_IMPLEMENTED);
    assert(old == 2 && selected->word == 4);
    known = lookups;
    server_clear_shared_sync_slot(4);
    lookup_status = PW_SYNC_LOOKUP_RETRY;
    assert(server_wait_shared_object(4, &limit, &rest) == STATUS_NOT_IMPLEMENTED);
    lookup_status = PW_SYNC_LOOKUP_NEGATIVE;
    assert(server_wait_shared_object(4, &limit, &rest) == STATUS_NOT_IMPLEMENTED);
    assert(server_wait_shared_object(4, &limit, &rest) == STATUS_NOT_IMPLEMENTED);
    assert(probes == 3 && lookups == known + 2 && !depth);
    printf("shared cell dispatch, permissions, reuse, spin and fallback OK (trace %d)\n", PC5_TRACE);
    return 0;
}
