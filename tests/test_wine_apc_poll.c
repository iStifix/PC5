/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef uint64_t client_ptr_t;
enum { TERMINATED = 1, REQ_select = 42, STATUS_TIMEOUT = 258 };
struct thread
{
    struct process *process;
    unsigned is_system;
    client_ptr_t teb;
    int state, reply_fd, req_toread, reply_towrite, req_data, reply_data;
    int wait, context, suspended, system_apc, user_apc;
    unsigned int ps5_last_req, ps5_last_req_time, error;
};
static struct thread target, *current;
static pthread_mutex_t inprocess_server_mutex = PTHREAD_MUTEX_INITIALIZER;
static unsigned int inprocess_direct_ok = 1, debug_level, global_error, refs, watchdogs, depth;
#define DECLSPEC_EXPORT
static int is_thread_suspended(struct thread *t) { return t->suspended; }
static int list_empty(int *queue) { return !*queue; }
static unsigned int monotonic_counter(void) { return 100; }
static void start_wait_watchdog(void) { ++watchdogs; }
static void set_error(unsigned int value) { current->error = value; }

static struct thread *get_thread_from_id(unsigned int tid)
{
    if (tid != 17)
    {
        global_error = 99;
        return NULL;
    }
    ++refs;
    return &target;
}

static void release_object(struct thread *t)
{
    assert(t == &target && refs == 1);
    --refs;
}

static void ps5_mutex_server_begin(void) { assert(!depth && current == &target); ++depth; }
static void ps5_mutex_server_end(void) { assert(depth == 1 && !current); --depth; }
static void ps5_mutex_server_reconcile(void) { assert(!depth); }

enum apc_type { APC_NONE, APC_USER, APC_VIRTUAL_ALLOC };
enum { SERVER_USER_APC_SPECIAL = 1, SERVER_USER_APC_CALLBACK_DATA_CONTEXT = 2 };
union apc_call
{
    enum apc_type type;
    struct { enum apc_type type; unsigned flags; uintptr_t func, args[3]; } user;
};
struct __server_request_info
{
    unsigned data_count;
    struct
    {
        struct
        {
            struct { unsigned request_size, reply_size; } request_header;
            struct { unsigned handle, reserve_handle; } queue_apc_request;
        } req;
    } u;
    struct { unsigned size; const void *ptr; } data[1];
};

#include "poll.inc"

static void check_user_apc_routing(void)
{
    for (unsigned mask = 0; mask < 256; ++mask)
    {
        union apc_call call = { .user = { .type = mask & 1 ? APC_VIRTUAL_ALLOC : APC_USER,
                                         .flags = mask & 2 ? 1 : 0, .func = mask & 4 ? 0 : 5 } };
        struct __server_request_info info = {0};
        info.data_count = mask & 8 ? 2 : 1;
        info.u.req.request_header.request_size = sizeof(call) - !!(mask & 16);
        info.data[0].size = sizeof(call) + !!(mask & 32);
        info.data[0].ptr = mask & 64 ? NULL : &call;
        info.u.req.queue_apc_request.reserve_handle = !!(mask & 128);
        const union apc_call *expected = (mask & 127) ? NULL : &call;
        assert(direct_user_apc(&info) == expected);
        call.type = APC_NONE;
        assert(!direct_user_apc(&info));
        call.type = APC_USER;
        call.user.flags = SERVER_USER_APC_CALLBACK_DATA_CONTEXT;
        /* Type and flags now come from the assignments above. */
        assert(direct_user_apc(&info) == ((mask & 124) ? NULL : &call));
        call.user.flags |= SERVER_USER_APC_SPECIAL;
        assert(!direct_user_apc(&info));
        call.user.flags = 4;
        assert(!direct_user_apc(&info));
        call.user.flags = 0;
        info.u.req.request_header.reply_size = 1;
        assert(!direct_user_apc(&info));
        info.u.req.request_header.reply_size = 0;
        info.data[0].ptr = (const char *)&call + 1;
        assert(!direct_user_apc(&info));
        info.data_count = 0;
        assert(!direct_user_apc(&info));
    }
    puts("User APC routing, flags, reserve handles, alignment and payload sizes passed");
}

/* Exercise the real server's APC_USER branch with a single target, queue
 * entry and reserve. Dequeue explicitly after overwriting the request. */
typedef unsigned obj_handle_t;
enum { THREAD_SET_CONTEXT = 16, STATUS_INVALID_HANDLE = 101, STATUS_INVALID_PARAMETER_2,
       STATUS_ACCESS_DENIED, STATUS_NOT_SUPPORTED, STATUS_INVALID_PARAMETER, STATUS_UNSUCCESSFUL };
struct process { int id; };
struct object { unsigned refs; };
struct reserve { struct object obj; struct object *bound_obj; };
struct thread_apc {
    struct object obj;
    struct object *sync, *owner;
    struct thread *caller;
    struct reserve *reserve;
    union apc_call call, result;
    int executed;
};
struct queue_params { unsigned handle, reserve_handle; };
static struct reserve reservation;
static struct thread_apc *queued;
static const union apc_call *payload;
static unsigned thread_apc_ops, apc_reserve_ops, outstanding, thread_refs;
static struct object sync_obj;
static struct process process;

static struct thread_apc *alloc_object(unsigned *ops)
{
    struct thread_apc *apc = calloc(1, sizeof(*apc));
    assert(ops == &thread_apc_ops && apc);
    apc->obj.refs = 1;
    ++outstanding;
    return apc;
}

static struct object *get_handle_obj(struct process *owner, unsigned handle, unsigned access, unsigned *ops)
{
    assert(owner == &process && !access && ops == &apc_reserve_ops);
    if (handle != 4) {
        set_error(STATUS_INVALID_HANDLE);
        return NULL;
    }
    ++reservation.obj.refs;
    return &reservation.obj;
}

static struct thread *get_thread_from_handle(unsigned handle, unsigned access)
{
    assert(access == THREAD_SET_CONTEXT);
    if (handle != 8) {
        set_error(STATUS_ACCESS_DENIED);
        return NULL;
    }
    ++thread_refs;
    return &target;
}

static int queue_apc(struct process *owner, struct thread *thread, struct thread_apc *apc)
{
    assert(!owner && thread == &target && !queued && apc->call.type == APC_USER);
    if (target.state == TERMINATED) return 0;
    queued = apc;
    ++apc->obj.refs;
    return 1;
}

static void drop_reference(void *obj);
#define release_object drop_reference
#define grab_object(owner) assert(0)
#define create_internal_sync(manual, initial) (&sync_obj)
#define is_wow64_process(p) 0
#define get_req_data() payload
#define get_req_data_size() sizeof(*payload)
#define DECL_HANDLER(name) static void request_##name(const struct queue_params *req)
#include "user.inc"
#undef release_object

static void drop_reference(void *obj)
{
    if (obj == &target) {
        assert(thread_refs);
        --thread_refs;
    } else if (obj == &reservation) {
        assert(reservation.obj.refs);
        --reservation.obj.refs;
    } else {
        struct thread_apc *apc = obj;
        assert(apc->obj.refs);
        if (!--apc->obj.refs) {
            reserve_obj_unbind(apc->reserve);
            --outstanding;
            free(apc);
        }
    }
}

static unsigned submit(unsigned thread, unsigned reserve, unsigned flags)
{
    struct queue_params req = { thread, reserve };
    union apc_call call = {.user = {APC_USER, flags, 77, {11, 22, 33}}};
    struct __server_request_info info = {0};
    info.data_count = 1;
    info.data[0].size = info.u.req.request_header.request_size = sizeof(call);
    info.data[0].ptr = &call;
    info.u.req.queue_apc_request.reserve_handle = reserve;
    payload = direct_user_apc(&info);
    assert(payload == &call);
    current = &target;
    current->error = 0;
    request_queue_apc(&req);
    current = NULL;
    payload = NULL;
    call = (union apc_call){0};
    assert(!thread_refs);
    return target.error;
}

static void check_reserve(void)
{
    target = (struct thread){ .process = &process };
    assert(!submit(8, 4, SERVER_USER_APC_CALLBACK_DATA_CONTEXT));
    assert(queued && reservation.bound_obj == &queued->obj && reservation.obj.refs == 1);
    assert(submit(8, 4, 0) == STATUS_INVALID_PARAMETER_2);
    assert(outstanding == 1 && reservation.obj.refs == 1 && reservation.bound_obj == &queued->obj);
    assert(queued->call.user.func == 77 && queued->call.user.args[1] == 22);
    assert(queued->call.user.flags == SERVER_USER_APC_CALLBACK_DATA_CONTEXT);
    drop_reference(queued);
    queued = NULL;
    assert(!reservation.bound_obj && !reservation.obj.refs && !outstanding);
    assert(submit(8, 7, 0) == STATUS_INVALID_HANDLE);
    assert(submit(9, 4, 0) == STATUS_ACCESS_DENIED);
    target.is_system = 1;
    assert(submit(8, 4, 0) == STATUS_ACCESS_DENIED);
    target.is_system = 0;
    target.state = TERMINATED;
    assert(submit(8, 4, 0) == STATUS_UNSUCCESSFUL);
    assert(!queued && !outstanding && !reservation.bound_obj && !reservation.obj.refs);
    target.state = 0;
    assert(!submit(8, 4, 0) && reservation.bound_obj == &queued->obj);
    drop_reference(queued);
    queued = NULL;
    assert(!outstanding && !reservation.obj.refs && !reservation.bound_obj);
    puts("User APC payload ownership, reserve lifetime, rights and queue failures passed");
}

static void check_gates(void)
{
    for (unsigned mask = 0; mask < (1u << 15); ++mask)
    {
        target = (struct thread){ .teb = 33, .reply_fd = 1, .error = 7 };
        int *flags[] = { &target.wait, &target.context, &target.suspended, &target.system_apc,
                         &target.user_apc, &target.state, &target.req_toread, &target.reply_towrite,
                         &target.req_data, &target.reply_data };
        for (unsigned i = 0; i < 10; ++i) *flags[i] = !!(mask & (1u << i));
        target.reply_fd = !(mask & 1024);
        debug_level = !!(mask & 2048);
        inprocess_direct_ok = !(mask & 4096);
        global_error = 11;
        watchdogs = 0;
        int empty = pw_wineserver_try_empty_alert(mask & 8192 ? 4 : 17, mask & 16384 ? 34 : 33);
        assert(empty == !mask);
        assert(target.error == (empty ? STATUS_TIMEOUT : 7));
        assert(watchdogs == (unsigned)empty);
        assert(target.ps5_last_req == (empty ? REQ_select : 0));
        assert(target.ps5_last_req_time == (empty ? 100 : 0));
        assert(!current && !depth && !refs && global_error == 11);
    }
}

static void *poll_while_locked(void *unused)
{
    (void)unused;
    assert(!pw_wineserver_try_empty_alert(17, 33));
    return NULL;
}

int main(void)
{
    pthread_t worker;
    check_user_apc_routing();
    check_reserve();
    check_gates();
    target = (struct thread){ .teb = 33, .reply_fd = 1 };
    inprocess_direct_ok = 1;
    debug_level = 0;
    assert(!pw_wineserver_try_empty_alert(17, 0));
    current = &target;
    assert(!pw_wineserver_try_empty_alert(17, 33));
    assert(current == &target);
    current = NULL;
    assert(pw_wineserver_try_empty_alert(17, 33));
    assert(!pthread_mutex_lock(&inprocess_server_mutex));
    assert(!pthread_create(&worker, NULL, poll_while_locked, NULL));
    target.user_apc = 1;
    assert(!pthread_join(worker, NULL));
    assert(!pthread_mutex_unlock(&inprocess_server_mutex));
    assert(!pw_wineserver_try_empty_alert(17, 33) && target.user_apc == 1);
    target.system_apc = 1;
    target.user_apc = 0;
    assert(!pw_wineserver_try_empty_alert(17, 33) && target.system_apc == 1);
    target.system_apc = 0;
    assert(pw_wineserver_try_empty_alert(17, 33));
    assert(!current && !depth && !refs);
    puts("Empty APC poll passed 32768 state combinations, lock contention and pending APC preservation");
    return 0;
}
