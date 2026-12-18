/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdbool.h>
#include <stdio.h>
#include "wine/ps5_sync_word.h"

#define WINE_INPROCESS_SERVER 1
enum { STATUS_WAIT_0, SELECT_WAIT, SELECT_WAIT_ALL, SELECT_SIGNAL_AND_WAIT,
       SELECT_INTERRUPTIBLE = 8, STATUS_TIMEOUT = 258, SYNCHRONIZE = 16,
       MAXIMUM_WAIT_OBJECTS = 64, DENIED = 999 };
typedef unsigned int obj_handle_t;
typedef int64_t abstime_t;
union select_op { int op; };
struct thread { int process, context, wait, suspended, user_apc, system_apc; };
static struct thread caller, *current = &caller;
static int is_thread_suspended(struct thread *thread) { return thread->suspended; }
#define list_empty(head) (!*(head))

struct object;
struct wait_queue_entry;
struct object_ops {
    int (*signaled)(struct object *, struct wait_queue_entry *);
    void (*satisfied)(struct object *, struct wait_queue_entry *);
};
struct object { const struct object_ops *ops; unsigned refs; };
struct event { struct object obj, *sync; };
struct semaphore { struct object obj, *sync; };
struct event_sync { struct object obj; uint32_t signaled; int manual; struct pw_sync_word word; };
struct semaphore_sync { struct object obj; uint32_t count; struct pw_sync_word word; };
static const struct object_ops event_ops, semaphore_ops, other;
static const struct object_ops event_sync_ops, semaphore_sync_ops;
static struct event_sync ev = {.obj = {&event_sync_ops, 1}};
static struct semaphore_sync sem = {.obj = {&semaphore_sync_ops, 1}};
static struct event first = {{&event_ops, 1}, &ev.obj};
static struct semaphore second = {{&semaphore_ops, 1}, &sem.obj};
static struct object unsupported = {&other, 1};
static unsigned status, registrations, watchdog, touches;
static void set_error(unsigned value) { status = value; }
static void start_wait_watchdog(void) { ++watchdog; }
static void freeze(struct pw_sync_word *word, uint32_t *state)
{
    ++touches;
    pw_sync_word_freeze(word, state);
}
#define ps5_event_enter_slow(s) freeze(&(s)->word, &(s)->signaled)
#define ps5_semaphore_enter_slow(s) freeze(&(s)->word, &(s)->count)

static struct object *get_handle_obj(int process, obj_handle_t handle, unsigned access, void *type)
{
    assert(process == current->process && access == SYNCHRONIZE && !type);
    struct object *obj;
    switch (handle) {
    case 4: obj = &first.obj; break;
    case 8: obj = &second.obj; break;
    case 12: obj = &unsupported; break;
    default: set_error(DENIED); return NULL;
    }
    ++obj->refs;
    return obj;
}

static void release_object(struct object *obj) { assert(--obj->refs); }
static int wait_on(const union select_op *op, unsigned n, struct object **objs, int flags, abstime_t when)
{
    ++registrations;
    while (n) release_object(objs[--n]);
    return 1;
}
#include "poll.inc"
static const struct object_ops event_sync_ops = {event_sync_signaled, event_sync_satisfied};
static const struct object_ops semaphore_sync_ops = {semaphore_sync_signaled, semaphore_sync_satisfied};

static void run(int op, obj_handle_t *handles, unsigned count, int flags, abstime_t when, int expected)
{
    const union select_op select = {.op = op};
    unsigned queued = registrations, watched = watchdog;
    status = 1000;
    touches = 0;
    int ret = wait_on_handles(&select, count, handles, flags, when);
    assert(first.obj.refs == 1 && second.obj.refs == 1 && unsupported.refs == 1);
    if (expected == -1)
        assert(ret == 1 && registrations == queued + 1 && !touches && watched == watchdog);
    else {
        assert(!ret && (int)status == expected && registrations == queued);
        assert(watchdog == watched + (expected != DENIED));
    }
}

int main(void)
{
    obj_handle_t handles[64] = {4, 8};
    pw_sync_word_init(&ev.word, PW_SYNC_AUTO_EVENT, 0, 1);
    pw_sync_word_init(&sem.word, PW_SYNC_SEMAPHORE, 0, 8);
    assert(pw_sync_word_publish(&ev.word, 1) && pw_sync_word_publish(&sem.word, 2));
    run(SELECT_WAIT, handles, 2, SELECT_INTERRUPTIBLE, 0, 0);
    assert(!ev.signaled && !pw_sync_word_try_wait(&ev.word) && sem.word.word == 2 && touches == 2);
    run(SELECT_WAIT, handles, 2, SELECT_INTERRUPTIBLE, 0, 1);
    assert(sem.count == 1 && touches == 3 && !pw_sync_word_try_wait(&sem.word));
    run(SELECT_WAIT_ALL, handles + 1, 1, SELECT_INTERRUPTIBLE, 0, 0);
    assert(!sem.count);
    run(SELECT_WAIT, handles, 2, SELECT_INTERRUPTIBLE, 0, STATUS_TIMEOUT);
    for (unsigned i = 1; i < 63; i++) handles[i] = 4;
    handles[63] = 8;
    assert(pw_sync_word_publish(&sem.word, 2));
    run(SELECT_WAIT, handles, 64, SELECT_INTERRUPTIBLE, 0, 63);
    assert(sem.count == 1 && touches == 65);
    ev.manual = 1;
    ev.signaled = 1;
    handles[1] = 16;
    run(SELECT_WAIT, handles, 2, SELECT_INTERRUPTIBLE, 0, DENIED);
    assert(!touches && ev.signaled);
    handles[1] = 12;
    run(SELECT_WAIT, handles, 2, SELECT_INTERRUPTIBLE, 0, -1);
    handles[1] = 8;
    run(SELECT_WAIT, handles, 2, SELECT_INTERRUPTIBLE, 0, 0);
    assert(ev.signaled && sem.count == 1);
    run(SELECT_WAIT_ALL, handles, 2, SELECT_INTERRUPTIBLE, 0, -1);
    run(SELECT_SIGNAL_AND_WAIT, handles, 1, SELECT_INTERRUPTIBLE, 0, -1);
    run(SELECT_WAIT, handles, 2, SELECT_INTERRUPTIBLE, -10, -1);
    run(SELECT_WAIT, handles, 2, SELECT_INTERRUPTIBLE | 1, 0, -1);
    for (unsigned bits = 1; bits < 32; bits++) {
        caller.context = bits & 1;
        caller.wait = bits & 2;
        caller.suspended = bits & 4;
        caller.system_apc = bits & 8;
        caller.user_apc = bits & 16;
        run(SELECT_WAIT, handles, 2, SELECT_INTERRUPTIBLE, 0, -1);
    }
    puts("Zero poll: 1-64 handles, ordering, duplicates, rights, SLOW, APCs, suspend and fallback passed");
    return 0;
}
