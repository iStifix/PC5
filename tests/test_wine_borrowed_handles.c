/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

typedef uint32_t obj_handle_t;
struct object_ops { unsigned int type; };
struct object {
    const struct object_ops *ops;
    unsigned int refcount, handle_count;
};
struct handle_entry { struct object *ptr; unsigned int access; };
struct handle_table { int last; struct handle_entry *entries; };
struct process { struct object obj; struct handle_table *handles; struct object *token; };
struct thread { struct object obj; struct process *process; struct object *token; };
static struct thread *current;
static struct handle_table *global_table;
#define RESERVED_ALL 0xc0000000u
#define GLOBAL_BIT 0x40000000u
#define handle_is_global(h) (((h) & GLOBAL_BIT) != 0)
#define handle_global_to_local(h) ((h) & ~GLOBAL_BIT)
#define handle_to_index(h) ((int)((h) >> 2) - 1)
#define STATUS_INVALID_HANDLE 1
#define STATUS_OBJECT_TYPE_MISMATCH 2
#define STATUS_ACCESS_DENIED 3
#define STATUS_NOT_SAME_OBJECT 4
#define CURRENT_PROCESS ((obj_handle_t)-1)
#define CURRENT_THREAD ((obj_handle_t)-2)
#define CURRENT_PROCESS_TOKEN ((obj_handle_t)-4)
#define CURRENT_THREAD_TOKEN ((obj_handle_t)-5)
#define CURRENT_THREAD_EFFECTIVE_TOKEN ((obj_handle_t)-6)
static int error;
static void set_error(int status) { error = status; }
static struct object *thread_get_impersonation_token(struct thread *thread)
{
    return thread->token ? thread->token : thread->process->token;
}

struct request { obj_handle_t first, second, handle; };
struct reply { unsigned int access, ref_count, handle_count; };
#define DECL_HANDLER(name) static __attribute__((noinline)) void name( \
    const struct request *req, struct reply *reply __attribute__((unused)))

/* Mirror the ordinary inter-unit calls. An unexpected zero count would
 * destroy a live fixture and fail the test. */
static __attribute__((noinline)) struct object *grab_object(struct object *obj)
{
    ++obj->refcount;
    return obj;
}
static __attribute__((noinline,unused)) void release_object(struct object *obj)
{
    assert(obj->refcount > 1);
    --obj->refcount;
}

#include "server.inc"

static int compare(obj_handle_t first, obj_handle_t second)
{
    const struct request req = { .first = first, .second = second };
    error = 0;
    compare_objects(&req, NULL);
    return error;
}

static void check_snapshot(obj_handle_t handle, unsigned int access, struct object *obj)
{
    const struct request req = { .handle = handle };
    struct reply reply = {0};
    unsigned int refs = obj->refcount;
    error = 0;
    get_object_info(&req, &reply);
    assert(!error && reply.access == access);
    assert(reply.ref_count == refs + 1 && reply.handle_count == obj->handle_count);
    assert(obj->refcount == refs);
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    assert(!clock_gettime(CLOCK_MONOTONIC, &ts));
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static void bench(void)
{
    static const struct { obj_handle_t second; int expected; } modes[] = {
        {8, 0}, {4, 0}, {12, STATUS_NOT_SAME_OBJECT}, {16, STATUS_INVALID_HANDLE}
    };
    const unsigned int rounds = 1200000;
    for (unsigned int mode = 0; mode < sizeof(modes) / sizeof(modes[0]); ++mode) {
        unsigned int matches = 0;
        uint64_t start = now_ns();
        for (unsigned int i = 0; i < rounds; ++i) {
            obj_handle_t tag = i & 3;
            matches += compare(4 | tag, modes[mode].second | tag) == modes[mode].expected;
        }
        uint64_t time = now_ns() - start;
        assert(matches == rounds);
        printf("%.3f ", (double)time / rounds);
    }
    unsigned int sum = 0;
    uint64_t start = now_ns();
    for (unsigned int i = 0; i < rounds; ++i) {
        const struct request req = { .handle = 4 | (i & 3) };
        struct reply result = {0};
        get_object_info(&req, &result);
        sum += result.access + result.ref_count;
    }
    uint64_t time = now_ns() - start;
    assert(sum == rounds * (7 + 3));
    printf("%.3f\n", (double)time / rounds);
}

int main(int argc, char **argv)
{
    struct object first = {NULL, 2, 2}, other = {NULL, 1, 1};
    struct object process_token = {NULL, 1, 0}, thread_token = {NULL, 1, 0};
    struct handle_entry entries[] = {
        {&first, 7 | RESERVED_ALL}, {&first, 0}, {&other, 1}, {NULL, 0}
    };
    struct handle_table table = {3, entries};
    struct process process = {{NULL, 1, 0}, &table, &process_token};
    struct thread thread = {{NULL, 1, 0}, &process, &thread_token};
    current = &thread;
#ifdef HAVE_SELF_HANDLE
    assert(ps5_is_self_process_handle(CURRENT_PROCESS, 0xffffffffu));
    assert(ps5_is_self_process_handle(0x7fffffffu, 8));
    assert(!ps5_is_self_process_handle(CURRENT_THREAD, 8));
    assert(!ps5_is_self_process_handle(CURRENT_PROCESS_TOKEN, 8));
    assert(!ps5_is_self_process_handle(0, 8));
    struct handle_entry saved = entries[0];
    entries[0] = (struct handle_entry){&process.obj, 8};
    assert(ps5_is_self_process_handle(4, 8));
    assert(ps5_is_self_process_handle(5, 8));
    assert(!ps5_is_self_process_handle(4, 10));
    entries[0].ptr = NULL;
    assert(!ps5_is_self_process_handle(4, 8));
    entries[0].ptr = &other;
    assert(!ps5_is_self_process_handle(4, 8));
    entries[0] = saved;
    assert(process.obj.refcount == 1 && !error);
#endif
    global_table = &table;
    if (argc == 2 && !strcmp(argv[1], "--bench")) {
        bench();
        return 0;
    }
    assert(!compare(4, 8) && !compare(4, 7));
    assert(!compare(4, GLOBAL_BIT | 8));
    assert(compare(4, 12) == STATUS_NOT_SAME_OBJECT);
    assert(compare(0, 0) == STATUS_INVALID_HANDLE);
    assert(compare(16, 16) == STATUS_INVALID_HANDLE);
    assert(compare(16, 4) == STATUS_INVALID_HANDLE);
    assert(compare(4, 20) == STATUS_INVALID_HANDLE);
    assert(!compare(CURRENT_PROCESS, CURRENT_PROCESS));
    assert(!compare(CURRENT_PROCESS, 0x7fffffffu));
    assert(!compare(CURRENT_THREAD, CURRENT_THREAD));
    assert(compare(CURRENT_PROCESS, CURRENT_THREAD) == STATUS_NOT_SAME_OBJECT);
    assert(!compare(CURRENT_THREAD_TOKEN, CURRENT_THREAD_EFFECTIVE_TOKEN));
    thread.token = NULL;
    assert(!compare(CURRENT_PROCESS_TOKEN, CURRENT_THREAD_EFFECTIVE_TOKEN));
    assert(compare(CURRENT_THREAD_TOKEN, CURRENT_THREAD_TOKEN) == STATUS_INVALID_HANDLE);
    check_snapshot(4, 7, &first);
    check_snapshot(8, 0, &first);
    check_snapshot(CURRENT_PROCESS, ~RESERVED_ALL, &process.obj);
    assert(!get_handle_obj(&process, 8, 1, NULL) && error == STATUS_ACCESS_DENIED);
    struct object_ops mismatch = {1};
    assert(!get_handle_obj(&process, 4, 0, &mismatch) && error == STATUS_OBJECT_TYPE_MISMATCH);
    assert(first.refcount == 2 && other.refcount == 1);
    /* The server serializes close, reuse and scalar queries. A request
     * must resolve the current table even if the number is identical. */
    entries[0].ptr = NULL;
    --first.refcount;
    --first.handle_count;
    assert(compare(4, 8) == STATUS_INVALID_HANDLE);
    assert(compare(4, 4) == STATUS_INVALID_HANDLE);
    entries[0] = (struct handle_entry){&other, 17};
    ++other.refcount;
    ++other.handle_count;
    assert(compare(4, 8) == STATUS_NOT_SAME_OBJECT);
    assert(!compare(4, 12));
    check_snapshot(4, 17, &other);
    assert(first.refcount == 1 && other.refcount == 2);
    puts("Handle comparison, invalid handles, aliases, permissions, pseudo handles and close/reuse passed");
    return 0;
}
