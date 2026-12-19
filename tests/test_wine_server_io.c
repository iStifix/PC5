/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/uio.h>
#include <unistd.h>

#define __PROSPERO__ 1
#define WINE_INPROCESS_SERVER 1
#define __SERVER_MAX_DATA 5
#define CDECL
typedef unsigned int NTSTATUS, data_size_t;
typedef int BOOL;
typedef unsigned long long ULONGLONG;
enum { TRUE = 1, STATUS_SUCCESS = 0, STATUS_ACCESS_VIOLATION = 0xc0000005u };
enum request { REQ_ioctl, REQ_read, REQ_get_async_result, REQ_get_thread_context, REQ_get_key_value };
struct request_header { enum request req; data_size_t request_size, reply_size; };
struct reply_header { unsigned error; data_size_t reply_size; };
struct __server_request_info {
    union {
        struct { struct request_header request_header; } req;
        struct { struct reply_header reply_header; } reply;
    } u;
    unsigned data_count;
    void *reply_data;
    struct { const void *ptr; data_size_t size; } data[__SERVER_MAX_DATA];
};
static struct thread_data { int request_fd, reply_fd, tid; } client;
static struct thread_data *get_thread_data(void) { return &client; }
static sigset_t server_block_set;
static int ps5_slow_log(void) { return 0; }
static ULONGLONG ps5_now_us(void) { return 0; }
static uintptr_t inprocess_teb(void) { return 123; }
static void abort_thread(int code) { (void)code; abort(); }
static _Noreturn void server_protocol_perror(const char *what) { perror(what); abort(); }
enum { PAGE = 16384 };
static unsigned char *input, *output;
static unsigned probes, fail_probe, dispatches;
static int direct;

static int ps5_prepare_io(const void *base, size_t bytes)
{
    assert(bytes);
    if (++probes == fail_probe) return 0;
    if (base == input || base == output)
        assert(!mprotect((void *)base, PAGE, PROT_READ | PROT_WRITE));
    return 1;
}

static int dispatch(int tid, uintptr_t teb, struct __server_request_info *req)
{
    assert(tid == 1 && teb == 123);
    ++dispatches;
    if (!direct) return 1;
    if (req->u.req.request_header.reply_size) {
        assert(req->data_count == 2 && !memcmp(req->data[0].ptr, "KEY", 3));
        memcpy(req->reply_data, "VALUE", 5);
        req->u.reply.reply_header.reply_size = 5;
    }
    req->u.reply.reply_header.error = STATUS_SUCCESS;
    return 0;
}
static int (*call_server_direct)(int, uintptr_t, struct __server_request_info *) = dispatch;
/* Wine checks a nonnegative ssize_t against iov_len (size_t on Linux). */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "server_io.inc"
#pragma GCC diagnostic pop

static struct __server_request_info make_request(enum request op)
{
    struct __server_request_info req = {
        .u.req.request_header = {op, 7, 5},
        .data_count = 2, .data = {{input, 3}, {"NAME", 4}}, .reply_data = output
    };
    probes = dispatches = fail_probe = 0;
    assert(!mprotect(input, PAGE, PROT_NONE));
    assert(!mprotect(output, PAGE, PROT_NONE));
    return req;
}

int main(void)
{
    int requests[2], replies[2];
    struct __server_request_info req = {0};
    struct reply_header response = {0, 5};
    char wire[sizeof(req.u.req) + 7];
    assert(!pipe2(requests, O_NONBLOCK) && !pipe2(replies, O_NONBLOCK));
    client = (struct thread_data){requests[1], replies[0], 1};
    assert(!sigemptyset(&server_block_set));
    input = mmap(NULL, 2 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(input != MAP_FAILED);
    output = input + PAGE;
    memcpy(input, "KEY", 3);

    direct = 1;
    assert(!wine_server_call(&req) && !probes && dispatches == 1);
    for (unsigned i = 1; i <= 4; ++i) {
        req = make_request(REQ_get_key_value);
        fail_probe = i;
        assert(unixcall_wine_server_call(&req) == STATUS_ACCESS_VIOLATION);
        assert(!dispatches && probes == i);
        assert(read(requests[0], wire, sizeof(wire)) == -1 && errno == EAGAIN);
        if (i != 1) assert(!req.u.reply.reply_header.reply_size);
    }
    req = make_request(REQ_get_key_value);
    assert(!unixcall_wine_server_call(&req) && probes == 4 && dispatches == 1);
    assert(!memcmp(output, "VALUE", 5));
    for (enum request op = REQ_ioctl; op <= REQ_get_async_result; ++op) {
        req = make_request(op);
        assert(!server_call_unlocked(&req) && probes == 3 && dispatches == 1);
        assert(!memcmp(output, "VALUE", 5));
    }
    memset(&req, 0, sizeof(req));
    req.u.req.request_header.req = REQ_get_thread_context;
    probes = 0;
    assert(!server_call_unlocked(&req) && !probes);

    direct = 0;
    req = make_request(REQ_get_key_value);
    assert(write(replies[1], &response, sizeof(response)) == (ssize_t)sizeof(response));
    assert(write(replies[1], "REPLY", 5) == 5);
    assert(!wine_server_call(&req) && probes == 3 && dispatches == 1);
    assert(read(requests[0], wire, sizeof(wire)) == (ssize_t)sizeof(wire));
    assert(!memcmp(wire + sizeof(req.u.req), "KEYNAME", 7));
    assert(!memcmp(output, "REPLY", 5) && req.u.reply.reply_header.reply_size == 5);
    assert(!munmap(input, PAGE * 2));
    assert(!close(requests[0]) && !close(requests[1]) && !close(replies[0]) && !close(replies[1]));
    puts("Wine IPC: direct, variable input/output, pipe fallback and pre-dispatch failure passed");
}
