/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wine/list.h"

typedef uint64_t apc_param_t;
typedef unsigned int obj_handle_t;
enum { IO_COMPLETION_MODIFY_STATE = 2, STATUS_PENDING = 0x103, STATUS_INVALID_HANDLE = 6,
       STATUS_NO_MEMORY = 12, STATUS_USER_APC = 13, FILE_SKIP_COMPLETION_PORT_ON_SUCCESS = 1 };
struct object { const void *ops; int handle_count; };
struct process { int unused; };
struct reserve { int unused; };
struct thread { struct process *process; struct completion_wait *completion_wait; struct list user_apc; };
struct wait_queue_entry { int abandoned; };
static unsigned int error, attempts, live;
static int fail_heap;
static void set_error(unsigned int status) { error = status; }
static void *mem_alloc(size_t bytes)
{
    ++attempts;
    if (fail_heap) {
        set_error(STATUS_NO_MEMORY);
        return NULL;
    }
    void *msg = malloc(bytes);
    assert(msg);
    ++live;
    return msg;
}
static void release_heap(void *msg)
{
    if (msg) {
        assert(live);
        --live;
    }
    free(msg);
}

#if POOL_TEST
#define WINE_INPROCESS_SERVER 1
static int reports;
static int report_oom(int fd, const void *line, size_t size)
{
    assert(fd == 2 && size && strstr(line, "wine-ps5: iocp exhausted count="));
    ++reports;
    errno = EAGAIN;
    return (int)size;
}
#define write report_oom
#endif
#define free release_heap
#include "types.inc"
#undef write

struct fd { struct completion *completion; uint64_t comp_key; unsigned comp_flags; };
struct packet {
    unsigned handle, reserve_handle, wait_handle, alertable, async, status;
    uint64_t ckey, cvalue, information;
};
static struct completion port;
static struct object sync;
static struct completion_wait waiter;
static struct thread caller, *current = &caller;
static const int completion_wait_ops;
static struct fd file;
static int armed, signals, resets, closes;
static void signal_sync(struct object *obj) { assert(obj == &sync); ++signals; }
static void reset_sync(struct object *obj) { assert(obj == &sync); ++resets; }
static void make_wait_abandoned(struct wait_queue_entry *e) { e->abandoned = 1; }
static struct fd *get_handle_fd_obj(struct process *proc, unsigned handle, unsigned flags)
{
    assert(proc == caller.process && handle == 4 && !flags);
    return &file;
}
static struct completion *get_completion_obj(struct process *proc, unsigned handle, unsigned rights)
{
    assert(proc == caller.process && handle == 8 && rights == IO_COMPLETION_MODIFY_STATE);
    return &port;
}
static struct reserve *get_completion_reserve_obj(struct process *proc, unsigned handle, unsigned rights)
{
    set_error(STATUS_INVALID_HANDLE);
    return NULL;
}
static struct completion_wait *create_completion_wait(struct thread *t)
{
    assert(t == current && !t->completion_wait);
    waiter = (struct completion_wait){.obj.ops = &completion_wait_ops, .thread = t, .handle = 12};
    return &waiter;
}
static void close_handle(struct process *proc, unsigned handle)
{
    assert(proc == caller.process && handle == 12);
    ++closes;
}
static void release_object(void *obj);
static void wake_up(struct object *obj, int max);
void cleanup_thread_completion(struct thread *thread);
#define DECL_HANDLER(name) static void req_##name(const struct packet *req, struct packet *reply)
#include "handlers.inc"
#undef free

static void release_object(void *obj)
{
    if (obj == &waiter.obj) completion_wait_destroy(obj);
    else assert(obj == &port || obj == &file || obj == &sync);
}
static void wake_up(struct object *obj, int max)
{
    struct wait_queue_entry entry = {0};
    assert(obj == &waiter.obj && (max == 0 || max == 1));
    if (!armed || !completion_wait_signaled(obj, &entry)) return;
    completion_wait_satisfied(obj, &entry);
    armed = 0;
    assert(entry.abandoned == !max);
}

static void init_port(void)
{
    port = (struct completion){.sync = &sync, .obj.handle_count = 1};
    list_init(&port.wait_queue);
    list_init(&port.queue);
    list_init(&caller.user_apc);
    file = (struct fd){.completion = &port, .comp_key = UINT64_C(0x1020304050607080)};
}
static void post(uint64_t id)
{
    struct packet req = {.handle = 4, .async = 1, .cvalue = id, .information = ~id, .status = 11};
    error = 0;
    req_add_fd_completion(&req, NULL);
}
#if POOL_TEST
static struct packet pop(unsigned expected)
{
    struct packet req = {.handle = 8}, reply = {0};
    error = 0;
    req_remove_completion(&req, &reply);
    assert(error == expected);
    return reply;
}
static void check(struct packet reply, uint64_t id)
{
    assert(reply.ckey == file.comp_key && reply.cvalue == id && reply.information == ~id && reply.status == 11);
}
static void test_wake_and_close(void)
{
    const uint64_t key = UINT64_C(0x1133557799bbddff);
    struct packet reply;
    assert(pop(STATUS_PENDING).wait_handle == 12);
    armed = 1;
    post(key);
    assert(!error && !armed && waiter.msg && !port.depth && !signals && !attempts);
    /* A claim belongs to the waiter even after the last handle goes away. */
    assert(completion_close_handle(&port.obj, NULL, 8));
    assert(!waiter.completion && caller.completion_wait == &waiter && !closes);
    completion_destroy(&port.obj);
    init_port();
    for (unsigned i = 0; i < PC5_COMPLETION_COUNT - 1; ++i) post(i);
    assert(!attempts && port.depth == PC5_COMPLETION_COUNT - 1);
    errno = EDOM;
    post(key + 1);
    assert(error == STATUS_NO_MEMORY && errno == EDOM && attempts == 1 && reports == 1);
    assert(pc5_completion_failures == 1 && port.depth == PC5_COMPLETION_COUNT - 1);
    error = 0;
    req_get_thread_completion(NULL, &reply);
    check(reply, key);
    assert(!error && !waiter.msg && !caller.completion_wait && closes == 1);
    post(PC5_COMPLETION_COUNT - 1);
    assert(!error && port.depth == PC5_COMPLETION_COUNT && attempts == 1);
    for (unsigned i = 0; i < PC5_COMPLETION_COUNT; ++i) check(pop(0), i);
    assert(!port.depth && resets == 1);
}
static void test_burst_and_cleanup(void)
{
    unsigned prior = attempts;
    fail_heap = 0;
    for (unsigned i = 0; i < PC5_COMPLETION_COUNT + 4; ++i) post(i);
    assert(attempts == prior + 4 && live == 4);
    for (unsigned i = 0; i < PC5_COMPLETION_COUNT + 1; ++i) check(pop(0), i);
    assert(live == 3);
    for (unsigned i = 0; i < PC5_COMPLETION_COUNT; ++i) post(i);
    assert(live == 3 && attempts == prior + 4);
    cleanup_thread_completion(&caller);
    completion_destroy(&port.obj);
    assert(!live);
    init_port();
    fail_heap = 1;
    /* A claimed packet is also released when its thread terminates. */
    assert(pop(STATUS_PENDING).wait_handle == 12);
    armed = 1;
    post(37);
    assert(!error && !armed && waiter.msg && !port.depth);
    cleanup_thread_completion(&caller);
    assert(!caller.completion_wait);
    for (unsigned i = 0; i < PC5_COMPLETION_COUNT; ++i) post(i);
    assert(!error && port.depth == PC5_COMPLETION_COUNT && attempts == prior + 4);
    struct packet req = {.handle = 8};
    req_add_completion(&req, NULL);
    assert(error == STATUS_NO_MEMORY && reports == 2 && pc5_completion_failures == 2);
    assert(port.depth == PC5_COMPLETION_COUNT);
    for (unsigned i = 0; i < PC5_COMPLETION_COUNT; ++i) check(pop(0), i);
    assert(pop(STATUS_PENDING).wait_handle == 12);
    armed = 1;
    assert(completion_close_handle(&port.obj, NULL, 8) && !armed && !caller.completion_wait);
    completion_destroy(&port.obj);
    assert(!live);
}
#endif

int main(void)
{
    init_port();
    fail_heap = 1;
#if POOL_TEST
    test_wake_and_close();
    test_burst_and_cleanup();
    puts("Wine IOCP: heap refusal, 1024 slots, FIFO, overflow, late delivery, close and destruction passed");
#else
    struct packet req = {.handle = 8}, reply = {0};
    req_remove_completion(&req, &reply);
    assert(error == STATUS_PENDING);
    armed = 1;
    post(1);
    assert(error == STATUS_NO_MEMORY && attempts == 1 && armed && !waiter.msg && !port.depth);
    req_add_completion(&req, NULL);
    assert(error == STATUS_NO_MEMORY && attempts == 2 && armed && !waiter.msg && !port.depth);
    assert(completion_close_handle(&port.obj, NULL, 8) && !armed && !caller.completion_wait);
    req_get_thread_completion(NULL, &reply);
    assert(error == STATUS_INVALID_HANDLE);
    completion_destroy(&port.obj);
    puts("Wine IOCP control: heap refusal left the waiting thread without a packet");
#endif
    return 0;
}
