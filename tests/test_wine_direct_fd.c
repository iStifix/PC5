/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define WINE_INPROCESS_SERVER
#define __PROSPERO__ 1
#define write_gather_flush() ((void)0)
#define PS5_PARK_FILES
#define DECLSPEC_EXPORT
#define CDECL
#define DECL_HANDLER(name) static void do_##name(const struct name##_request *req, struct name##_reply *reply)
typedef unsigned int obj_handle_t, HANDLE;
typedef int NTSTATUS, LONG;
typedef uint64_t client_ptr_t;
enum { STATUS_INVALID_HANDLE = 1, STATUS_ACCESS_DENIED, STATUS_TOO_MANY_OPENED_FILES, STATUS_NO_MEMORY };
enum { FILE_READ_DATA = 1, FILE_WRITE_DATA = 2, FILE_APPEND_DATA = 4 };
enum { TERMINATED = 2, REQ_get_handle_fd = 7, PS5_LENT_FDS = 16384 };
enum { REQ_alloc_file_handle = 8, FILE_SHARE_READ = 1, FILE_SHARE_WRITE = 2 };
struct alloc_file_handle_request { unsigned access, attributes; int fd; };
struct alloc_file_handle_reply { struct { unsigned int error; } __header; obj_handle_t handle; };
enum server_fd_type { FD_TYPE_INVALID, FD_TYPE_FILE };
struct get_handle_fd_request { obj_handle_t handle; };
struct get_handle_fd_reply {
    struct { unsigned int error, reply_size; } __header;
    int type, cacheable;
    unsigned int access, options, loan;
};
struct thread {
    unsigned int error, ps5_last_req, ps5_last_req_time;
    int state, reply_fd, req_toread, reply_towrite, unix_pid;
    client_ptr_t teb;
    void *process, *req_data, *reply_data;
};
static struct thread thread = {.teb = 19, .reply_fd = 1, .error = 99}, *current;
static unsigned int global_error = 55, monotonic_time;
static int inprocess_direct_ok = 1, debug_level, inprocess_server_mutex, fd_cache_mutex;
static unsigned int sends, receives, returned, cached_errors;
static int queued = -1, cache = -1, active, refuse_loan, lose_message, refuse_cloexec;
static LONG ps5_lent_fds[PS5_LENT_FDS];
static void lock_server_for_client(void) { assert(!inprocess_server_mutex++); }
static void pthread_mutex_unlock(int *lock) { assert((*lock)-- == 1 && !active); }
static void ps5_mutex_server_reconcile(void) { assert(inprocess_server_mutex); }
static void ps5_mutex_server_begin(void) { assert(current && !active++); }
static void ps5_mutex_server_end(void) { assert(!current && active-- == 1); }
static struct thread *get_thread_from_id(unsigned tid) { return tid == 10 ? &thread : NULL; }
static void set_current_time(void) { ++monotonic_time; }
static void set_error(unsigned error) { current->error = error; }
static void file_set_error(void)
{
    if (errno == EBADF) set_error(STATUS_INVALID_HANDLE);
    else if (errno == EACCES) set_error(STATUS_ACCESS_DENIED);
    else {
        assert(errno == EMFILE || errno == ENFILE);
        set_error(STATUS_TOO_MANY_OPENED_FILES);
    }
}
static void clear_error(void) { set_error(0); }
static struct file { int fd; } imported = {-1};
static int sent_fd = -1, fail_create, fail_handle;
static unsigned sends_to_server;
static struct file *create_file_for_fd(int fd, unsigned access, unsigned sharing)
{
    assert(fd >= 0 && imported.fd == -1 && access == FILE_READ_DATA);
    assert(sharing == (FILE_SHARE_READ | FILE_SHARE_WRITE));
    if (fail_create) { close(fd); set_error(STATUS_NO_MEMORY); return NULL; }
    imported.fd = fd;
    return &imported;
}
static unsigned alloc_handle(void *process, struct file *obj, unsigned access, unsigned attrs)
{
    assert(process == thread.process && obj == &imported && access == FILE_READ_DATA && attrs == 2);
    if (fail_handle) { set_error(STATUS_ACCESS_DENIED); return 0; }
    return 20;
}
static void release_object(void *obj)
{
    assert(obj);
    if (obj == &imported && fail_handle) {
        assert(!close(imported.fd));
        imported.fd = -1;
    }
}
static int thread_get_inflight_fd(struct thread *t, int fd)
{
    assert(t == &thread && sent_fd >= 0 && fd != sent_fd);
    int copy = sent_fd;
    sent_fd = -1;
    return copy;
}

struct fd {
    int unix_fd, cacheable, ps5_file;
    unsigned int options;
    struct fd_ops { enum server_fd_type (*get_fd_type)(struct fd *); } *fd_ops;
};
static enum server_fd_type get_type(struct fd *fd) { assert(fd); return FD_TYPE_FILE; }
static struct fd_ops ops = {get_type};
static struct fd file = {.ps5_file = 1, .options = 17, .fd_ops = &ops};
static struct fd *get_handle_fd_obj(void *process, HANDLE h, unsigned int access)
{
    assert(process == thread.process && !access);
    if (h == 4) return &file;
    set_error(STATUS_INVALID_HANDLE);
    return NULL;
}
static int get_unix_fd(struct fd *fd) { return fd->unix_fd; }
static void ps5_set_file_cacheable(struct fd *fd) { assert(fd == &file); }
static unsigned get_handle_access(void *process, HANDLE h)
{
    assert(process == thread.process && h == 4);
    return FILE_READ_DATA;
}
static struct ps5_loan { unsigned int id; } loan;
static struct ps5_loan *ps5_lend_fd(struct fd *fd)
{
    assert(!loan.id && fd == &file);
    if (refuse_loan) return NULL;
    loan.id = returned + 1;
    return &loan;
}
static void ps5_return_loan(struct ps5_loan *p)
{
    assert(p == &loan && p->id);
    p->id = 0;
    returned++;
}
static int send_client_fd(void *process, int fd, HANDLE handle)
{
    assert(process == thread.process && handle == 4 && queued == -1);
    queued = dup(fd);
    assert(queued >= 0);
    sends++;
    return 0;
}

/* The PS5 path must also work on anonymous shared sections. */
static int client_fcntl(int fd, int operation, int arg)
{
    if (operation == F_DUPFD_CLOEXEC && refuse_cloexec == 3) return fd;
    if (operation == F_SETFD && refuse_cloexec == 2) {
        errno = EACCES;
        return -1;
    }
    if (operation == F_DUPFD_CLOEXEC && refuse_cloexec) {
        errno = EINVAL;
        return -1;
    }
    return fcntl(fd, operation, arg);
}
#define fcntl client_fcntl
#include "server.inc"
#undef fcntl

static int (*get_local_fd)(unsigned, client_ptr_t, obj_handle_t, struct get_handle_fd_reply *, int *);
static int (*alloc_local_handle)(unsigned, client_ptr_t, const struct alloc_file_handle_request *,
                                struct alloc_file_handle_reply *);
static sigset_t server_block_set;
static void wine_server_send_fd(int fd)
{
    assert(sent_fd == -1 && fd >= 0 && !inprocess_server_mutex);
    sent_fd = dup(fd);
    assert(sent_fd >= 0);
    sends_to_server++;
}
static struct thread_data { unsigned tid; } data = {10};
static struct thread_data *get_thread_data(void) { return &data; }
static client_ptr_t inprocess_teb(void) { return 19; }
static unsigned wine_server_obj_handle(HANDLE h) { return h; }
static HANDLE wine_server_ptr_handle(unsigned h) { return h; }
#define SERVER_START_REQ(name) do { struct name##_request request, *req = &request; \
    struct name##_reply response = {0}, *reply = &response;
#define SERVER_END_REQ } while(0)
static NTSTATUS pipe_request(struct get_handle_fd_request *req, struct get_handle_fd_reply *reply)
{
    current = &thread;
    unsigned saved = thread.error;
    clear_error();
    do_get_handle_fd(req, reply);
    reply->__header.error = thread.error;
    thread.error = saved;
    current = NULL;
    return reply->__header.error;
}
static NTSTATUS pipe_import(struct alloc_file_handle_request *req, struct alloc_file_handle_reply *reply)
{
    current = &thread;
    unsigned saved = thread.error;
    clear_error();
    do_alloc_file_handle(req, reply);
    reply->__header.error = thread.error;
    thread.error = saved;
    current = NULL;
    return reply->__header.error;
}
#define wine_server_call(req) _Generic((req), struct alloc_file_handle_request *: pipe_import, \
                                        default: pipe_request)(req, reply)
static int wine_server_receive_fd(obj_handle_t *handle)
{
    int fd = queued;
    assert(fd >= 0);
    queued = -1;
    *handle = 4;
    receives++;
    if (lose_message) { close(fd); return -1; }
    return fd;
}
#define InterlockedExchange(p,v) __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST)
static void ps5_give_back(unsigned id) { assert(id == loan.id); ps5_return_loan(&loan); }
static void server_enter_uninterrupted_section(int *mutex, sigset_t *s) { (void)s; assert(!(*mutex)++); }
static void server_leave_uninterrupted_section(int *mutex, sigset_t *s) { (void)s; assert((*mutex)-- == 1); }
static int get_cached_fd(HANDLE h, int *fd, enum server_fd_type *type, unsigned *access, unsigned *options)
{
    if (h != 4 || cache == -1) return STATUS_INVALID_HANDLE;
    *fd = cache;
    *access = FILE_READ_DATA;
    if (type) *type = FD_TYPE_FILE;
    if (options) *options = file.options;
    return 0;
}
static int add_fd_to_cache(HANDLE h, int fd, int type, unsigned access, unsigned options)
{
    assert(h == 4 && fd_cache_mutex && cache == -1);
    if (type == FD_TYPE_INVALID) { cached_errors++; return 1; }
    assert(access == FILE_READ_DATA && options == file.options);
    cache = fd;
    return 1;
}
typedef int BOOL;
enum { FALSE = 0, TRUE = 1 };
typedef uintptr_t ULONG_PTR;
typedef struct { unsigned ContextFlags; ULONG_PTR Rip; } CONTEXT;
enum { CONTEXT_CONTROL = 0x100001, CONTEXT_INTEGER = 0x100002 };
static unsigned bootstrap_tid = 10;
static int local_io_ready, context_error;
static struct syscall_frame { unsigned restore_flags; ULONG_PTR rip; } frame;
static void *pRtlUserThreadStart = (void *)0x1200;
#define GetCurrentThread() 0
static struct syscall_frame *get_syscall_frame(struct thread_data *t)
{
    assert(t == &data);
    return &frame;
}
static NTSTATUS NtSetContextThread(int self, CONTEXT *context)
{
    assert(!self);
    frame.restore_flags = context->ContextFlags & 1;
    frame.rip = context->Rip;
    return context_error;
}
static unsigned int server_call_transport(void *req, BOOL direct)
{
    assert(req);
    return direct;
}
#include "client.inc"

static int lookup(HANDLE h, unsigned access, int expected)
{
    int fd, needs_close;
    unsigned options;
    enum server_fd_type type;
    int result = server_get_unix_fd(h, access, &fd, &needs_close, &type, &options);
    assert(result == expected && !current && !fd_cache_mutex && !inprocess_server_mutex);
    assert(global_error == 55 && thread.error == 99 && sends == receives && queued == -1);
    if (!expected) {
        assert(type == FD_TYPE_FILE && options == file.options && fd >= 0 && fd != file.unix_fd);
        assert(needs_close == !file.cacheable);
    } else assert(fd == -1 && !loan.id);
    return fd;
}

static void check_import(int fd, NTSTATUS status, int expected_sends)
{
    HANDLE handle = 77;
    unsigned before = sends_to_server;
    assert(wine_server_fd_to_handle(fd, FILE_READ_DATA, 2, &handle) == status);
    assert(sends_to_server == before + expected_sends && sent_fd == -1);
    assert(!inprocess_server_mutex && !current && thread.error == 99 && global_error == 55);
    if (status) {
        assert(!handle && imported.fd == -1);
        return;
    }
    assert(handle == 20 && imported.fd >= 0 && imported.fd != fd);
    if (!expected_sends) assert(fcntl(imported.fd, F_GETFD) == FD_CLOEXEC);
    assert(lseek(imported.fd, 1, SEEK_SET) == 1 && lseek(fd, 0, SEEK_CUR) == 1);
    assert(!lseek(fd, 0, SEEK_SET));
    assert(!close(imported.fd));
    imported.fd = -1;
    assert(fcntl(fd, F_GETFD) >= 0);
}

/* The harness limits its own descriptor table to 64 entries. */
static void test_fd_pressure(void)
{
    int held[64], count = 0;
    while (count < 64) {
        int fd = dup(file.unix_fd);
        if (fd == -1) break;
        held[count++] = fd;
    }
    assert(count > 0 && count < 64 && errno == EMFILE);
    check_import(file.unix_fd, STATUS_TOO_MANY_OPENED_FILES, 0);
    lookup(4, FILE_READ_DATA, STATUS_TOO_MANY_OPENED_FILES);
    assert(!cached_errors && cache == -1 && sends == 4);
    while (count) assert(!close(held[--count]));
}

int main(void)
{
    char path[] = "/tmp/pc5-direct-fd-XXXXXX", byte;
    thread.unix_pid = getpid();
    file.unix_fd = mkstemp(path);
    assert(file.unix_fd >= 0 && !unlink(path));
    assert(write(file.unix_fd, "abc", 3) == 3 && !lseek(file.unix_fd, 0, SEEK_SET));
    sigemptyset(&server_block_set);
    sigaddset(&server_block_set, SIGUSR1);
    check_import(file.unix_fd, 0, 1);
    alloc_local_handle = pw_wineserver_alloc_file_handle_v1;
    get_local_fd = pw_wineserver_get_handle_fd_v1;
    check_import(file.unix_fd, 0, 1);
    server_put_unix_fd(lookup(4, FILE_READ_DATA, 0));
    assert(sends == 1 && returned == 1);
    assert(!server_call_view(&file, 0) && !server_call_view(&file, 1));
    CONTEXT context = {CONTEXT_CONTROL | CONTEXT_INTEGER, 0x1200};
    prepare_initial_frame(&context);
    assert(frame.rip == context.Rip && (frame.restore_flags & 3) == 3);
    assert(!local_io_enabled() && "initial frame precedes LdrInitializeThunk");
    check_import(file.unix_fd, 0, 1);
    assert(!server_call_view(&file, 0));
    data.tid++;
    assert(!signal_set_full_context(&context) && !local_io_enabled());
    data.tid--;
    context.Rip++;
    assert(!signal_set_full_context(&context) && !local_io_enabled());
    context.Rip--;
    context.ContextFlags = CONTEXT_INTEGER;
    assert(!signal_set_full_context(&context) && !local_io_enabled());
    context.ContextFlags |= CONTEXT_CONTROL;
    context_error = 1;
    assert(signal_set_full_context(&context) && !local_io_enabled());
    context_error = 0;
    assert(!signal_set_full_context(&context) && local_io_enabled());
    assert(server_call_view(&file, 0) && !server_call_view(&file, 1));
    sends = receives = returned = 0;
    get_local_fd = NULL;
    check_import(file.unix_fd, 0, 0);
    check_import(-1, STATUS_INVALID_HANDLE, 0);
    refuse_cloexec = 2;
    check_import(file.unix_fd, STATUS_ACCESS_DENIED, 0);
    refuse_cloexec = 0;
    thread.unix_pid++;
    check_import(file.unix_fd, 0, 1);
    thread.unix_pid--;
    fail_create = 1;
    check_import(file.unix_fd, STATUS_NO_MEMORY, 0);
    fail_create = 0;
    fail_handle = 1;
    check_import(file.unix_fd, STATUS_ACCESS_DENIED, 0);
    fail_handle = 0;
    /* Missing export and local refusal both use the ordinary server handler. */
    server_put_unix_fd(lookup(4, FILE_READ_DATA, 0));
    assert(sends == 1 && returned == 1);
    get_local_fd = pw_wineserver_get_handle_fd_v1;
    thread.unix_pid++;
    server_put_unix_fd(lookup(4, FILE_READ_DATA, 0));
    thread.unix_pid--;
    inprocess_direct_ok = 0;
    server_put_unix_fd(lookup(4, FILE_READ_DATA, 0));
    inprocess_direct_ok = 1;
    thread.teb++;
    lose_message = 1;
    lookup(4, FILE_READ_DATA, STATUS_TOO_MANY_OPENED_FILES);
    lose_message = 0;
    thread.teb--;
    assert(sends == 4 && returned == 4);
    lookup(8, FILE_READ_DATA, STATUS_INVALID_HANDLE);
    refuse_loan = 1;
    lookup(4, FILE_READ_DATA, STATUS_NO_MEMORY);
    refuse_loan = 0;
    test_fd_pressure();
    lookup(4, FILE_APPEND_DATA, STATUS_ACCESS_DENIED);
    assert(returned == 6);
    for (unsigned i = 0; i < 4096; ++i) {
        refuse_cloexec = i & 1;
        int fd = lookup(4, FILE_READ_DATA, 0);
        assert(loan.id && fcntl(fd, F_GETFD) == FD_CLOEXEC);
        if (!i) assert(read(fd, &byte, 1) == 1 && byte == 'a');
        server_put_unix_fd(fd);
        assert(!loan.id && fcntl(fd, F_GETFD) == -1 && errno == EBADF);
    }
    assert(returned == 4102 && read(file.unix_fd, &byte, 1) == 1 && byte == 'b');
    for (size_t size = 4096; size <= 2097152; size *= 512) {
        int shared = memfd_create("pc5-shared", MFD_CLOEXEC);
        assert(shared >= 0 && !ftruncate(shared, size));
        refuse_cloexec = 3;
        int copy = duplicate_client_fd(shared);
        assert(copy >= 0 && copy != shared && fcntl(copy, F_GETFD) == FD_CLOEXEC);
        unsigned char *view = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, copy, 0);
        assert(view != MAP_FAILED && !close(copy));
        view[size - 1] = 0x45;
        assert(pread(shared, &byte, 1, size - 1) == 1 && byte == 0x45);
        assert(!munmap(view, size) && !close(shared));
    }
    refuse_cloexec = 0;
    file.cacheable = 1;
    test_fd_pressure();
    int fd = lookup(4, FILE_READ_DATA, 0);
    assert(cache == fd && !loan.id && sends == 4);
    lookup(4, FILE_WRITE_DATA, STATUS_ACCESS_DENIED);
    assert(fd == lookup(4, FILE_READ_DATA, 0));
    assert(!close(file.unix_fd) && read(fd, &byte, 1) == 1 && byte == 'c');
    assert(!close(fd));
    puts("Wine direct FD: 4096 loans, shared offset, independent close, cache, access, EMFILE and peer fallback passed");
}
