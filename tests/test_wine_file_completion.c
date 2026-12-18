/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "wine/list.h"

typedef uint32_t obj_handle_t, NTSTATUS, ULONG;
typedef uint64_t apc_param_t, ULONG_PTR;
typedef uintptr_t HANDLE;
typedef int BOOL;
enum { FILE_SYNCHRONOUS_IO_ALERT = 16, FILE_SYNCHRONOUS_IO_NONALERT = 32,
       FILE_SKIP_COMPLETION_PORT_ON_SUCCESS = 1, FILE_SKIP_SET_EVENT_ON_HANDLE = 2,
       FILE_SKIP_SET_USER_EVENT_ON_FAST_IO = 4, IO_COMPLETION_MODIFY_STATE = 2 };
enum { STATUS_INVALID_PARAMETER = 1, BAD_HANDLE, DENIED, NO_MEMORY };
struct request_header { unsigned req, request_size, reply_size; };
struct reply_header { unsigned error, reply_size; };
enum { SECTION_QUERY = 1 };
struct __server_request_info {
    struct {
        union {
            struct request_header request_header;
            struct { struct request_header header; unsigned handle, access; } get_mapping_info_request;
        } req;
    } u;
    unsigned data_count;
};
struct process { unsigned id; };
struct object { unsigned refs; };
struct completion_wait { struct object obj; struct list wait_queue_entry; };
struct comp_msg {
    struct list queue_entry;
    apc_param_t ckey, cvalue, information;
    unsigned status;
};
struct completion {
    struct object obj;
    struct list queue, wait_queue;
    unsigned depth, sync;
};
struct fd {
    struct object obj;
    struct completion *completion;
    apc_param_t comp_key;
    unsigned options, comp_flags, sync;
};
static struct process process;
static struct { struct process *process; } caller = {&process}, *current = &caller;
static struct object file;
static struct fd descriptor;
static struct completion port;
static unsigned error, denied, fail_alloc, fd_signals, resets, port_signals, consumed, calls;
static int close_on_wake, locked;
static void set_error(unsigned status) { error = status; }
static void signal_sync(unsigned sync)
{
    assert(locked);
    if (sync == 1) ++fd_signals;
    else { assert(sync == 2); ++port_signals; }
}
static void reset_sync(unsigned sync) { assert(locked && sync == 1); ++resets; }
static void *mem_alloc(size_t bytes)
{
    if (fail_alloc) { set_error(NO_MEMORY); return NULL; }
    return malloc(bytes);
}
static struct object *get_handle_obj(struct process *owner, obj_handle_t handle, unsigned access,
                                     const void *ops)
{
    assert(locked && owner == &process && !access && !ops);
    if (handle != 4 || !file.refs) { set_error(BAD_HANDLE); return NULL; }
    ++file.refs;
    return &file;
}
static struct fd *get_obj_fd(struct object *obj)
{
    assert(locked && obj == &file && descriptor.obj.refs);
    ++descriptor.obj.refs;
    return &descriptor;
}
static struct completion *get_completion_obj(struct process *owner, unsigned handle, unsigned access)
{
    assert(locked && owner == &process && access == IO_COMPLETION_MODIFY_STATE);
    if (handle != 8 || !port.obj.refs) { set_error(BAD_HANDLE); return NULL; }
    if (denied) { set_error(DENIED); return NULL; }
    ++port.obj.refs;
    return &port;
}
static void release_object(void *ptr)
{
    struct object *obj = ptr;
    assert(locked && obj->refs);
    if (--obj->refs) return;
    if (ptr == &file) release_object(&descriptor);
    if (ptr == &descriptor && descriptor.completion) {
        release_object(descriptor.completion);
        descriptor.completion = NULL;
    }
}
static void wake_up(struct object *obj, int max)
{
    assert(locked && max == 1 && descriptor.obj.refs >= 2 && port.depth);
    assert(obj == &LIST_ENTRY(list_head(&port.wait_queue), struct completion_wait, wait_queue_entry)->obj);
    if (close_on_wake) {
        release_object(&file);
        assert(!file.refs && descriptor.obj.refs == 1 && port.obj.refs == 1);
    }
    struct list *entry = list_head(&port.queue);
    list_remove(entry);
    free(LIST_ENTRY(entry, struct comp_msg, queue_entry));
    --port.depth;
    ++consumed;
}

#define DECL_HANDLER(name) static void req_##name(const struct name##_request *req, \
    struct name##_reply *reply __attribute__((unused)))
#define wine_server_obj_handle(h) ((obj_handle_t)(h))
#define SERVER_START_REQ(name) do { struct name##_request request = {0}, *req = &request; do
#define SERVER_END_REQ while (0); } while (0)
struct add_fd_completion_request;
static void wine_server_call(struct add_fd_completion_request *req);
#include "file.inc"

static void wine_server_call(struct add_fd_completion_request *req)
{
    struct __server_request_info info = {0};
    assert(!locked && is_direct_request(REQ_add_fd_completion, &info));
    locked = 1;
    ++calls;
    error = 0;
    req_add_fd_completion(req, NULL);
    locked = 0;
}
static unsigned attach(unsigned handle, unsigned chandle, apc_param_t key)
{
    struct set_completion_info_request req = {.handle = handle, .chandle = chandle, .ckey = key};
    assert(!locked);
    locked = 1;
    error = 0;
    req_set_completion_info(&req, NULL);
    locked = 0;
    return error;
}
static unsigned set_mode(unsigned flags)
{
    struct set_fd_completion_mode_request req = {.handle = 4, .flags = flags};
    assert(!locked);
    locked = 1;
    error = 0;
    req_set_fd_completion_mode(&req, NULL);
    locked = 0;
    return error;
}
static void check_gate(void)
{
    const enum request ids[] = {REQ_set_completion_info, REQ_set_fd_completion_mode, REQ_add_fd_completion};
    for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) {
        struct __server_request_info info = {0};
        assert(is_direct_request(ids[i], &info));
        info.data_count = 1;
        assert(!is_direct_request(ids[i], &info));
        info.data_count = 0;
        info.u.req.request_header.request_size = 1;
        assert(!is_direct_request(ids[i], &info));
        info.u.req.request_header.request_size = 0;
        info.u.req.request_header.reply_size = 1;
        assert(!is_direct_request(ids[i], &info));
    }
}

int main(void)
{
    const uint64_t key = UINT64_C(0x100000079);
    const uint64_t value = UINT64_C(0x200000083);
    struct completion_wait waiter;
    check_gate();
    list_init(&port.queue);
    list_init(&port.wait_queue);
    file.refs = descriptor.obj.refs = port.obj.refs = 1;
    descriptor.sync = 1;
    port.sync = 2;
    assert(attach(12, 8, key) == BAD_HANDLE);
    descriptor.options = FILE_SYNCHRONOUS_IO_ALERT;
    assert(attach(4, 8, key) == STATUS_INVALID_PARAMETER);
    assert(set_mode(1) == STATUS_INVALID_PARAMETER);
    descriptor.options = 0;
    denied = 1;
    assert(attach(4, 8, key) == DENIED);
    assert(!descriptor.completion && port.obj.refs == 1);
    denied = 0;
    client_post(4, value, 1, 9, 1);
    assert(!error && !port.depth);
    assert(!attach(4, 8, key));
    assert(attach(4, 8, key + 1) == STATUS_INVALID_PARAMETER);
    assert(descriptor.comp_key == key && descriptor.completion == &port && port.obj.refs == 2);
    /* The original Wine handler signals the fd after its attempted port lookup. */
    assert(fd_signals == 2);
    assert(!set_mode(FILE_SKIP_COMPLETION_PORT_ON_SUCCESS | FILE_SKIP_SET_EVENT_ON_HANDLE | 0x80));
    assert(!set_mode(0) && descriptor.comp_flags == 3 && resets == 1);
    client_post(4, value, 0, 9, 0);
    assert(!port.depth && !port_signals);
    fail_alloc = 1;
    client_post(4, value, 7, 17, 1);
    assert(error == NO_MEMORY && !port.depth && descriptor.obj.refs == 1);
    fail_alloc = 0;
    for (unsigned i = 0; i < 2; ++i) client_post(4, value + i, 0xc0000001u, 17 + i, 1);
    assert(port.depth == 2 && port_signals == 2);
    for (unsigned i = 0; i < 2; ++i) {
        struct list *entry = list_head(&port.queue);
        struct comp_msg *msg = LIST_ENTRY(entry, struct comp_msg, queue_entry);
        assert(msg->ckey == key && msg->cvalue == value + i);
        assert(msg->status == 0xc0000001u && msg->information == 17 + i);
        list_remove(entry);
        free(msg);
        --port.depth;
    }
    /* Closing the public handles during a wake must leave the active fd
     * and its port alive until the outer handler drops its reference. */
    list_add_tail(&port.wait_queue, &waiter.wait_queue_entry);
    locked = 1;
    release_object(&port);
    locked = 0;
    close_on_wake = 1;
    client_post(4, value, 0, 21, 1);
    assert(!port.depth && consumed == 1 && port_signals == 2);
    assert(!file.refs && !descriptor.obj.refs && !port.obj.refs);
    list_remove(&waiter.wait_queue_entry);
    client_post(4, value, 0, 0, 1);
    assert(error == BAD_HANDLE && calls == 7);
    puts("Direct file completion: framing, access, skip flags, FIFO, close during wake and errors passed");
    return 0;
}
