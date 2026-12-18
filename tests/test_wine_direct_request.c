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
#include "list.inc"

#define DECLSPEC_EXPORT
#define __SERVER_MAX_DATA 5
#define SERVER_USER_APC_CALLBACK_DATA_CONTEXT 0x02
enum { SECTION_QUERY = 1 };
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
    unsigned int size, prev_apc, flags;
    int64_t timeout;
    client_ptr_t cookie;
};
struct select_reply { unsigned int error, size, signaled, apc_handle; };
struct port_request {
    struct request_header header;
    unsigned int handle, reserve_handle, alertable, status;
    uint64_t ckey, cvalue, information;
};
struct port_reply {
    unsigned int error, size, wait_handle, status;
    uint64_t ckey, cvalue, information;
    union apc_result result;
};
union generic_request {
    struct port_request port;
    struct request_header request_header;
    struct { struct request_header header; unsigned int handle, reserve_handle; } queue_apc_request;
    struct { struct request_header header; unsigned int handle, access; } get_mapping_info_request;
    struct select_request select_request;
    uint64_t pad[8];
};
union generic_reply {
    struct port_reply port;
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
    struct context *context;
    struct list user_apc;
    struct completion_wait *completion_wait;
    client_ptr_t suspend_cookie;
    struct process *process;
    int request_fd;
    union generic_request req;
    enum request ps5_last_req;
    uint64_t ps5_last_req_time;
};
static struct process { int debug_obj; } process;
static struct thread caller = {.teb = 22, .reply_fd = 1, .process = &process}, *current;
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
enum { STATUS_USER_APC = 0xc0, STATUS_KERNEL_APC = 0x100, SYNCHRONIZE = 1,
       CTX_NATIVE = 0, CTX_WOW = 1 };
struct context_data { unsigned flags; unsigned regs[7]; };
struct context { struct context_data regs[2]; };
struct thread_apc { union apc_call call; unsigned executed, sync; union apc_result result; };
static struct thread_apc queued;
static unsigned outcome, dequeues, signaled, released_apcs, reply_allocs, fail_handle;
static const unsigned system_flags = 1;
#define min(x,y) ((x) < (y) ? (x) : (y))
static unsigned get_error(void) { return current->error; }
static unsigned get_reply_max_size(void) { return current->req.request_header.reply_size; }
static void *set_reply_data_size(unsigned size)
{
    assert(!current->reply_data && size <= get_reply_max_size());
    ++reply_allocs;
    current->reply_size = size;
    current->reply_data = malloc(size);
    assert(current->reply_data);
    return current->reply_data;
}
static void set_reply_data(const void *p, unsigned size)
{
    memcpy(set_reply_data_size(size), p, size);
}
static int select_on(const union select_op *op, data_size_t size, client_ptr_t cookie,
                     unsigned flags, int64_t timeout)
{
    (void)flags;
    (void)timeout;
    assert(locked && active && current == &caller && !caller.req_data);
    assert(op == submitted_wait && cookie && !current->req.select_request.prev_apc);
    assert(op->op == SELECT_WAIT || op->op == SELECT_WAIT_ALL);
    unsigned n = (size - offsetof(union select_op, wait.handles)) / sizeof(obj_handle_t);
    assert(n && n <= 64 && op->wait.handles[n - 1] == 4 * n);
    ++wait_calls;
    current->error = outcome ? outcome : (n == 1 ? 0 : 0x103);
    return n == 1;
}
static struct thread_apc *thread_dequeue_apc(struct thread *thread, int system)
{
    assert(thread == current && system == (outcome == STATUS_KERNEL_APC));
    ++dequeues;
    return &queued;
}
static unsigned alloc_handle(struct process *process, struct thread_apc *apc, unsigned rights, unsigned attr)
{
    assert(process == current->process && apc == &queued && rights == SYNCHRONIZE && !attr);
    if (!fail_handle) return 77;
    current->error = 0xc0000017u;
    return 0;
}
static void signal_sync(unsigned sync) { assert(sync == 31); ++signaled; }
static void set_thread_context(struct thread *thread, struct context_data *ctx, unsigned flags)
{
    assert(thread == current && ctx == &current->context->regs[0] && flags);
}
static void release_selected(void *obj)
{
    if (obj == &queued) {
        ++released_apcs;
        memset(&queued.call, 0xee, sizeof(queued.call));
    } else assert(obj == current->context);
}
#define release_object release_selected
#include "completion.inc"
#undef release_object
#undef min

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

/* Compile the real IOCP handlers. The harness owns two handles and
 * simulates the point at which a waiting thread receives its packet. */
typedef uint64_t apc_param_t;
struct object { int id; };
struct reserve { int id; };
enum { IO_COMPLETION_MODIFY_STATE = 2, STATUS_PENDING = 0x103, STATUS_INVALID_HANDLE = 6 };
static struct completion *get_completion_obj(struct process *, unsigned, unsigned);
static struct completion_wait *create_completion_wait(struct thread *);
static struct reserve *get_completion_reserve_obj(struct process *, unsigned, unsigned);
static void cleanup_thread_completion(struct thread *);
static void wake_up(struct object *, int);
static void release_port_reference(void *);
static unsigned port_signals, port_resets, port_wakes, port_calls, result_closes;
static int result_valid;
static unsigned thread_apc_ops;
static void set_error(unsigned status) { current->error = status; }
static struct thread_apc *get_handle_obj(struct process *process, unsigned handle, unsigned access, unsigned *ops)
{
    assert(current == &caller && process == caller.process && !access && ops == &thread_apc_ops);
    if (handle == 44 && result_valid) return &queued;
    set_error(STATUS_INVALID_HANDLE);
    return NULL;
}
static void close_handle(struct process *process, unsigned handle)
{
    assert(process == caller.process && handle == 44 && result_valid);
    result_valid = 0;
    ++result_closes;
}

#define DECL_HANDLER(name) static void port_##name( \
    const struct port_request *req __attribute__((unused)), \
    struct port_reply *reply __attribute__((unused)))
#define mem_alloc malloc
#define release_object release_port_reference
#define signal_sync(sync) (++port_signals)
#define reset_sync(sync) (++port_resets)
#include "port.inc"
#undef reset_sync
#undef signal_sync
#undef release_object
#undef mem_alloc
#undef DECL_HANDLER

static struct completion port;
static struct completion_wait waiter;
static struct reserve reserve;
static int port_refs, reserve_refs;
static int waiting;

static struct completion *get_completion_obj(struct process *process, unsigned handle, unsigned rights)
{
    assert(process == caller.process && rights == IO_COMPLETION_MODIFY_STATE);
    if (handle != 4) {
        set_error(STATUS_INVALID_HANDLE);
        return NULL;
    }
    ++port_refs;
    return &port;
}
static struct reserve *get_completion_reserve_obj(struct process *process, unsigned handle, unsigned rights)
{
    assert(process == caller.process && !rights);
    if (handle != 8) {
        set_error(STATUS_INVALID_HANDLE);
        return NULL;
    }
    ++reserve_refs;
    return &reserve;
}
static void release_port_reference(void *obj)
{
    if (obj == &port) assert(--port_refs >= 0);
    else if (obj == &reserve) assert(--reserve_refs >= 0);
    else assert(obj == &queued && !result_valid);
}
static struct completion_wait *create_completion_wait(struct thread *thread)
{
    assert(thread == current && !thread->completion_wait);
    waiter.handle = 12;
    waiter.thread = thread;
    return &waiter;
}
static void cleanup_thread_completion(struct thread *thread)
{
    assert(!waiter.msg && !waiter.completion && thread->completion_wait == &waiter);
    thread->completion_wait = NULL;
}
static void wake_up(struct object *obj, int max)
{
    assert(locked && active && obj == &waiter.obj && max == 1);
    ++port_wakes;
    if (!waiting) return;
    struct list *head = list_head(&port.queue);
    assert(head && !waiter.msg && port.depth);
    list_remove(head);
    waiter.msg = LIST_ENTRY(head, struct comp_msg, queue_entry);
    --port.depth;
    waiting = 0;
}
static void dispatch_port(const union generic_request *req, union generic_reply *reply)
{
    assert(locked && active && current == &caller && !current->req_data);
    ++port_calls;
    switch (req->request_header.req) {
    case REQ_add_completion: port_add_completion(&req->port, &reply->port); break;
    case REQ_remove_completion: port_remove_completion(&req->port, &reply->port); break;
    case REQ_get_thread_completion: port_get_thread_completion(&req->port, &reply->port); break;
    case REQ_get_apc_result: port_get_apc_result(&req->port, &reply->port); break;
    default: abort();
    }
}

static struct port_reply call_port(enum request code, unsigned handle, unsigned reserve_handle,
                                   unsigned alertable, uint64_t key, unsigned status)
{
    struct __server_request_info info = make_request(code, NULL, 0);
    info.u.req.port.handle = handle;
    info.u.req.port.reserve_handle = reserve_handle;
    info.u.req.port.alertable = alertable;
    info.u.req.port.ckey = key;
    info.u.req.port.cvalue = key + 1;
    info.u.req.port.information = key + 2;
    info.u.req.port.status = 0x1234;
    unsigned before = port_calls;
    assert(!pw_wineserver_call_direct(11, 22, &info));
    assert(!current && !locked && !active && !caller.req_data && !caller.reply_data);
    assert(!port_refs && !reserve_refs && port_calls == before + 1);
    assert(info.u.reply.reply_header.error == status && !info.u.reply.reply_header.reply_size);
    return info.u.reply.port;
}

static void test_fixed_completions(void)
{
    static const enum request types[] = {REQ_add_completion, REQ_remove_completion,
                                         REQ_get_thread_completion, REQ_get_apc_result};
    const uint64_t key = 0x100000123ull;
    struct list apc;
    struct port_reply result;
    list_init(&caller.user_apc);
    list_init(&port.queue);
    list_init(&port.wait_queue);
    for (unsigned int i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
        enum request type = types[i];
        req_handlers[type] = dispatch_port;
        struct __server_request_info bad = make_request(type, &key, sizeof(key));
        run(&bad, 1);
        bad.data_count = 0;
        run(&bad, 1);
        bad = make_request(type, NULL, 0);
        bad.u.req.request_header.reply_size = 1;
        run(&bad, 1);
        bad.u.req.request_header.reply_size = 0;
        bad.data_count = 1;
        run(&bad, 1);
        bad.data_count = 0;
        caller.reply_towrite = 1;
        run(&bad, 1);
        caller.reply_towrite = 0;
        revoke = 1;
        run(&bad, 1);
        revoke = 0;
        inprocess_direct_ok = 1;
    }
    assert(!port_calls);
    call_port(REQ_remove_completion, 99, 0, 0, 0, STATUS_INVALID_HANDLE);
    call_port(REQ_add_completion, 4, 99, 0, key, STATUS_INVALID_HANDLE);
    assert(!port.depth);
    call_port(REQ_add_completion, 4, 8, 0, key, 0);
    call_port(REQ_add_completion, 4, 0, 0, key + 8, 0);
    assert(port.depth == 2 && port_signals == 2);
    list_add_tail(&caller.user_apc, &apc);
    call_port(REQ_remove_completion, 4, 0, 1, 0, STATUS_USER_APC);
    assert(port.depth == 2 && !caller.completion_wait);
    result = call_port(REQ_remove_completion, 4, 0, 0, 0, 0);
    assert(result.ckey == key && result.cvalue == key + 1 && result.information == key + 2);
    assert(result.status == 0x1234 && port.depth == 1 && !port_resets);
    result = call_port(REQ_remove_completion, 4, 0, 1, 0, 0);
    assert(result.ckey == key + 8 && port_resets == 1 && !port.depth);
    call_port(REQ_remove_completion, 4, 0, 1, 0, STATUS_USER_APC);
    list_remove(&apc);
    result = call_port(REQ_remove_completion, 4, 0, 0, 0, STATUS_PENDING);
    assert(result.wait_handle == 12);
    waiting = 1;
    call_port(REQ_add_completion, 4, 0, 0, key, 0);
    assert(!waiting && waiter.msg && port_wakes == 1 && !port.depth && port_signals == 2);
    /* The last close detaches the port but leaves this claimed message. */
    list_remove(&waiter.wait_queue_entry);
    waiter.completion = NULL;
    result = call_port(REQ_get_thread_completion, 0, 0, 0, 0, 0);
    assert(result.ckey == key && !waiter.msg && !caller.completion_wait);
    call_port(REQ_get_thread_completion, 0, 0, 0, 0, STATUS_INVALID_HANDLE);

    result_valid = queued.executed = 1;
    queued.result.words[4] = key;
    result = call_port(REQ_get_apc_result, 44, 0, 0, 0, 0);
    assert(result.result.words[4] == key && result_closes == 1);
    call_port(REQ_get_apc_result, 44, 0, 0, 0, STATUS_INVALID_HANDLE);
    result_valid = 1;
    queued.executed = 0;
    call_port(REQ_get_apc_result, 44, 0, 0, 0, STATUS_PENDING);
    assert(result_closes == 2 && !result_valid);
    puts("Direct IOCP and APC results: FIFO, APC priority, pending wake, close and fallback passed");
}

static void test_map_and_loan_gate(void)
{
    const enum request ids[] = {REQ_map_view, REQ_unmap_view, REQ_release_fd_loan};

    for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) {
        struct __server_request_info info = make_request(ids[i], NULL, 0);
        inprocess_direct_ok = 0;
        run(&info, 1);
        inprocess_direct_ok = 1;
        revoke = 1;
        run(&info, 1);
        revoke = 0;
        inprocess_direct_ok = 1;
        caller.req_toread = 1;
        run(&info, 1);
        caller.req_toread = 0;
        if (ids[i] == REQ_unmap_view) {
            process.debug_obj = 1;
            run(&info, 1);
            process.debug_obj = 0;
        }
        run(&info, 0);
    }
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

static void test_apc_replies(void)
{
    union apc_result previous = {0};
    union select_op op = {.wait = {SELECT_WAIT, {4}, 0}};
    union apc_call call = {.user = {APC_USER, 0, 17, {7, 19, 23}}};
    unsigned char output[sizeof(call) + 2];
    submitted_wait = &op;
    for (unsigned scenario = 0; scenario < 5; ++scenario)
    {
        struct __server_request_info info = make_request(REQ_select, &previous, sizeof(previous));
        unsigned bytes = offsetof(union select_op, wait.handles) + sizeof(obj_handle_t);
        info.u.req.select_request.cookie = 19;
        info.u.req.select_request.size = bytes;
        info.u.req.request_header.request_size += bytes;
        info.u.req.request_header.reply_size = sizeof(call) - (scenario == 2);
        info.data_count = 2;
        info.data[1].ptr = &op;
        info.data[1].size = bytes;
        memset(output, 0xa5, sizeof(output));
        info.reply_data = output + 1;
        fail_handle = scenario == 3;
        outcome = scenario == 0 || scenario == 2 ? STATUS_USER_APC : STATUS_KERNEL_APC;
        queued = (struct thread_apc){.call = call, .sync = 31};
        dequeues = released_apcs = signaled = reply_allocs = 0;
        if (scenario == 4) {
            /* Compare the pipe reply against the direct copy. */
            current = &caller;
            caller.req = info.u.req;
            active = locked = 1;
            struct select_reply reply = {0};
            thread_select_op(&caller.req.select_request, &reply, &op, bytes, NULL);
            assert(reply_allocs == 1 && caller.reply_size == sizeof(call));
            assert(!memcmp(caller.reply_data, &call, sizeof(call)) && reply.apc_handle == 77);
            free(caller.reply_data);
            caller.reply_data = NULL;
            caller.reply_size = 0;
            current = NULL;
            active = locked = 0;
            continue;
        }
        assert(!pw_wineserver_call_direct(11, 22, &info));
        assert(!caller.reply_data && !reply_allocs && !current && !locked && !active);
        assert(output[0] == 0xa5 && output[sizeof(output) - 1] == 0xa5);
        assert(dequeues == (scenario != 2) && released_apcs == dequeues);
        assert(signaled == fail_handle && queued.executed == fail_handle);
        assert(info.u.reply.select_reply.apc_handle == (scenario == 1 ? 77u : 0u));
        assert(info.u.reply.reply_header.error == (fail_handle ? 0xc0000017u : outcome));
        if (scenario < 2) {
            assert(info.u.reply.reply_header.reply_size == sizeof(call));
            assert(!memcmp(output + 1, &call, sizeof(call)));
        } else {
            assert(!info.u.reply.reply_header.reply_size);
            for (unsigned i = 0; i < sizeof(output); ++i) assert(output[i] == 0xa5);
        }
    }
    submitted_wait = NULL;
    outcome = fail_handle = 0;
    puts("APC reply: direct user and kernel, short buffer, failed handle and owned pipe copy passed");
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
    test_apc_replies();
    test_fixed_completions();
    test_map_and_loan_gate();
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
    info.u.req.queue_apc_request.reserve_handle = 4;
    borrow = 1;
    run(&info, 0);
    info = make_request(REQ_queue_apc, &apc, sizeof(apc));
    apc.user.flags = SERVER_USER_APC_CALLBACK_DATA_CONTEXT;
    info.u.req.queue_apc_request.reserve_handle = 4;
    borrow = 1;
    run(&info, 0);
    info = make_request(REQ_queue_apc, &apc, sizeof(apc));
    apc.user.flags |= 1;
    info.u.req.queue_apc_request.reserve_handle = 4;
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
