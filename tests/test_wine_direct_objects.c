/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "list.inc"
#define __PROSPERO__ 1
#define PS5_PARK_FILES 1

typedef uint32_t obj_handle_t;
typedef int64_t timeout_t, abstime_t;
struct request_header { unsigned int req, request_size, reply_size; };
struct reply_header { unsigned int error, reply_size; };
enum { SECTION_QUERY = 1 };
struct __server_request_info {
    struct {
        union {
            struct request_header request_header;
            struct { struct request_header header; unsigned handle, access; } get_mapping_info_request;
        } req;
    } u;
    unsigned int data_count;
};

#define DECL_HANDLER(name) static void req_##name(const struct name##_request *req, \
    struct name##_reply *reply __attribute__((unused)))
enum { TIMER_QUERY_STATE = 1, IO_COMPLETION_QUERY_STATE = 2, THREAD_QUERY_LIMITED_INFORMATION = 4 };
static struct timer {
    int64_t when;
    int signaled, manual;
    unsigned period;
    uint64_t callback, arg;
    struct thread *thread;
    void *timeout, *sync;
    struct { int marker; } obj;
} timer = { .when = INT64_C(0x100000002), .signaled = 1 };
static struct completion { unsigned depth; } completion = {329};
static struct thread { int64_t creation_time, exit_time; int unix_pid, unix_tid; } thread = {19, 23, 51, 53};
static struct { int process; } client = {3}, *current = &client;
static int timer_ops, references, denied, timer_refs;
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
    if (obj == current) { ++timer_refs; return obj; }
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
    if (object == current) { assert(--timer_refs == 0); return; }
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

enum { TIMER_MODIFY_STATE = 8, APC_USER = 1 };
#define TIMEOUT_INFINITE INT64_MAX
#define max(a,b) ((a) > (b) ? (a) : (b))
static timeout_t current_time = 20000, monotonic_time = 5000, inprocess_sleep_until;
static int inprocess_wake_fd, timer_reset, cancelled;
static void inprocess_timeout_added(abstime_t when);
static void timer_callback(void *ctx) { (void)ctx; assert(0); }
static void *add_timeout_user(timeout_t expire, void (*callback)(void *), void *ctx)
{
    assert(callback == timer_callback && ctx == &timer);
    inprocess_timeout_added(expire <= 0 ? expire - monotonic_time : expire);
    return &timer;
}
static void remove_timeout_user(void *to) { assert(to == &timer); }
static void reset_sync(void *sync) { assert(sync == timer.sync); ++timer_reset; }
static void thread_cancel_apc(struct thread *t, void *obj, int kind)
{
    assert((void *)t == (void *)current && obj == &timer.obj && kind == APC_USER);
    ++cancelled;
}

static unsigned wake_attempts;
static int next_error;
static ssize_t wake_write(int fd, const void *data, size_t size)
{
    ++wake_attempts;
    if (next_error) {
        errno = next_error;
        next_error = 0;
        return -1;
    }
    return write(fd, data, size);
}
#define write wake_write
#include "queries.inc"
#undef write

static void test_timer_delivery(void)
{
    int pipefd[2];
    char byte;
    struct set_timer_request set = { .handle = 4, .period = 16, .expire = -100,
                                     .callback = 0x123456789, .arg = 0xaaaaaaaa11111111 };
    struct set_timer_reply armed = {0};
    struct cancel_timer_request cancel = { .handle = 4 };
    struct cancel_timer_reply stopped = {0};
    assert(!pipe(pipefd));
    inprocess_wake_fd = pipefd[1];
    inprocess_sleep_until = 6000;
    allowed = TIMER_QUERY_STATE;
    req_set_timer(&set, &armed);
    assert(!timer.timeout && !timer_refs && !references);
    allowed = TIMER_MODIFY_STATE;
    next_error = EINTR;
    errno = EBUSY;
    req_set_timer(&set, &armed);
    assert(wake_attempts == 2 && errno == EBUSY);
    assert(armed.signaled && timer.when == -5100 && timer.period == 16);
    assert(timer.callback == set.callback && timer.arg == set.arg && timer_refs == 1);
    assert(!inprocess_sleep_until && read(pipefd[0], &byte, 1) == 1 && !byte);
    inprocess_sleep_until = 6000;
    timer.manual = 1;
    set.expire = 22000;
    req_set_timer(&set, &armed);
    assert(timer_reset == 1 && !timer.period && !timer.signaled && timer.when == 22000);
    assert(cancelled == 1 && timer_refs == 1 && inprocess_sleep_until == 6000);
    req_cancel_timer(&cancel, &stopped);
    assert(!stopped.signaled && !timer.timeout && !timer.thread && !timer_refs && cancelled == 2);
    req_cancel_timer(&cancel, &stopped);
    assert(!references && cancelled == 2);
    next_error = EIO;
    inprocess_timeout_added(-5020);
    assert(wake_attempts == 3 && inprocess_sleep_until == 6000);
    next_error = EAGAIN;
    inprocess_timeout_added(-5021);
    assert(wake_attempts == 4 && !inprocess_sleep_until);
    inprocess_timeout_added(-5001);
    assert(wake_attempts == 4);
    inprocess_sleep_until = 6000;
    inprocess_wake_fd = -1;
    inprocess_timeout_added(-5001);
    assert(wake_attempts == 4 && inprocess_sleep_until == 6000);
    close(pipefd[1]);
    assert(read(pipefd[0], &byte, 1) == 0);
    close(pipefd[0]);
}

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
        REQ_map_view, REQ_unmap_view, REQ_release_fd_loan, REQ_set_timer, REQ_cancel_timer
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
    test_timer_delivery();
    puts("Wine direct objects: routing, framing, access checks, references and fresh reads passed");
    return 0;
}
