/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

typedef unsigned int UINT, obj_handle_t, data_size_t;
typedef int BOOL;
typedef int64_t timeout_t, abstime_t;
typedef uint64_t client_ptr_t;
typedef uintptr_t ULONG_PTR;
typedef unsigned sigset_t;
enum { FALSE, TRUE, REQ_select = 7, STATUS_TIMEOUT = 11, STATUS_USER_APC, STATUS_KERNEL_APC,
       STATUS_PENDING, SELECT_INTERRUPTIBLE = 1, SELECT_ALERTABLE = 2, SERVER_CTX_EXEC_SPACE = 4,
       SIG_BLOCK = 5, SIG_SETMASK, MAXIMUM_WAIT_OBJECTS = 64, DIRECT_REQUEST_MAX = 4096 };
#define WINE_INPROCESS_SERVER
#define __PROSPERO__ 1
enum select_opcode { SELECT_NONE, SELECT_WAIT, SELECT_WAIT_ALL, SELECT_SIGNAL_AND_WAIT, SELECT_KEYED_EVENT_WAIT };
struct request_header { unsigned int req, request_size, reply_size; };
struct reply_header { unsigned int error, reply_size; };
struct thread_data { int tid, wait_fd; };
static struct thread_data thread = {17, 33};
struct context_data { unsigned machine, flags; unsigned char bytes[1712]; };
struct user_apc { uint64_t func, args[3]; };
union apc_call { struct user_apc user; uint64_t align[8]; };
union apc_result { uint64_t words[5]; };
#include "select_types.inc"

static const sigset_t server_block_set = 4;
static sigset_t mask = 2;
static unsigned int calls, attempts, waits, invocations, stage;
static int fast;
static const void *cookie;
static data_size_t submitted_size;
static const union select_op *submitted;
static struct context_data *contexts;
static volatile unsigned int checksum;
static struct thread_data *get_thread_data(void) { return &thread; }
static uintptr_t inprocess_teb(void) { return 19; }
static int mock_poll(unsigned tid, uintptr_t teb)
{
    assert(tid == 17 && teb == 19 && mask == 6);
    ++attempts;
    return fast;
}
static int (*try_empty_alert)(unsigned int, uintptr_t) = mock_poll;
static int pthread_sigmask(int how, const sigset_t *input, sigset_t *old)
{
    if (how == SIG_BLOCK) {
        assert(mask == 2 && old);
        *old = mask;
        mask |= *input;
    } else {
        assert(how == SIG_SETMASK && mask == 6 && !old);
        mask = *input;
    }
    return 0;
}
static unsigned int parked, parks;
unsigned int ps5_server_park(unsigned int tid)
{
    assert(!parked && tid == (unsigned)thread.tid && mask == 2);
    ++parks;
    parked = 1;
    return 42;
}
void ps5_server_resume(unsigned int tid, unsigned int outer)
{
    assert(parked && tid == (unsigned)thread.tid && mask == 2 && outer == 42);
    parked = 0;
}
static int wait_select_reply(int fd, int *key)
{
    assert(parked && fd == thread.wait_fd && cookie == key && mask == 2);
    ++waits;
    return stage == 3 && waits == 1 ? STATUS_USER_APC : STATUS_TIMEOUT;
}
static void invoke_system_apc(const union apc_call *call, union apc_result *out, int flag)
{
    assert(!parked && mask == 6 && !flag && call->user.func == 137);
    memset(out, 0, sizeof(*out));
    out->words[0] = ++invocations;
}
static __attribute__((noinline)) int dispatch_direct_request(unsigned tid, client_ptr_t teb,
        struct __server_request_info *info, const void *payload, const union select_op *direct_op)
{
    const struct select_request req = info->u.req.select_request;
    struct select_reply *reply = &info->u.reply.select_reply;
    union apc_call *call = info->reply_data;
    const union apc_result *result = direct_op ? info->data[0].ptr : payload;
    const unsigned char *op = direct_op ? (const unsigned char *)direct_op :
                                         (const unsigned char *)payload + sizeof(*result);
    if (direct_op) assert(direct_op == submitted && !req.prev_apc);
    unsigned index = calls++;
    assert(tid == 17 && teb == 19 && mask == 6 && req.__header.req == REQ_select);
    memset(&info->u.reply, 0, sizeof(info->u.reply));
    reply->signaled = 1;
    if (stage == 10) {
        checksum += result->words[0] + op[0] + req.size + req.flags;
        return STATUS_TIMEOUT;
    }
    if (index) assert(cookie == (const void *)(uintptr_t)req.cookie);
    cookie = (const void *)(uintptr_t)req.cookie;
    unsigned int bytes = submitted_size;
    if (invocations && submitted && submitted->op == SELECT_SIGNAL_AND_WAIT)
        bytes = offsetof(union select_op, signal_and_wait.signal);
    assert(req.size == bytes && req.timeout == -700000);
    assert(req.prev_apc == (index && invocations ? 77 : 0));
    assert(result->words[0] == invocations);
    for (unsigned i = 1; i < 5; ++i) assert(!result->words[i]);
    if (bytes) assert(!memcmp(op, submitted, bytes));
    unsigned nctx = contexts && !index ? (contexts[1].machine ? 2u : 1u) : 0;
    assert(req.__header.request_size == sizeof(*result) + bytes + nctx * sizeof(*contexts));
    assert(req.__header.reply_size == sizeof(*call) + (contexts ? 2 * sizeof(*contexts) : 0));
    if (nctx) assert(!memcmp(op + bytes, contexts, nctx * sizeof(*contexts)));
    if ((stage == 1 || stage == 4) && index < 2) {
        call->user.func = 137;
        reply->apc_handle = 77;
        reply->__header.reply_size = sizeof(*call);
        return STATUS_KERNEL_APC;
    }
    if (stage == 2 || stage == 3) {
        reply->signaled = 0;
        return STATUS_PENDING;
    }
    if (stage == 4) {
        struct context_data *out = (struct context_data *)(call + 1);
        memset(out, 0, sizeof(*out) * 2);
        out[0].flags = out[1].flags = SERVER_CTX_EXEC_SPACE | 32;
        reply->__header.reply_size = sizeof(*call) + 2 * sizeof(*out);
        return STATUS_TIMEOUT;
    }
    if (stage == 5) {
        call->user.func = 71;
        reply->__header.reply_size = sizeof(*call);
        return STATUS_USER_APC;
    }
    return STATUS_TIMEOUT;
}
#include "select_gather.inc"

static __attribute__((noinline)) unsigned int server_call_unlocked(void *ptr)
{
    struct __server_request_info *info = ptr;
    if (info->data_count == 1 && info->data[0].size == sizeof(union apc_result)
        && !info->u.req.select_request.size)
        return dispatch_direct_request(17, 19, info, info->data[0].ptr, NULL);
    const union select_op *op = direct_wait_op(info);
    if (op) return dispatch_direct_request(17, 19, info, NULL, op);
    return gather_direct_request(17, 19, info);
}
#include "select_client.inc"

static void run_case(const union select_op *op, data_size_t size, unsigned scenario, struct context_data *ctx)
{
    struct user_apc apc = {0};
    stage = scenario;
    calls = invocations = waits = attempts = parks = 0;
    submitted = op;
    submitted_size = size;
    contexts = ctx;
    unsigned status = server_select(op, size, SELECT_INTERRUPTIBLE | SELECT_ALERTABLE, -700000, ctx, &apc);
    assert(mask == 2 && !attempts && !parked && parks == waits);
    assert(status == (scenario == 5 ? STATUS_USER_APC : STATUS_TIMEOUT));
    assert(calls == (scenario == 1 || scenario == 4 ? 3u : scenario == 3 ? 2u : 1u));
    assert(invocations == (scenario == 1 || scenario == 4 ? 2u : 0u));
    assert(waits == (scenario == 2 ? 1u : scenario == 3 ? 2u : 0u));
    if (scenario == 5) assert(apc.func == 71);
    if (scenario == 4) assert(ctx[0].flags == 32 && ctx[1].flags == 32);
}

int main(int argc, char **argv)
{
    union select_op op = {.wait = {.op = SELECT_WAIT, .handles = {11, 12, 13, 14}}};
    struct context_data ctx[2] = {{.machine = 1}, {.machine = 2}};
    struct user_apc apc;
    if (argc == 2) {
        struct timespec a, b;
        unsigned n = (unsigned)atoi(argv[1]);
        data_size_t size = offsetof(union select_op, wait.handles[0]) + n * sizeof(obj_handle_t);
        assert(n && n <= MAXIMUM_WAIT_OBJECTS);
        submitted = &op;
        stage = 10;
        const unsigned iterations = 1200000;
        clock_gettime(CLOCK_MONOTONIC, &a);
        for (unsigned i = 0; i < iterations; ++i)
            assert(server_select(&op, size, 1, -1, NULL, &apc) == STATUS_TIMEOUT);
        clock_gettime(CLOCK_MONOTONIC, &b);
        printf("%.3f\n", ((b.tv_sec - a.tv_sec) * 1e9 + b.tv_nsec - a.tv_nsec) / iterations);
        return 0;
    }
    for (unsigned n = 1; n <= MAXIMUM_WAIT_OBJECTS; ++n)
        run_case(&op, offsetof(union select_op, wait.handles[0]) + n * sizeof(obj_handle_t), 0, NULL);
    for (unsigned scenario = 1; scenario <= 5; ++scenario)
        run_case(&op, offsetof(union select_op, wait.handles[1]), scenario, scenario == 4 ? ctx : NULL);
    ctx[1].machine = 0;
    run_case(NULL, 0, 4, ctx);
    run_case(NULL, 0, 0, NULL);
    op.signal_and_wait.op = SELECT_SIGNAL_AND_WAIT;
    run_case(&op, sizeof(op.signal_and_wait), 1, NULL);
    fast = 1;
    assert(server_select(NULL, 0, 3, 0, NULL, &apc) == STATUS_TIMEOUT);
    assert(attempts == 1 && mask == 2 && calls == 3 && !parks && !parked);
    puts("Wine select: ordered APCs, pending alerts, signal mask, timeout, context and single signal passed");
    return 0;
}
