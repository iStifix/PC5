/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "list.inc"
#define __PROSPERO__ 1
#define PS5_PARK_FILES 1

typedef uint32_t obj_handle_t;
typedef int64_t timeout_t, abstime_t;
struct request_header { unsigned int req, request_size, reply_size; };
struct reply_header { unsigned int error, reply_size; };
struct __server_request_info {
    struct { struct { struct request_header request_header; } req; } u;
    unsigned int data_count;
};

#define DECL_HANDLER(name) static void req_##name(const struct name##_request *req, \
    struct name##_reply *reply __attribute__((unused)))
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

static void release_object(void *object);

/* Views retain their backing objects after the mapping handle is released.
 * Drive Wine's handlers with a one-view table and observable final releases. */
typedef uint64_t client_ptr_t, mem_size_t, file_pos_t;
enum { SEC_IMAGE = 1, STATUS_INVALID_PARAMETER = 10, STATUS_ACCESS_DENIED,
       STATUS_NO_MEMORY, STATUS_NOT_MAPPED_VIEW, DbgUnloadDllStateChange };
struct fd { int refs, ps5_loans, removable; };
struct ranges { int refs; };
struct ps5_dmem_backing { int refs; };
struct memory_view {
    client_ptr_t base, size, start;
    unsigned flags, namelen;
    struct fd *fd;
    struct ranges *committed;
    struct ps5_dmem_backing *dmem;
    void *shared;
};
struct mapping {
    unsigned flags, growable;
    mem_size_t size;
    struct fd *fd;
    struct ranges *committed;
    struct ps5_dmem_backing *dmem;
};
static struct fd backing;
static struct ranges committed;
static struct ps5_dmem_backing dmem;
static struct mapping mapping = {0, 0, 8192, &backing, &committed, &dmem};
static struct memory_view *mapped;
static unsigned error, deny_alloc, debug_callbacks, final_fd_release;
static const mem_size_t page_mask = 4095;
#define round_size(s,m) (((s) + (m)) & ~(m))
#define is_fd_removable(fd) ((fd)->removable)
static void set_error(unsigned status) { error = status; }
static void *grab_object(void *obj)
{
    if (obj == &backing) ++backing.refs;
    else if (obj == &committed) ++committed.refs;
    else { assert(obj == &dmem); ++dmem.refs; }
    return obj;
}
static void *mem_alloc(size_t size)
{
    if (!deny_alloc) return malloc(size);
    set_error(STATUS_NO_MEMORY);
    return NULL;
}
static struct mapping *get_mapping_obj(int process, unsigned handle, unsigned access)
{
    assert(process == current->process);
    struct mapping *obj = resolve(handle, access, &mapping);
    if (!obj) set_error(STATUS_ACCESS_DENIED);
    return obj;
}
static int is_valid_view_addr(int process, client_ptr_t base, mem_size_t size)
{
    assert(process == current->process);
    return !mapped && size && !(base & page_mask) && base + size > base;
}
static void add_process_view(void *owner, struct memory_view *view)
{
    assert(owner == current && !mapped);
    mapped = view;
}
static struct memory_view *find_mapped_view(int process, client_ptr_t base)
{
    assert(process == current->process);
    if (mapped && mapped->base == base) return mapped;
    set_error(STATUS_NOT_MAPPED_VIEW);
    return NULL;
}
static void generate_dll_event(void *owner, int code, struct memory_view *view)
{
    assert(owner == current && code == DbgUnloadDllStateChange && view == mapped);
    if (view->flags & SEC_IMAGE) ++debug_callbacks;
}
static void free_memory_view(int process, struct memory_view *view)
{
    assert(process == current->process && mapped == view);
    if (view->fd) release_object(view->fd);
    if (view->committed) release_object(view->committed);
    if (view->dmem) release_object(view->dmem);
    free(view);
    mapped = NULL;
}

static void release_object(void *object)
{
    if (object == &backing) {
        assert(backing.refs > 0);
        if (!--backing.refs) ++final_fd_release;
        return;
    }
    if (object == &committed) { assert(--committed.refs >= 0); return; }
    if (object == &dmem) { assert(--dmem.refs >= 0); return; }
    assert(references == 1 && (object == &timer || object == &completion || object == &thread ||
                               object == &mapping));
    --references;
}

#include "queries.inc"

static void test_views(void)
{
    struct map_view_request req = {.mapping = 4, .access = 7, .base = 0x100000000ull, .size = 4096};
    struct map_view_reply reply;
    struct unmap_view_request unmap = {.base = req.base};
    struct unmap_view_reply done;
    allowed = 7;
    mapping.flags = SEC_IMAGE;
    req_map_view(&req, &reply);
    assert(error == STATUS_INVALID_PARAMETER && !references && !mapped);
    mapping.flags = 0;
    req.start = 8191;
    req_map_view(&req, &reply);
    assert(error == STATUS_INVALID_PARAMETER && !references && !mapped);
    req.start = 0;
    req.access = 3;
    req_map_view(&req, &reply);
    assert(error == STATUS_ACCESS_DENIED && !references && !mapped);
    req.access = 7;
    deny_alloc = 1;
    req_map_view(&req, &reply);
    assert(error == STATUS_NO_MEMORY && !references && !mapped);
    deny_alloc = error = 0;
    req_map_view(&req, &reply);
    assert(!error && !references && mapped && mapped->base == req.base);
    assert(backing.refs == 1 && committed.refs == 1 && dmem.refs == 1);
    req_map_view(&req, &reply);
    assert(error == STATUS_INVALID_PARAMETER && backing.refs == 1);
    error = 0;
    req_unmap_view(&unmap, &done);
    assert(!error && !mapped && !backing.refs && !committed.refs && !dmem.refs);
    assert(final_fd_release == 1 && !debug_callbacks);
    req_unmap_view(&unmap, &done);
    assert(error == STATUS_NOT_MAPPED_VIEW && final_fd_release == 1);
}

static void test_loan_return(void)
{
    struct release_fd_loan_request req = {.loan = 41};
    struct release_fd_loan_reply reply;
    struct ps5_loan loan = {.id = 42, .fd = &backing};
    backing.ps5_loans = backing.refs = 1;
    unsigned before = final_fd_release;
    list_add_tail(&ps5_loans_out, &loan.entry);
    req_release_fd_loan(&req, &reply);
    assert(backing.ps5_loans == 1 && backing.refs == 1);
    req.loan = 42;
    req_release_fd_loan(&req, &reply);
    assert(!backing.ps5_loans && !backing.refs && final_fd_release == before + 1);
    assert(!loan.fd && ps5_idle_count == 1 && list_empty(&ps5_loans_out));
    req_release_fd_loan(&req, &reply);
    assert(final_fd_release == before + 1 && ps5_idle_count == 1);
    list_remove(&loan.entry);
    --ps5_idle_count;
}

int main(void)
{
    const enum request queries[] = {
        REQ_get_timer_info, REQ_query_completion, REQ_get_thread_times,
        REQ_get_thread_info, REQ_get_process_info, REQ_get_image_map_address,
        REQ_add_mapping_committed_range, REQ_add_completion, REQ_remove_completion,
        REQ_get_thread_completion, REQ_get_apc_result,
        REQ_map_view, REQ_unmap_view, REQ_release_fd_loan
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
    assert(!is_direct_request(REQ_alloc_file_handle, &info));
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
    test_views();
    test_loan_return();
    puts("Wine direct objects: routing, framing, access checks, references and fresh reads passed");
    return 0;
}
