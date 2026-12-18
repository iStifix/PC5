/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

typedef uint32_t obj_handle_t;
typedef int64_t timeout_t, abstime_t;
struct request_header { unsigned int req, request_size, reply_size; };
struct reply_header { unsigned int error, reply_size; };
struct __server_request_info {
    struct { struct { struct request_header request_header; } req; } u;
    unsigned int data_count;
};

#define DECL_HANDLER(name) static void req_##name(const struct name##_request *req, struct name##_reply *reply)
enum { TIMER_QUERY_STATE = 1, IO_COMPLETION_QUERY_STATE = 2, THREAD_QUERY_LIMITED_INFORMATION = 4 };
static struct timer { int64_t when; int signaled; } timer = {INT64_C(0x100000002), 1};
static struct completion { unsigned depth; } completion = {329};
static struct thread { int64_t creation_time, exit_time; int unix_pid, unix_tid; } thread = {19, 23, 51, 53};
static struct { int process; } client = {3}, *current = &client;
static int timer_ops, references, denied;
static unsigned allowed;

static void *resolve(unsigned handle, unsigned rights, void *object)
{
    if (handle != 4 || rights != allowed) {
        ++denied;
        return NULL;
    }
    ++references;
    return object;
}

static void *get_handle_obj(int process, unsigned handle, unsigned rights, const void *ops)
{
    assert(process == current->process && ops == &timer_ops);
    return resolve(handle, rights, &timer);
}

static struct completion *get_completion_obj(int process, unsigned handle, unsigned rights)
{
    assert(process == current->process);
    return resolve(handle, rights, &completion);
}

static struct thread *get_thread_from_handle(unsigned handle, unsigned rights)
{
    return resolve(handle, rights, &thread);
}

static void release_object(void *object)
{
    assert(references == 1 && (object == &timer || object == &completion || object == &thread));
    --references;
}

#include "queries.inc"

int main(void)
{
    const enum request queries[] = {
        REQ_get_timer_info, REQ_query_completion, REQ_get_thread_times,
        REQ_get_thread_info, REQ_get_process_info, REQ_get_image_map_address,
        REQ_add_mapping_committed_range, REQ_add_completion, REQ_remove_completion,
        REQ_get_thread_completion, REQ_get_apc_result
    };
    struct __server_request_info info = {0};
    for (unsigned i = 0; i < sizeof(queries) / sizeof(queries[0]); ++i) {
        assert(is_direct_request(queries[i], &info));
        info.data_count = 1;
        assert(!is_direct_request(queries[i], &info));
        info.data_count = 0;
        info.u.req.request_header.request_size = 4;
        assert(!is_direct_request(queries[i], &info));
        info.u.req.request_header.request_size = 0;
        info.u.req.request_header.reply_size = 4;
        assert(!is_direct_request(queries[i], &info));
        info.u.req.request_header.reply_size = 0;
    }
    assert(is_direct_request(REQ_get_object_info, &info));
    assert(!is_direct_request(REQ_get_file_info, &info));
    assert(!is_direct_request(REQ_get_thread_context, &info));

    struct get_timer_info_request timer_req = {.handle = 4};
    struct get_timer_info_reply timer_reply = {0};
    struct query_completion_request port_req = {.handle = 4};
    struct query_completion_reply port_reply = {0};
    struct get_thread_times_request thread_req = {.handle = 4};
    struct get_thread_times_reply thread_reply = {0};
    allowed = TIMER_QUERY_STATE;
    req_get_timer_info(&timer_req, &timer_reply);
    assert(!references && timer_reply.signaled == 1 && timer_reply.when == timer.when);
    allowed = IO_COMPLETION_QUERY_STATE;
    req_query_completion(&port_req, &port_reply);
    assert(!references && port_reply.depth == 329);
    completion.depth = 7;
    req_query_completion(&port_req, &port_reply);
    assert(!references && port_reply.depth == 7);
    allowed = THREAD_QUERY_LIMITED_INFORMATION;
    req_get_thread_times(&thread_req, &thread_reply);
    assert(!references && thread_reply.unix_pid == 51 && thread_reply.unix_tid == 53);
    assert(thread_reply.creation_time == 19 && thread_reply.exit_time == 23);

    allowed = 0;
    req_query_completion(&port_req, &port_reply);
    req_get_timer_info(&timer_req, &timer_reply);
    req_get_thread_times(&thread_req, &thread_reply);
    assert(denied == 3 && !references);
    allowed = TIMER_QUERY_STATE;
    timer_req.handle = 0;
    req_get_timer_info(&timer_req, &timer_reply);
    assert(denied == 4 && !references);
    puts("Wine direct objects: routing, framing, access checks, references and fresh reads passed");
    return 0;
}
