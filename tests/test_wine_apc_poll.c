/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

typedef uint64_t client_ptr_t;
enum { TERMINATED = 1, REQ_select = 42, STATUS_TIMEOUT = 258 };
struct thread
{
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
            struct { unsigned request_size; } request_header;
            struct { unsigned reserve_handle; } queue_apc_request;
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
        assert(direct_user_apc(&info) == (mask ? NULL : &call));
        call.type = APC_NONE;
        assert(!direct_user_apc(&info));
        call.type = APC_USER;
        call.user.flags = 2;
        assert(!direct_user_apc(&info));
        call.user.flags = 0;
        info.data[0].ptr = (const char *)&call + 1;
        assert(!direct_user_apc(&info));
        info.data_count = 0;
        assert(!direct_user_apc(&info));
    }
    puts("User APC routing, flags, reserve handles, alignment and payload sizes passed");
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
