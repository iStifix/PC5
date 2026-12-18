/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "wine/ps5_mutex_backend.h"
#include "wine/ps5_sync_backend.h"

typedef uint32_t obj_handle_t;
struct object_ops { int id; };
struct object {
    const struct object_ops *ops;
    unsigned int refs, handle_count;
    const char *name;
};
struct handle_entry { struct object *ptr; unsigned int access; };
struct handle_table { int last; struct handle_entry *entries; };
struct process { struct object obj; struct handle_table *handles; struct object *token; };
struct thread {
    struct object obj;
    struct process *process;
    struct object *token;
    uint64_t teb;
    unsigned int state, error, ps5_mutex_token;
    int reply_fd, req_toread, reply_towrite, req_data, reply_data;
};
struct mutex { struct object obj; int fast_eligible; struct object *sync; };
struct mutex_sync {
    struct object obj;
    int fast_disabled;
    struct thread *owner;
    struct ps5_mutex_cell *fast;
};
struct ps5_mutex_cell {
    struct pw_mutex_word word;
    struct mutex_sync *sync;
    struct process *process;
    int active_entry;
};

static const struct object_ops mutex_ops = {1}, mutex_sync_ops = {2}, event_ops = {3}, semaphore_ops = {4};
static struct handle_table *global_table;
static struct thread *current, *caller;
static pthread_mutex_t inprocess_server_mutex = PTHREAD_MUTEX_INITIALIZER;
static unsigned int global_error, lookups;
static int inprocess_direct_ok = 1, debug_level, deny_token, deny_allocation;
static struct pw_sync_word sync_word;
#define RESERVED_ALL (3u << 26)
#define handle_is_global(h) (((h) ^ 0x544a4defu) <= 0x03fffffcu)
#define handle_global_to_local(h) ((h) ^ 0x544a4defu)
#define handle_to_index(h) ((int)((h) >> 2) - 1)
enum { STATUS_INVALID_HANDLE = 1, STATUS_OBJECT_TYPE_MISMATCH, STATUS_ACCESS_DENIED, TERMINATED };
static void set_error(int error) { current->error = error; }
static void clear_error(void) { current->error = 0; }
static struct object *thread_get_impersonation_token(struct thread *thread)
{
    return thread->token ? thread->token : thread->process->token;
}

static __attribute__((noinline)) struct object *grab_object(void *ptr)
{
    struct object *obj = ptr;
    assert(obj->refs);
    ++obj->refs;
    return obj;
}

static __attribute__((noinline)) void release_object(void *ptr)
{
    struct object *obj = ptr;
    assert(obj->refs);
    --obj->refs;
}

static int alloc_cell(void **out, size_t alignment, size_t size)
{
    return deny_allocation || posix_memalign(out, alignment, size);
}

#define posix_memalign alloc_cell
static unsigned int ps5_mutex_thread_token(struct thread *thread)
{
    if (deny_token) return 0;
    return thread->ps5_mutex_token = 123;
}
static struct thread *get_thread_from_id(uint32_t tid)
{
    return tid == 4 ? (struct thread *)grab_object(caller) : NULL;
}
static int thread_can_fast_mutex(struct thread *thread) { return thread == caller; }
#define list_add_tail(list, entry) ((void)(entry))
#define ps5_mutex_queue_publish(cell) ((void)(cell))
#define ps5_mutex_server_begin() ((void)0)
#define ps5_mutex_server_end() ((void)0)
#define ps5_mutex_server_reconcile() ((void)0)

/* Keep the real handle lookup and dispatcher. Model only the event and
 * semaphore constructors, including transient allocation failure. */
static int prepare(struct object *obj, const struct object_ops *ops, struct pw_sync_word **word)
{
    if (obj->ops != ops) return 0;
    if (deny_allocation) return -1;
    *word = &sync_word;
    return 1;
}
#define ps5_get_event_word(thread, obj, word) prepare(obj, &event_ops, word)
#define ps5_get_semaphore_word(thread, obj, word) prepare(obj, &semaphore_ops, word)
#include "shared.inc"

static unsigned int check_sync(obj_handle_t handle, int expected, unsigned int rights)
{
    struct pw_sync_word *word = NULL;
    unsigned int access = 999;
    current = NULL;
    caller->error = 71;
    global_error = 72;
    lookups = 0;
    assert(get_shared_sync_word(PW_SYNC_BACKEND_VERSION, 4, caller->teb, handle, &word, &access) == expected);
    assert(!current && caller->error == 71 && global_error == 72 && caller->obj.refs == 1);
    if (expected == PW_SYNC_LOOKUP_READY) {
        assert(word == &sync_word && access == rights);
    } else assert(!word && access == 999);
    return lookups;
}

static unsigned int check_mutex(obj_handle_t handle, int expected, unsigned int rights)
{
    struct pw_mutex_word *word = NULL;
    unsigned int token = 999, access = 999;
    current = caller;
    lookups = 0;
    assert(ps5_describe_mutex_word(caller, handle, &word, &token, &access) == expected);
    if (expected == PW_MUTEX_LOOKUP_READY) {
        assert(word && token == 123 && access == rights);
    } else assert(!word && token == 999 && access == 999);
    current = NULL;
    return lookups;
}

static uint64_t now(void)
{
    struct timespec ts;
    assert(!clock_gettime(CLOCK_MONOTONIC, &ts));
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static void bench(void)
{
    const unsigned int rounds = 800000;
    for (unsigned int mode = 0; mode < 3; ++mode) {
        uint64_t start = now();
        for (unsigned int i = 0; i < rounds; ++i) {
            if (!mode) check_mutex(4 | (i & 3), PW_MUTEX_LOOKUP_READY, 5);
            else check_sync((mode * 4 + 4) | (i & 3), PW_SYNC_LOOKUP_READY, mode);
        }
        printf("%.3f ", (double)(now() - start) / rounds);
    }
    putchar('\n');
}

int main(int argc, char **argv)
{
    struct mutex_sync sync = { .obj = { .ops = &mutex_sync_ops, .refs = 1 } };
    struct mutex mutex = { .obj = {&mutex_ops, 1, 1, NULL}, .fast_eligible = 1, .sync = &sync.obj };
    struct object event = {&event_ops, 1, 1, NULL}, sem = {&semaphore_ops, 1, 1, NULL};
    struct handle_entry entries[] = {{&mutex.obj, 5 | RESERVED_ALL}, {&event, 1}, {&sem, 2}};
    struct handle_table table = {2, entries};
    struct process proc = {.obj.refs = 1, .handles = &table};
    struct thread thread = {.obj.refs = 1, .process = &proc, .teb = 77, .reply_fd = 1};
    caller = &thread;
    global_table = &table;
    assert(check_mutex(16, PW_MUTEX_LOOKUP_RETRY, 0) == COUNT_LOOKUPS);
    assert(check_mutex(8, PW_MUTEX_LOOKUP_NEGATIVE, 0) == COUNT_LOOKUPS);
    assert(check_sync(4, PW_SYNC_LOOKUP_NEGATIVE, 0) == COUNT_LOOKUPS);
    check_mutex(UINT32_MAX, PW_MUTEX_LOOKUP_NEGATIVE, 0);
    check_sync(UINT32_MAX - 1, PW_SYNC_LOOKUP_NEGATIVE, 0);
    deny_token = 1;
    check_mutex(4, PW_MUTEX_LOOKUP_RETRY, 0);
    deny_token = 0;
    deny_allocation = 1;
    check_mutex(4, PW_MUTEX_LOOKUP_RETRY, 0);
    check_sync(8, PW_SYNC_LOOKUP_RETRY, 0);
    assert(!sync.fast && sync.obj.refs == 1 && proc.obj.refs == 1);
    deny_allocation = 0;
    mutex.fast_eligible = 0;
    check_mutex(4, PW_MUTEX_LOOKUP_NEGATIVE, 0);
    mutex.fast_eligible = 1;
    struct process foreign = { .obj.refs = 1 };
    struct thread owner = { .process = &foreign };
    sync.owner = &owner;
    check_mutex(4, PW_MUTEX_LOOKUP_RETRY, 0);
    sync.owner = NULL;
    sync.fast_disabled = 1;
    check_mutex(4, PW_MUTEX_LOOKUP_NEGATIVE, 0);
    sync.fast_disabled = 0;
    mutex.obj.handle_count = 2;
    check_mutex(4, PW_MUTEX_LOOKUP_NEGATIVE, 0);
    mutex.obj.handle_count = 1;
    mutex.obj.name = "named";
    check_mutex(4, PW_MUTEX_LOOKUP_NEGATIVE, 0);
    mutex.obj.name = NULL;
    assert(!sync.fast && sync.obj.refs == 1 && proc.obj.refs == 1);
    unsigned int probes = check_mutex(4, PW_MUTEX_LOOKUP_READY, 5);
    assert(probes == COUNT_LOOKUPS * (SNAPSHOT ? 1u : 3u));
    assert(sync.fast && sync.fast->sync == &sync && sync.fast->process == &proc);
    assert(sync.obj.refs == 2 && proc.obj.refs == 2 && mutex.obj.refs == 1);
    assert(check_mutex(7, PW_MUTEX_LOOKUP_READY, 5) == probes);
    unsigned int reads = check_sync(8, PW_SYNC_LOOKUP_READY, 1);
    assert(reads == COUNT_LOOKUPS * (SNAPSHOT ? 1u : 2u));
    assert(check_sync(12, PW_SYNC_LOOKUP_READY, 2) == reads);
    assert(check_sync(8 ^ 0x544a4defu, PW_SYNC_LOOKUP_READY, 1) == reads);
    assert(sem.refs == 1 && event.refs == 1);
    if (argc == 2 && !strcmp(argv[1], "--bench")) bench();
    else printf("Table reads mutex=%u event=%u semaphore=%u\n", probes, reads, reads);
    entries[0].ptr = NULL;
    check_mutex(4, PW_MUTEX_LOOKUP_RETRY, 0);
    entries[0] = (struct handle_entry){&sem, 11};
    check_mutex(4, PW_MUTEX_LOOKUP_NEGATIVE, 0);
    check_sync(4, PW_SYNC_LOOKUP_READY, 11);
    entries[0] = (struct handle_entry){&mutex.obj, 0};
    check_mutex(4, PW_MUTEX_LOOKUP_READY, 0);
    sync.fast_disabled = 1;
    check_mutex(4, PW_MUTEX_LOOKUP_NEGATIVE, 0);
    inprocess_direct_ok = 0;
    check_sync(8, PW_SYNC_LOOKUP_RETRY, 0);
    inprocess_direct_ok = 1;
    assert(sync.obj.refs == 2 && proc.obj.refs == 2 && mutex.obj.refs == 1);
    release_object(sync.fast->sync);
    release_object(sync.fast->process);
    free(sync.fast);
    assert(sync.obj.refs == 1 && proc.obj.refs == 1);
    return 0;
}
