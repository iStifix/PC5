/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

struct object;
struct wait_queue_entry {
    struct object *wait_sync;
    struct object *registered;
};
struct object_ops {
    int (*add_queue)(struct object *, struct wait_queue_entry *);
    void (*remove_queue)(struct object *, struct wait_queue_entry *);
    int (*signaled)(struct object *, struct wait_queue_entry *);
    void (*satisfied)(struct object *, struct wait_queue_entry *);
    bool stable_wait_sync;
};
struct object {
    const struct object_ops *ops;
    struct object *target;
    unsigned refs, polls, consumed, queued;
};
enum { STATUS_OBJECT_TYPE_MISMATCH = 1 };
static unsigned resolutions, error;
static int refuse;
static void set_error(unsigned value) { error = value; }

static __attribute__((noinline)) struct object *get_obj_sync(struct object *obj)
{
    ++resolutions;
    assert(obj->target && obj->target->refs);
    ++obj->target->refs;
    return obj->target;
}

static __attribute__((noinline)) void release_object(struct object *sync)
{
    assert(sync->refs > 1);
    --sync->refs;
}

static int add(struct object *sync, struct wait_queue_entry *entry)
{
    assert(sync->refs > 1 && !entry->registered);
    if (refuse) return 0;
    entry->registered = sync;
    ++sync->queued;
    return 1;
}

static void remove_entry(struct object *sync, struct wait_queue_entry *entry)
{
    assert(entry->registered == sync && sync->queued && sync->refs > 1);
    entry->registered = NULL;
    --sync->queued;
}

static int ready(struct object *sync, struct wait_queue_entry *entry)
{
    assert(entry->registered && sync->refs > 1);
    return ++sync->polls != 0;
}

static void consume(struct object *sync, struct wait_queue_entry *entry)
{
    assert(entry->registered && sync->refs > 1);
    ++sync->consumed;
}

#include "targets.inc"

static const struct object_ops target_ops = {add, remove_entry, ready, consume, false};
static const struct object_ops fixed = {.stable_wait_sync = true}, dynamic = {0};

static void verify(void)
{
    struct object a = {.ops = &target_ops, .refs = 1};
    struct object b = {.ops = &target_ops, .refs = 1};
    struct object owner = {.ops = &fixed, .target = &a};
    struct wait_queue_entry one = {0}, two = {0};

    refuse = 1;
    assert(!object_sync_add_queue(&owner, &one));
    assert(!one.wait_sync && !one.registered && a.refs == 1);
    refuse = 0;
    a.ops = &dynamic;
    assert(!object_sync_add_queue(&owner, &one));
    assert(error == STATUS_OBJECT_TYPE_MISMATCH && a.refs == 1 && !one.wait_sync);
    a.ops = &target_ops;
    resolutions = 0;
    assert(object_sync_add_queue(&owner, &one));
    assert(object_sync_add_queue(&owner, &two));
    assert(a.refs == 3 && a.queued == 2);
    for (unsigned i = 0; i < 64; ++i) assert(object_sync_signaled(&owner, &one));
    object_sync_satisfied(&owner, &one);
    object_sync_remove_queue(&owner, &one);
    assert(!one.wait_sync && a.refs == 2 && a.queued == 1);
    object_sync_remove_queue(&owner, &two);
    assert(!two.wait_sync && a.refs == 1 && !a.queued);
    assert(resolutions == 2 && a.polls == 64 && a.consumed == 1);

    owner.ops = &dynamic;
    resolutions = 0;
    assert(object_sync_add_queue(&owner, &one));
    assert(!one.wait_sync && a.refs == 1);
    owner.target = &b;
    assert(object_sync_signaled(&owner, &one));
    object_sync_satisfied(&owner, &one);
    owner.target = &a;
    object_sync_remove_queue(&owner, &one);
    assert(resolutions == 4 && b.polls == 1 && b.consumed == 1);
    assert(a.refs == 1 && b.refs == 1 && !a.queued);
    puts("Fixed and dynamic wait targets: ownership, two registrations, rejection, reuse and fallback passed");
}

struct handlers {
    int (*add)(struct object *, struct wait_queue_entry *);
    int (*ready)(struct object *, struct wait_queue_entry *);
    void (*consume)(struct object *, struct wait_queue_entry *);
    void (*remove)(struct object *, struct wait_queue_entry *);
};
static const struct handlers paths[] = {
    {old_object_sync_add_queue, old_object_sync_signaled, old_object_sync_satisfied, old_object_sync_remove_queue},
    {object_sync_add_queue, object_sync_signaled, object_sync_satisfied, object_sync_remove_queue}
};

static void bench(unsigned variant, unsigned polls, const struct object_ops *ops)
{
    const unsigned cycles = 400000;
    const struct handlers *fn = &paths[variant];
    struct object target = {.ops = &target_ops, .refs = 1};
    struct object owner = {.ops = ops, .target = &target};
    struct wait_queue_entry entry = {0};
    struct timespec begin, end;
    resolutions = 0;
    assert(!clock_gettime(CLOCK_MONOTONIC, &begin));
    for (unsigned i = 0; i < cycles; ++i) {
        assert(fn->add(&owner, &entry));
        for (unsigned j = 0; j < polls; ++j) assert(fn->ready(&owner, &entry));
        fn->consume(&owner, &entry);
        fn->remove(&owner, &entry);
    }
    assert(!clock_gettime(CLOCK_MONOTONIC, &end));
    assert(target.refs == 1 && !target.queued && target.consumed == cycles);
    assert(resolutions == cycles * (variant && ops == &fixed ? 1 : polls + 3));
    printf("%.3f ", ((end.tv_sec - begin.tv_sec) * 1e9 + end.tv_nsec - begin.tv_nsec) / cycles);
}

int main(int argc, char **argv)
{
    if (argc == 1) verify();
    else {
        unsigned variant = (unsigned)atoi(argv[1]);
        assert(variant < 2);
        bench(variant, 1, &fixed);
        bench(variant, 8, &fixed);
        bench(variant, 1, &dynamic);
    }
    return 0;
}
