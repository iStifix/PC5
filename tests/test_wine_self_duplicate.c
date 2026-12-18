/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef void *HANDLE;
typedef uintptr_t ULONG_PTR;
typedef uint32_t ULONG, ACCESS_MASK;
typedef uint64_t ULONGLONG;
typedef int BOOL, NTSTATUS, LONG;
#define __PROSPERO__ 1
#define WINAPI
#define H(value) ((HANDLE)(uintptr_t)(value))
#define NtCurrentProcess() H(-1)
#define wine_server_obj_handle(h) ((uintptr_t)(h))
#define wine_server_ptr_handle(h) H(h)
#define SELF H(16)
#define DENIED H(20)
#define REMOTE H(24)
#define INVALID H(28)
#define OBJECT H(4)
enum { FALSE, TRUE, PROCESS_DUP_HANDLE = 0x40, DUPLICATE_CLOSE_SOURCE = 1, APC_DUP_HANDLE, SET_EVENT };
enum { STATUS_SUCCESS, STATUS_NOT_SAME_OBJECT, STATUS_ACCESS_DENIED, STATUS_INVALID_HANDLE, TRANSFER_ERROR };
enum operation { compare_objects, get_object_info, event_op, release_semaphore, dup_handle, close_handle };
struct request {
    enum operation operation;
    uintptr_t first, second, handle, src_process, src_handle, dst_process;
    unsigned access, attributes, options, op, count;
};

union apc_call {
    int type;
    struct { int type; uintptr_t src_handle, dst_process; unsigned access, attributes, options; } dup_handle;
};
union apc_result {
    int type;
    struct { int type, status; uintptr_t handle; } dup_handle;
};

#define SERVER_START_REQ(op) do { struct request request = {.operation = op}; \
    struct request *req = &request, *reply = req; (void)reply; do
#define SERVER_END_REQ while (0); } while (0)
static pthread_mutex_t fd_cache_mutex = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local int locked;
static void server_enter_uninterrupted_section(pthread_mutex_t *lock, sigset_t *set)
{
    (void)set;
    assert(lock == &fd_cache_mutex && !locked);
    assert(!pthread_mutex_lock(lock));
    locked = 1;
}

static void server_leave_uninterrupted_section(pthread_mutex_t *lock, sigset_t *set)
{
    (void)set;
    assert(locked && lock == &fd_cache_mutex);
    locked = 0;
    assert(!pthread_mutex_unlock(lock));
}

static void write_gather_flush(void) { assert(!locked); }
static void server_clear_fast_mutex_hints(void) {}
static int remove_fd_from_cache(HANDLE h) { assert(locked && h == OBJECT); return -1; }
static void close_inproc_sync(HANDLE h) { assert(locked && h == OBJECT); }
static void server_clear_shared_mutex_slot(HANDLE h);
static int wine_server_call(struct request *req);
#define server_call_unlocked wine_server_call
static unsigned server_queue_process_apc(HANDLE process, const union apc_call *call, union apc_result *result);
static NTSTATUS NtClose(HANDLE h);

#include "duplicate.inc"

static struct {
    unsigned compares, info, transfers, duplicates, apcs, closes, invalidations;
    unsigned server_count, alias_count;
    int info_error, transfer_error;
} state;

static void server_clear_shared_mutex_slot(HANDLE h)
{
    assert(locked && h == OBJECT);
    ++state.invalidations;
    ps5_fast_sem_close(h);
}

static NTSTATUS NtClose(HANDLE h)
{
    assert(!locked && h == OBJECT);
    ++state.closes;
    ps5_fast_sem_close(h);
    return STATUS_SUCCESS;
}

static int wine_server_call(struct request *req)
{
    assert(locked);
    switch (req->operation)
    {
    case compare_objects:
        ++state.compares;
        assert(H(req->second) == NtCurrentProcess());
        if (H(req->first) == INVALID) return STATUS_INVALID_HANDLE;
        return H(req->first) == REMOTE ? STATUS_NOT_SAME_OBJECT : STATUS_SUCCESS;
    case get_object_info:
        ++state.info;
        assert(H(req->handle) == SELF || H(req->handle) == DENIED);
        req->access = H(req->handle) == SELF ? PROCESS_DUP_HANDLE : 0;
        return state.info_error;
    case event_op:
    case release_semaphore:
        assert(H(req->handle) == OBJECT);
        assert(pthread_mutex_trylock(ps5_fast_sem_lock(ps5_fast_sem_slot(OBJECT))) == EBUSY);
        ++state.transfers;
        if (state.transfer_error) return state.transfer_error;
        if (req->operation == event_op)
        {
            assert(req->op == SET_EVENT);
            state.server_count = 1;
        }
        else state.server_count += req->count;
        return STATUS_SUCCESS;
    case dup_handle:
        ++state.duplicates;
        assert((req->src_handle & ~(uintptr_t)3) == (uintptr_t)OBJECT);
        assert(H(req->dst_process) == NtCurrentProcess());
        assert(req->access == 0x81 && req->attributes == 2);
        if (H(req->src_process) == DENIED) return STATUS_ACCESS_DENIED;
        if (H(req->src_process) == INVALID) return STATUS_INVALID_HANDLE;
        state.alias_count = H(req->src_process) == REMOTE ? 9 : state.server_count;
        if (req->options & DUPLICATE_CLOSE_SOURCE)
        {
            ++state.closes;
            req->handle = req->src_handle; /* same-number access rewrite */
        }
        else req->handle = 32 + state.duplicates * 4;
        return STATUS_SUCCESS;
    case close_handle:
        assert(H(req->handle) == OBJECT);
        ++state.closes;
        return STATUS_SUCCESS;
    }
    assert(0);
}

static unsigned server_queue_process_apc(HANDLE process, const union apc_call *call, union apc_result *result)
{
    BOOL self = process == SELF;
    ++state.apcs;
    assert(!locked && call->type == APC_DUP_HANDLE);
    assert(call->dup_handle.options == DUPLICATE_CLOSE_SOURCE);
    if (process == DENIED) return STATUS_ACCESS_DENIED;
    if (process == REMOTE)
    {
        result->dup_handle.status = STATUS_SUCCESS;
        result->dup_handle.handle = 36;
        return STATUS_SUCCESS;
    }
    assert(self);
    switch (call->type)
    {
#include "duplicate_apc.inc"
    default:
        assert(0);
    }
    return STATUS_SUCCESS;
}

static void prepare(int kind, int count)
{
    struct ps5_fast_sem *slot = ps5_fast_sem_slot(OBJECT);
    ps5_fast_sem_close(OBJECT);
    memset(&state, 0, sizeof(state));
    slot->handle = OBJECT;
    slot->state = 1;
    slot->kind = kind;
    slot->count = count;
    slot->max = kind ? 1 : 8;
    ps5_publish_slot(slot);
}

static NTSTATUS duplicate(HANDLE process, HANDLE h, HANDLE *out, ULONG options)
{
    return NtDuplicateObject(process, h, NtCurrentProcess(), out, 0x81, 2, options);
}

static void *duplicate_thread(void *out)
{
    assert(!duplicate(SELF, OBJECT, out, 0));
    return NULL;
}

int main(void)
{
    HANDLE out, other;
    pthread_t worker;
    (void)ps5_link_users;
    assert(!pthread_once(&ps5_fast_sem_once, ps5_fast_sem_init_all));
    for (int kind = 0; kind <= 2; ++kind)
    {
        unsigned count = kind ? 1 : 2;
        prepare(kind, count);
        assert(!duplicate(SELF, H(7), &out, 0));
        assert(out == H(36) && state.alias_count == count);
        assert(!ps5_slot_matches(OBJECT, FALSE));
        assert(!duplicate(SELF, OBJECT, &out, 0));
        assert(state.transfers == 1 && state.duplicates == 2 && state.alias_count == count);
        assert(state.compares == 1 && state.info == 1);
        assert(duplicate(DENIED, OBJECT, &out, 0) == STATUS_ACCESS_DENIED && !out);
        assert(duplicate(INVALID, OBJECT, &out, 0) == STATUS_INVALID_HANDLE && !out);
        assert(state.compares == 1 && state.info == 1 && state.duplicates == 4);
    }

    prepare(0, 2);
    assert(!duplicate(REMOTE, OBJECT, &out, 0));
    assert(state.alias_count == 9 && state.duplicates == 1 && !state.info && !state.apcs);
    assert(!duplicate(REMOTE, OBJECT, &out, DUPLICATE_CLOSE_SOURCE));
    assert(state.apcs == 1 && !state.invalidations && !state.transfers && ps5_slot_matches(OBJECT, FALSE));

    prepare(0, 2);
    assert(duplicate(INVALID, OBJECT, &out, 0) == STATUS_INVALID_HANDLE && !out);
    assert(duplicate(DENIED, OBJECT, &out, 0) == STATUS_ACCESS_DENIED && !out);
    assert(duplicate(DENIED, OBJECT, &out, DUPLICATE_CLOSE_SOURCE) == STATUS_ACCESS_DENIED && !out);
    state.info_error = STATUS_INVALID_HANDLE;
    assert(duplicate(SELF, OBJECT, &out, 0) == STATUS_INVALID_HANDLE && !out);
    assert(!state.duplicates && !state.transfers && !state.closes && ps5_slot_matches(OBJECT, FALSE));

    prepare(0, 2);
    state.transfer_error = TRANSFER_ERROR;
    assert(duplicate(SELF, OBJECT, &out, 0) == TRANSFER_ERROR && !out);
    assert(!state.duplicates && !state.closes && ps5_slot_matches(OBJECT, FALSE));
    assert(duplicate(SELF, OBJECT, &out, DUPLICATE_CLOSE_SOURCE) == TRANSFER_ERROR && !out);
    assert(!state.duplicates && state.closes == 1 && state.invalidations == 1 && !locked);

    prepare(2, 1);
    assert(!duplicate(SELF, OBJECT, &out, DUPLICATE_CLOSE_SOURCE));
    assert(out == OBJECT && state.alias_count == 1 && !ps5_slot_matches(OBJECT, TRUE));
    assert(state.apcs == 1 && state.duplicates == 1 && state.transfers == 1 && state.closes == 1);
    prepare(1, 0);
    assert(!duplicate(SELF, OBJECT, NULL, DUPLICATE_CLOSE_SOURCE));
    assert(!state.transfers && state.closes == 1 && state.duplicates == 1);

    prepare(0, 2);
    assert(!pthread_create(&worker, NULL, duplicate_thread, &other));
    assert(!duplicate(NtCurrentProcess(), OBJECT, &out, 0));
    assert(!pthread_join(worker, NULL));
    assert(out != other && state.transfers == 1 && state.duplicates == 2);
    /* The pseudo-handle path can win and transfer before the real handle. */
    assert(state.compares <= 1 && state.info == state.compares && state.alias_count == 2);
    puts("Wine self duplication: event, semaphore, rights, remote, close, reuse, concurrency passed");
    return 0;
}
