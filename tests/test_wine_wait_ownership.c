/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { MAXIMUM_WAIT_OBJECTS = 64, SYNCHRONIZE = 1, STATUS_PENDING = 259,
       STATUS_TIMEOUT = 258, STATUS_ABANDONED_WAIT_0 = 128, FAILED = 999 };
enum select_opcode { SELECT_NONE, SELECT_WAIT, SELECT_WAIT_ALL, SELECT_KEYED_EVENT_WAIT };
typedef uint32_t obj_handle_t;
typedef uint64_t client_ptr_t;
typedef int64_t timeout_t, abstime_t;
union select_op { enum select_opcode op; };
struct object { unsigned refs, queued, satisfied; };
struct thread_wait;
struct wait_queue_entry { void *links[2]; struct object *obj; struct thread_wait *wait; };
struct thread { struct thread_wait *wait, *idle_wait; unsigned process; };
struct timeout_user { unsigned pending; };
static struct thread caller, second, *current = &caller;
static struct object objects[65], *slots[64];
static obj_handle_t handles[64];
static unsigned allocations, frees, grabs, drops, registration, fail_at, fail_alloc, timer_removals;
static timeout_t monotonic_time;
#define FIELD_OFFSET(t,f) offsetof(t,f)

static __attribute__((noinline)) void *mem_alloc(size_t size)
{
    if (fail_alloc) return NULL;
    ++allocations;
    void *p = malloc(size);
    assert(p);
    return p;
}

static __attribute__((noinline)) void discard(void *p)
{
    if (p) ++frees;
    free(p);
}

static __attribute__((noinline)) struct object *grab_object(struct object *o)
{
    assert(o && o->refs);
    ++grabs;
    ++o->refs;
    return o;
}

static __attribute__((noinline)) void release_object(struct object *o)
{
    assert(o && o->refs);
    ++drops;
    --o->refs;
    assert(o->refs || !o->queued);
}

static struct object *get_handle_obj(unsigned process, obj_handle_t h, unsigned rights, const void *type)
{
    assert(process == current->process && rights == SYNCHRONIZE && !type);
    if (!h || h > 64 || !slots[h - 1]) return NULL;
    return grab_object(slots[h - 1]);
}

static int object_sync_add_queue(struct object *o, struct wait_queue_entry *entry)
{
    assert(entry->wait == current->wait && o->refs);
    if (++registration == fail_at) return 0;
    ++o->queued;
    return 1;
}

static void (*on_detach)(struct thread_wait *);
static void (*on_cancel)(struct timeout_user *);

static void object_sync_remove_queue(struct object *o, struct wait_queue_entry *entry)
{
    assert(entry->obj == o && o->queued && o->refs);
    assert(current->idle_wait != entry->wait);
    --o->queued;
    if (on_detach) on_detach(entry->wait);
}

static void object_sync_satisfied(struct object *o, struct wait_queue_entry *entry)
{
    assert(entry->obj == o && o->queued);
    ++o->satisfied;
}

static void remove_timeout_user(struct timeout_user *timer)
{
    assert(timer->pending);
    timer->pending = 0;
    ++timer_removals;
    if (on_cancel) on_cancel(timer);
}

static unsigned get_error(void) { return FAILED; }
static void start_wait_watchdog(void) {}
#define free discard
#include "wait.inc"
#undef free

static int begin(unsigned count, enum select_opcode op)
{
    union select_op select = {.op = op};
    registration = 0;
    return wait_on_handles(&select, count, handles, 3, 123);
}

static void clean(void)
{
    assert(!caller.wait && !second.wait);
    discard(caller.idle_wait);
    discard(second.idle_wait);
    caller.idle_wait = second.idle_wait = NULL;
    assert(allocations == frees);
    for (unsigned i = 0; i < 64; ++i)
        assert(objects[i].refs == 1 && !objects[i].queued);
}

static void failure_cases(void)
{
    for (unsigned i = 0; i < 64; ++i) {
        handles[i] = 0;
        assert(!begin(64, SELECT_WAIT));
        handles[i] = i + 1;
        clean();
        fail_at = i + 1;
        assert(!begin(64, SELECT_WAIT_ALL));
        assert(registration == fail_at);
        clean();
    }
    fail_at = 0;
    fail_alloc = 1;
    assert(!begin(64, SELECT_WAIT));
    assert(!begin(1, SELECT_WAIT));
    clean();
    fail_alloc = 0;
    assert(grabs == drops);
}

static struct thread_wait *retiring;
static unsigned reentries;

static void cycle_during_detach(struct thread_wait *wait)
{
    assert(wait == retiring && current->idle_wait != wait);
    on_detach = NULL;
    assert(begin(1, SELECT_WAIT));
    assert(current->wait != retiring);
    assert(end_wait(current, STATUS_TIMEOUT) == STATUS_TIMEOUT);
    ++reentries;
}

static void cycle_during_cancel(struct timeout_user *timer)
{
    assert(!timer->pending && current->idle_wait != retiring);
    on_cancel = NULL;
    assert(begin(1, SELECT_WAIT));
    assert(current->wait != retiring);
    assert(end_wait(current, STATUS_TIMEOUT) == STATUS_TIMEOUT);
    ++reentries;
}

static void reentrant_cleanup(void)
{
    struct timeout_user timer = {1};
    assert(begin(1, SELECT_WAIT));
    retiring = current->wait;
    retiring->user = &timer;
    on_detach = cycle_during_detach;
    on_cancel = cycle_during_cancel;
    assert(end_wait(current, STATUS_TIMEOUT) == STATUS_TIMEOUT);
    assert(reentries == 2 && !timer.pending && !on_detach && !on_cancel);
    retiring = NULL;
    clean();
}

static void lifetime_cases(void)
{
    assert(begin(1, SELECT_WAIT));
    struct thread_wait *first = current->wait;
    struct timeout_user timer = {1};
    first->user = &timer;
    first->key = 77;
    first->abandoned = 1;
    assert(begin(1, SELECT_WAIT));
    assert(current->wait != first && current->wait->next == first);
    assert(end_wait(current, STATUS_TIMEOUT) == STATUS_TIMEOUT);
    assert(current->wait == first && timer.pending);
    assert(end_wait(current, 0) == STATUS_ABANDONED_WAIT_0);
    assert(!timer.pending && timer_removals == 1);
    clean();

    unsigned old_grabs = grabs, old_allocations = allocations;
    for (int i = 0; i < 4096; ++i) {
        assert(begin(1, SELECT_WAIT));
        assert(!current->wait->user && !current->wait->abandoned);
        if (TRANSFER) assert(!current->wait->key && current->wait->status == STATUS_PENDING);
        current->wait->key = 55;
        assert(end_wait(current, STATUS_TIMEOUT) == STATUS_TIMEOUT);
    }
    assert(allocations - old_allocations == (TRANSFER ? 1u : 4096u));
    assert(grabs - old_grabs == (TRANSFER ? 4096u : 8192u));
    assert(grabs == drops);
    current = &second;
    assert(begin(1, SELECT_WAIT));
    assert(current->wait != caller.idle_wait);
    assert(end_wait(current, STATUS_TIMEOUT) == STATUS_TIMEOUT);
    current = &caller;
    clean();

    assert(begin(64, SELECT_WAIT_ALL));
    assert(!end_wait(current, 0));
    for (unsigned i = 0; i < 64; ++i) assert(objects[i].satisfied == 1 + !i);
    handles[1] = 1;
    assert(begin(2, SELECT_WAIT));
    assert(objects[0].refs == 3 && objects[0].queued == 2);
    assert(end_wait(current, 1) == 1);
    handles[1] = 2;
    clean();

    assert(begin(1, SELECT_WAIT));
    release_object(slots[0]);
    objects[64].refs = 1;
    slots[0] = &objects[64];
    assert(objects[0].refs == 1);
    assert(!end_wait(current, 0));
    assert(!objects[0].refs && !objects[64].satisfied);
    release_object(slots[0]);
    slots[0] = &objects[0];
    objects[0].refs = 1;
    clean();
}

static void benchmark(unsigned count)
{
    struct timespec start, stop;
    const unsigned rounds = 1000000 / count;
    assert(!clock_gettime(CLOCK_MONOTONIC, &start));
    for (unsigned i = 0; i < rounds; ++i) {
        assert(begin(count, SELECT_WAIT));
        assert(end_wait(current, STATUS_TIMEOUT) == STATUS_TIMEOUT);
    }
    assert(!clock_gettime(CLOCK_MONOTONIC, &stop));
    printf("%.3f ", ((stop.tv_sec - start.tv_sec) * 1e9 + stop.tv_nsec - start.tv_nsec) / rounds);
    clean();
}

int main(int argc, char **argv)
{
    for (unsigned i = 0; i < 64; ++i) {
        slots[i] = &objects[i];
        objects[i].refs = 1;
        handles[i] = i + 1;
    }
    if (argc == 2 && !strcmp(argv[1], "--bench")) {
        for (unsigned count = 1; count <= 64; count *= 4) benchmark(count);
        return 0;
    }
    failure_cases();
    lifetime_cases();
    reentrant_cleanup();
    printf("Wait ownership %s: 64 registration failures, nesting, timeout, reuse and 4096 cycles passed\n",
           TRANSFER ? "transferred" : "baseline");
    return 0;
}
