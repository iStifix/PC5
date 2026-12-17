/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "request_ids.h"

#define DECLSPEC_EXPORT
#define __SERVER_MAX_DATA 5
enum { APC_NONE, APC_USER, APC_ASYNC_IO, APC_VIRTUAL_ALLOC, APC_VIRTUAL_ALLOC_EX,
       APC_VIRTUAL_FREE, APC_VIRTUAL_QUERY, APC_VIRTUAL_PROTECT, APC_VIRTUAL_FLUSH,
       APC_VIRTUAL_LOCK, APC_VIRTUAL_UNLOCK, APC_MAP_VIEW, APC_MAP_VIEW_EX, APC_UNMAP_VIEW,
       APC_CREATE_THREAD, APC_DUP_HANDLE };
enum { TERMINATED = 2, PROCESS_VM_OPERATION = 8, PROCESS_QUERY_LIMITED_INFORMATION = 4096,
       PROCESS_CREATE_THREAD = 2, PROCESS_DUP_HANDLE = 64 };
typedef uint64_t client_ptr_t;
typedef unsigned int data_size_t;
union apc_call {
    unsigned int type;
    struct { unsigned int type, flags; uint64_t func, args[3]; } user;
};
union apc_result { uint64_t words[5]; };
struct request_header { enum request req; data_size_t request_size, reply_size; };
typedef unsigned int obj_handle_t;
enum select_opcode { SELECT_NONE, SELECT_WAIT, SELECT_WAIT_ALL, SELECT_SIGNAL_AND_WAIT };
union select_op {
    enum select_opcode op;
    struct { enum select_opcode op; obj_handle_t handles[64]; int pad; } wait;
    uint64_t alignment;
};
struct select_request {
    struct request_header header;
    unsigned int size, prev_apc;
    client_ptr_t cookie;
};
struct select_reply { unsigned int error, size, signaled; };
union generic_request {
    struct request_header request_header;
    struct { struct request_header header; unsigned int handle, reserve_handle; } queue_apc_request;
    struct select_request select_request;
    uint64_t pad[8];
};
union generic_reply {
    struct select_reply select_reply;
    struct { uint32_t error, size, handle; int self; } queue_apc_reply;
    struct { unsigned int error; data_size_t reply_size; } reply_header;
    uint64_t pad[8];
};
struct __server_request_info {
    union { union generic_request req; union generic_reply reply; } u;
    unsigned int data_count;
    void *reply_data;
    struct { const void *ptr; data_size_t size; } data[__SERVER_MAX_DATA];
};
struct thread {
    client_ptr_t teb;
    unsigned state, reply_fd, req_toread, reply_towrite, error, exit_code, reply_size;
    void *req_data, *reply_data;
    int request_fd;
    union generic_request req;
    enum request ps5_last_req;
    uint64_t ps5_last_req_time;
};
static struct thread caller = {.teb = 22, .reply_fd = 1}, *current;
static int inprocess_direct_ok = 1, debug_level, inprocess_server_mutex;
static int locked, active, kill_mode, revoke, traces, reconciles, released;
static uint64_t monotonic_time;
static unsigned global_error = 73;
static unsigned int granted;
static uint64_t monotonic_counter(void) { return ++monotonic_time; }
static int ps5_is_self_process_handle(unsigned int handle, unsigned int access)
{
    assert(current == &caller && locked);
    return handle == 44 && access == granted;
}
static unsigned int payload_bytes;
static const void *expected;
static int borrow;
static void (*req_handlers[REQ_unsupported])(const union generic_request *, union generic_reply *);

static int pthread_mutex_trylock(int *mutex)
{
    (void)mutex;
    assert(!locked);
    locked = 1;
    if (revoke) inprocess_direct_ok = 0;
    return 0;
}
static void pthread_mutex_lock(int *mutex) { (void)mutex; abort(); }
static void pthread_mutex_unlock(int *mutex) { (void)mutex; assert(locked && !active); locked = 0; }
static void ps5_mutex_server_reconcile(void) { assert(locked); ++reconciles; }
static struct thread *get_thread_from_id(unsigned int tid) { return tid == 11 ? &caller : NULL; }
static void release_object(struct thread *thread) { assert(!thread->req_data || thread->req_toread); ++released; }
static void set_current_time(void) { ++monotonic_time; }
static void clear_error(void) { current->error = 0; }
static void trace_request(void) { ++traces; }
static void trace_reply(enum request req, union generic_reply *reply)
{
    assert(req == current->req.request_header.req && reply->reply_header.error == current->error);
    ++traces;
}
static void ps5_mutex_server_begin(void) { assert(!active); active = 1; }
static void ps5_mutex_server_end(void) { assert(!current && !caller.req_data); active = 0; }
static unsigned pipe_allocs, pipe_frees, pipe_deaths, pipe_calls;
static unsigned char pipe_bytes[64];
static size_t pipe_size, pipe_offset, pipe_ready;
static int header_sent, close_input, die_in_handler;

static void *allocate_input(size_t size)
{
    void *data = malloc(size);
    assert(data);
    ++pipe_allocs;
    return data;
}

static void release_input(void *data)
{
    if (data) ++pipe_frees;
    free(data);
}

#define free release_input
#include "cleanup.inc"

static void kill_thread(struct thread *thread, int violent)
{
    if (violent) assert(thread == &caller && thread->exit_code == 1);
    else ++pipe_deaths;
    clear_request_data(thread);
    current = NULL;
}

static int input_read(int fd, void *dst, size_t bytes)
{
    assert(fd == 19);
    if (!header_sent)
    {
        union generic_request header = {0};
        header.request_header.req = REQ_create_file;
        header.request_header.request_size = pipe_size;
        assert(bytes == sizeof(header));
        memcpy(dst, &header, bytes);
        header_sent = 1;
        return (int)bytes;
    }
    if (pipe_offset == pipe_ready)
    {
        if (close_input) return 0;
        errno = EAGAIN;
        return -1;
    }
    if (bytes > pipe_ready - pipe_offset) bytes = pipe_ready - pipe_offset;
    memcpy(dst, pipe_bytes + pipe_offset, bytes);
    pipe_offset += bytes;
    return (int)bytes;
}

static void call_req_handler(struct thread *thread)
{
    const void *view = thread->req_data;
    assert(!thread->req_toread);
    assert(pipe_size ? view && !memcmp(view, pipe_bytes, pipe_size) : !view);
    ++pipe_calls;
    if (die_in_handler)
    {
        unsigned released_before = pipe_frees;
        kill_thread(thread, 0);
        assert(pipe_frees == released_before && !thread->req_data);
        if (pipe_size) assert(!memcmp(view, pipe_bytes, pipe_size));
    }
}

#define get_unix_fd(fd) (fd)
#define fatal_protocol_error(...) abort()
#define malloc allocate_input
#define read input_read
#include "reader.inc"
#undef read
#undef malloc
#undef free
#undef fatal_protocol_error
#undef get_unix_fd

static void test_pipe_lifetime(void)
{
    for (unsigned cut = 0; cut <= sizeof(pipe_bytes); ++cut)
    {
        for (unsigned mode = 0; mode < 3; ++mode)
        {
            struct thread reader = {.request_fd = 19};
            unsigned calls_before = pipe_calls, deaths_before = pipe_deaths;
            header_sent = close_input = 0;
            pipe_offset = 0;
            pipe_ready = cut;
            pipe_size = sizeof(pipe_bytes);
            die_in_handler = mode == 2;
            for (unsigned i = 0; i < sizeof(pipe_bytes); ++i) pipe_bytes[i] = (unsigned char)(cut + i);
            read_request(&reader);
            if (cut < pipe_size)
            {
                assert(reader.req_toread == pipe_size - cut && reader.req_data);
                assert(pipe_frees + 1 == pipe_allocs && pipe_calls == calls_before);
                close_input = mode == 1;
                if (!close_input) pipe_ready = pipe_size;
                read_request(&reader);
            }
            assert(!reader.req_data && !reader.req_toread && pipe_allocs == pipe_frees);
            assert(pipe_calls == calls_before + !(mode == 1 && cut < pipe_size));
            assert(pipe_deaths == deaths_before + (mode == 2 || (mode == 1 && cut < pipe_size)));
            clear_request_data(&reader);
            assert(pipe_allocs == pipe_frees);
        }
    }
    struct thread empty = {.request_fd = 19};
    header_sent = close_input = die_in_handler = 0;
    pipe_size = pipe_ready = pipe_offset = 0;
    read_request(&empty);
    assert(!empty.req_data && !empty.req_toread && pipe_allocs == 195 && pipe_frees == pipe_allocs);
    puts("Pipe lifetime: 195 split reads, disconnects, handler exit, repeated cleanup and empty request passed");
}

static const union select_op *submitted_wait;
static unsigned int wait_calls;
static void thread_select_op(const struct select_request *req, struct select_reply *reply,
                             const union select_op *op, data_size_t size)
{
    assert(locked && active && current == &caller && !caller.req_data);
    assert(req == &current->req.select_request && size == req->size);
    assert(op == submitted_wait && req->cookie && !req->prev_apc);
    assert(op->op == SELECT_WAIT || op->op == SELECT_WAIT_ALL);
    unsigned n = (size - offsetof(union select_op, wait.handles)) / sizeof(obj_handle_t);
    assert(n && n <= 64 && op->wait.handles[n - 1] == 4 * n);
    ++wait_calls;
    reply->signaled = n == 1;
    current->error = n == 1 ? 0 : 0x103;
}

#include "request.inc"

static void handler(const union generic_request *req, union generic_reply *reply)
{
    assert(locked && active && current == &caller);
    assert(req == &caller.req && req->request_header.request_size == payload_bytes);
    assert(caller.ps5_last_req == req->request_header.req);
    assert(caller.ps5_last_req_time == monotonic_time);
    if (payload_bytes) {
        assert(!memcmp(caller.req_data, expected, payload_bytes));
        assert((caller.req_data == expected) == borrow);
    } else assert(!caller.req_data);
    for (unsigned int i = 0; i < 8; ++i) assert(!reply->pad[i]);
    reply->pad[3] = 99;
    current->error = 42;
    if (req->request_header.reply_size) {
        current->reply_data = malloc(4);
        assert(current->reply_data);
        memcpy(current->reply_data, "abc", 4);
        current->reply_size = 4;
    }
    if (kill_mode == 1) kill_thread(current, 0);
    else if (kill_mode == 2) current->reply_fd = 0;
}

static struct __server_request_info make_request(enum request req, const void *ptr, unsigned int size)
{
    struct __server_request_info info = {0};
    info.u.req.request_header.req = req;
    info.u.req.request_header.request_size = size;
    info.data_count = size != 0;
    info.data[0].size = size;
    info.data[0].ptr = ptr;
    expected = ptr;
    payload_bytes = size;
    borrow = 0;
    return info;
}

static void run(struct __server_request_info *info, int rc)
{
    struct __server_request_info before = *info;
    int result = pw_wineserver_call_direct(11, 22, info);
    assert(result == rc && !locked && !active && !current && !caller.req_data);
    if (rc == 1) assert(!memcmp(&before, info, sizeof(before)));
    if (!rc) assert(info->u.reply.reply_header.error == 42 && info->u.reply.pad[3] == 99);
}

static volatile unsigned checksum;
static void bench_handler(const union generic_request *req, union generic_reply *reply)
{
    reply->pad[3] = req->request_header.req;
    if (current->req_data) reply->pad[3] += *(const unsigned char *)current->req_data;
}

static void benchmark(unsigned mode)
{
    union apc_result result = {{5}};
    struct __server_request_info info = make_request(mode ? REQ_select : REQ_get_object_info,
                                                      &result, mode ? sizeof(result) : 0);
    if (mode == 2) {
        info.data_count = 2;
        info.data[0].size = 8;
        info.data[1].ptr = result.words + 1;
        info.data[1].size = sizeof(result) - 8;
    }
    union generic_request request = info.u.req;
    req_handlers[request.request_header.req] = bench_handler;
    const unsigned repeats = 6000000;
    clock_t start = clock();
    for (unsigned i = 0; i < repeats; ++i) {
        info.u.req = request;
        assert(!pw_wineserver_call_direct(11, 22, &info));
        checksum += (unsigned)info.u.reply.pad[3];
    }
    printf("%.3f\n", (clock() - start) * 1e9 / CLOCKS_PER_SEC / repeats);
}

static void test_wait_lists(void)
{
    union apc_result previous = {0};
    union select_op op = {0};
    submitted_wait = &op;
    for (unsigned n = 1; n <= 64; ++n)
    {
        op.wait.handles[n - 1] = 4 * n;
        for (unsigned all = 0; all < 2; ++all)
        {
            op.op = all ? SELECT_WAIT_ALL : SELECT_WAIT;
            unsigned bytes = offsetof(union select_op, wait.handles) + n * sizeof(obj_handle_t);
            struct __server_request_info info = make_request(REQ_select, &previous, sizeof(previous));
            info.u.req.select_request.cookie = 19;
            info.u.req.select_request.size = bytes;
            info.u.req.request_header.request_size += bytes;
            info.data_count = 2;
            info.data[1].ptr = &op;
            info.data[1].size = bytes;
            assert(direct_wait_op(&info) == &op);
            info.u.req.select_request.prev_apc = 4;
            assert(!direct_wait_op(&info));
            info.u.req.select_request.prev_apc = 0;
            info.u.req.select_request.cookie = 0;
            assert(!direct_wait_op(&info));
            info.u.req.select_request.cookie = 19;
            info.data_count = 3;
            assert(!direct_wait_op(&info));
            info.data_count = 2;
            info.data[1].ptr = (char *)&op + 1;
            assert(!direct_wait_op(&info));
            info.data[1].ptr = &op;
            info.data[1].size--;
            assert(!direct_wait_op(&info));
            info.data[1].size++;
            op.op = SELECT_SIGNAL_AND_WAIT;
            assert(!direct_wait_op(&info));
            op.op = all ? SELECT_WAIT_ALL : SELECT_WAIT;
            debug_level = 1;
            run(&info, 1);
            debug_level = 0;
            assert(pw_wineserver_call_direct(11, 22, &info) == 0);
            assert(info.u.reply.select_reply.signaled == (n == 1));
            assert(info.u.reply.reply_header.error == (n == 1 ? 0u : 0x103u));
            assert(!locked && !active && !current && !caller.req_data);
        }
    }
    assert(wait_calls == 128);
    submitted_wait = NULL;
    puts("Direct WaitAny/WaitAll, 1-64 objects, pending, tracing, previous APC and shape checks passed");
}

static void test_process_apcs(void)
{
    union apc_call call = {0};
    const unsigned int types[] = {
        APC_VIRTUAL_ALLOC, APC_VIRTUAL_ALLOC_EX, APC_VIRTUAL_FREE, APC_VIRTUAL_QUERY,
        APC_VIRTUAL_PROTECT, APC_VIRTUAL_FLUSH, APC_VIRTUAL_LOCK, APC_VIRTUAL_UNLOCK,
        APC_MAP_VIEW, APC_MAP_VIEW_EX, APC_UNMAP_VIEW, APC_CREATE_THREAD, APC_DUP_HANDLE
    };
    for (unsigned i = 0; i < sizeof(types) / sizeof(types[0]); ++i)
    {
        call.type = types[i];
        switch (call.type)
        {
        case APC_VIRTUAL_QUERY: granted = PROCESS_QUERY_LIMITED_INFORMATION; break;
        case APC_CREATE_THREAD: granted = PROCESS_CREATE_THREAD; break;
        case APC_DUP_HANDLE: granted = PROCESS_DUP_HANDLE; break;
        default: granted = PROCESS_VM_OPERATION; break;
        }
        struct __server_request_info info = make_request(REQ_queue_apc, &call, sizeof(call));
        info.u.req.queue_apc_request.handle = 45;
        run(&info, 1);
        info.u.req.queue_apc_request.handle = 44;
        unsigned int rights = granted;
        granted = 0;
        run(&info, 1);
        granted = rights;
        info.u.req.queue_apc_request.reserve_handle = 1;
        run(&info, 1);
        info.u.req.queue_apc_request.reserve_handle = 0;
        info.u.req.request_header.reply_size = 4;
        run(&info, 1);
        info.u.req.request_header.reply_size = 0;
        info.data[0].size--;
        run(&info, 1);
        info.data[0].size++;
        info.data[0].ptr = (char *)&call + 1;
        run(&info, 1);
        info.data[0].ptr = &call;
        debug_level = 1;
        run(&info, 1);
        debug_level = 0;
        caller.state = TERMINATED;
        run(&info, 1);
        caller.state = 0;
        assert(pw_wineserver_call_direct(11, 21, &info) == 1);
        assert(pw_wineserver_call_direct(11, 22, &info) == 0);
        assert(!locked && !active && !current && !caller.req_data);
        assert(info.u.reply.queue_apc_reply.self == 1 && !info.u.reply.queue_apc_reply.handle);
        assert(!info.u.reply.reply_header.error && !info.u.reply.reply_header.reply_size);
        assert(caller.ps5_last_req == REQ_queue_apc && caller.ps5_last_req_time == monotonic_time);
        assert(call.type == types[i]);
    }
    call.type = APC_ASYNC_IO;
    struct __server_request_info info = make_request(REQ_queue_apc, &call, sizeof(call));
    info.u.req.queue_apc_request.handle = 44;
    run(&info, 1);
    puts("13 local process APC types, permissions, TEB, lifecycle, shape and untouched fallback passed");
}

int main(int argc, char **argv)
{
    if (argc == 2) { benchmark((unsigned)atoi(argv[1])); return 0; }
    for (unsigned i = 0; i < REQ_unsupported; ++i) req_handlers[i] = handler;
    struct __server_request_info info = make_request(REQ_get_image_view_info, NULL, 0);
    debug_level = 1;
    run(&info, 0);
    assert(traces == 2 && reconciles == 1 && released == 1);
    debug_level = 0;
    test_process_apcs();
    test_wait_lists();
    assert(global_error == 73);
    union apc_result result = {{17,18,19}};
    info = make_request(REQ_select, &result, sizeof(result));
#ifndef BASELINE
    borrow = 1;
#endif
    char output[4] = {0};
    info.u.req.request_header.reply_size = sizeof(output);
    info.reply_data = output;
    run(&info, 0);
    assert(!memcmp(output, "abc", 4) && !caller.reply_data && result.words[0] == 17);

    _Alignas(16) unsigned char data[4097] = {3, 4, 5};
    info = make_request(REQ_create_file, data, 4096);
    run(&info, 0);
    info = make_request(REQ_create_event, data, 4096);
    info.data_count = 2;
    info.data[0].size = 13;
    info.data[1].ptr = data + 13;
    info.data[1].size = 4096 - 13;
    run(&info, 0);
    info = make_request(REQ_select, data + 1, sizeof(result));
    run(&info, 0);
    info = make_request(REQ_select, &result, sizeof(result));
    info.u.req.select_request.size = 8;
    run(&info, 0);

    union apc_call apc = {.user = {APC_USER, 0, 77, {1, 2, 3}}};
    info = make_request(REQ_queue_apc, &apc, sizeof(apc));
    borrow = 1;
    run(&info, 0);
    info = make_request(REQ_queue_apc, &apc, sizeof(apc));
    apc.user.flags = 1;
    run(&info, 1);
    apc.user.flags = 0;
    info.u.req.queue_apc_request.reserve_handle = 1;
    run(&info, 1);

    info = make_request(REQ_unsupported, NULL, 0);
    run(&info, 1);
    info = make_request(REQ_create_file, data, 4097);
    run(&info, 1);
    info = make_request(REQ_select, &result, sizeof(result));
    info.data[0].size--;
    run(&info, 1);
    info.data[0].size += 2;
    run(&info, 1);
    info.data_count = 0;
    run(&info, 1);
#ifndef BASELINE
    info.data_count = __SERVER_MAX_DATA + 1;
    run(&info, 1);
    info = make_request(REQ_select, NULL, sizeof(result));
    run(&info, 1);
#endif
    info = make_request(REQ_close_handle, NULL, 0);
    assert(pw_wineserver_call_direct(22, 22, &info) == 1);
    assert(pw_wineserver_call_direct(11, 23, &info) == 1);
    caller.req_toread = 1;
    run(&info, 1);
    caller.req_toread = 0;
    caller.reply_towrite = 1;
    run(&info, 1);
    caller.reply_towrite = 0;
    caller.state = TERMINATED;
    run(&info, 1);
    caller.state = 0;
    revoke = 1;
    run(&info, 1);
    revoke = 0;
    run(&info, 1);
    inprocess_direct_ok = 1;
    test_pipe_lifetime();
    kill_mode = 1;
    run(&info, 2);
    info = make_request(REQ_create_file, data, 4096);
    run(&info, 2);
    info = make_request(REQ_select, &result, sizeof(result));
    borrow = 1;
    run(&info, 2);
    assert(result.words[0] == 17 && pipe_frees == pipe_allocs);
    kill_mode = 2;
    info = make_request(REQ_select, &result, sizeof(result));
#ifndef BASELINE
    borrow = 1;
#endif
    run(&info, 2);
    puts("Wine direct requests: scalar, APC, payload lifetime, fallback, reply and death passed");
    return 0;
}
