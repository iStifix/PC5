/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void *HANDLE;
typedef uintptr_t ULONG_PTR;
typedef int BOOL, BOOLEAN, EVENT_TYPE, WAIT_TYPE, NTSTATUS;
typedef int32_t LONG;
typedef int64_t LONGLONG;
typedef uint32_t ULONG, DWORD, ACCESS_MASK, data_size_t;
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
static uintptr_t shared;
static uintptr_t *shared_sync_slot(uintptr_t handle, int allocate)
{
    assert(!allocate);
    return (handle == 4) ? &shared : NULL;
}

#include "sync.inc"

#define H(x) ((HANDLE)(uintptr_t)(x))
#define ACCESS (SYNCHRONIZE | EVENT_MODIFY_STATE)
static uintptr_t next_handle = 4;
static unsigned int server_count, transfers;
static int probe_transfer, transfer_locked;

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

int main(void)
{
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
    puts("PS5 event transfer, tagged reuse, access and semaphore bounds passed");
    return 0;
}
