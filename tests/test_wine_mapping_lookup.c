/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise Wine's real linked-list and red-black-tree operations under the
 * same serialized request model. The server-only object and event hooks are
 * stubs. Both algorithms use one population and an identical request trace. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "wine/list.h"
#include "wine/rbtree.h"

typedef uint64_t client_ptr_t, mem_size_t, file_pos_t;
enum { page = 4096, page_mask = page - 1, SEC_IMAGE = 1, IMAGE_FILE_DLL = 2,
       DbgLoadDllStateChange, STATUS_NOT_MAPPED_VIEW, STATUS_INVALID_PARAMETER };
#define min(a,b) ((a) < (b) ? (a) : (b))
struct range { file_pos_t start, end; };
struct ranges { unsigned count, max; struct range *ranges; };
struct image { unsigned image_charact; };
struct memory_view {
    struct list entry;
    struct rb_entry address_entry;
    void *fd, *shared;
    struct ranges *committed;
    struct image image;
    unsigned flags;
    client_ptr_t base;
    mem_size_t size;
    file_pos_t start;
};
struct process {
    struct list views;
    struct rb_tree view_tree;
    unsigned page_size, imagelen;
    struct image image_info;
    void *image;
};
struct thread { struct process *process; };
struct unicode_str { void *str; unsigned len; };
static int error;
static void set_error(int code) { error = code; }
static int get_view_nt_name(struct memory_view *v, struct unicode_str *name)
{
    (void)v;
    name->str = NULL;
    name->len = 0;
    return 0;
}
static int is_process_init_done(struct process *p) { (void)p; return 0; }
static void *memdup(void *p, unsigned size) { (void)p; (void)size; return NULL; }
static void generate_debug_event(struct thread *thread, int code, struct memory_view *v)
{
    (void)thread;
    (void)code;
    (void)v;
}
static void release_object(void *p) { (void)p; }

#include "mapping.inc"

static struct memory_view *insert(struct process *p, client_ptr_t base, mem_size_t size, unsigned flags)
{
    struct thread thread = {p};
    struct memory_view *view = calloc(1, sizeof(*view));
    assert(view && is_valid_view_addr(p, base, size));
    view->base = base;
    view->size = size;
    view->flags = flags;
    assert(add_process_view(&thread, view) == !!(flags & SEC_IMAGE));
    return view;
}

static uint32_t seed = 123;
static uint32_t random_word(void)
{
    seed = seed * 1664525u + 1013904223u;
    return seed;
}

static void compare_address(struct process *p, client_ptr_t addr, mem_size_t size)
{
    struct memory_view *ref;
    int status;
    error = 0;
    ref = old_find_mapped_view(p, addr);
    status = error;
    error = 0;
    assert(find_mapped_view(p, addr) == ref && error == status);
    error = 0;
    ref = old_find_mapped_addr(p, addr);
    status = error;
    error = 0;
    assert(find_mapped_addr(p, addr) == ref && error == status);
    assert(is_valid_view_addr(p, addr, size) == old_is_valid_view_addr(p, addr, size));
}

static void test_lifetime(void)
{
    struct process a = {.page_size = page}, b = {.page_size = page};
    struct memory_view *slots[256] = {0};
    init_mapped_views(&a);
    init_mapped_views(&b);
    compare_address(&a, 0, 0);
    struct memory_view *first = insert(&a, 0, page, 0);
    struct memory_view *main = insert(&a, page * 2, page, SEC_IMAGE);
    struct memory_view *other = insert(&b, 0, page, 0);
    assert(get_exe_view(&a) == main && list_next(&a.views, &main->entry) == &first->entry);
    assert(find_mapped_view(&a, 0) == first && find_mapped_view(&b, 0) == other);
    compare_address(&a, page, page);
    compare_address(&a, page, page + 1);
    compare_address(&a, page - 1, 1);
    compare_address(&a, 1, page);
    compare_address(&a, UINT64_MAX, 1);
    compare_address(&a, UINT64_MAX - page_mask, page);
    insert(&a, UINT64_MAX - page_mask, page - 1, 0);
    compare_address(&a, UINT64_MAX - 1, 1);
    compare_address(&a, UINT64_MAX, 1);
    for (unsigned i = 0; i < 30000; ++i) {
        unsigned slot = random_word() >> 24;
        client_ptr_t base = ((client_ptr_t)1 << 40) + slot * 4 * page;
        if (slots[slot]) {
            free_memory_view(&a, slots[slot]);
            slots[slot] = NULL;
        } else slots[slot] = insert(&a, base, (1 + random_word() % 3) * page, 0);
        compare_address(&a, base, page);
        compare_address(&a, base + random_word() % (4 * page), page);
        compare_address(&a, base - page, (random_word() % 8) * page);
        assert(get_exe_view(&a) == main);
    }
    free_mapped_views(&a);
    assert(!a.view_tree.root && list_empty(&a.views) && find_mapped_view(&b, 0) == other);
    free_mapped_views(&b);
    assert(!b.view_tree.root && list_empty(&b.views));
}

static void compare_commit(struct memory_view *v, file_pos_t offset)
{
    mem_size_t x = UINT64_MAX, y = x;
    error = 0;
    int expected = old_find_committed_range(v, offset, &x);
    int status = error;
    error = 0;
    assert(find_committed_range(v, offset, &y) == expected && x == y && error == status);
}

static void test_ranges(void)
{
    struct ranges a = {0, 1, malloc(sizeof(struct range))};
    struct ranges b = {0, 1, malloc(sizeof(struct range))};
    struct memory_view v = {.start = 11 * page, .size = 16384 * page};
    assert(a.ranges && b.ranges);
    compare_commit(&v, 0);
    compare_commit(&v, 1);
    compare_commit(&v, v.size);
    v.committed = &a;
    struct memory_view ref = v;
    ref.committed = &b;
    compare_commit(&v, 0);
    for (unsigned i = 0; i < 6000; ++i) {
        file_pos_t first = i < 2048 ? (2047 - i) * 4 * page : random_word() % 16384 * page;
        file_pos_t end = first + (i < 2048 ? 1 : 1 + random_word() % 8) * page;
        error = 0;
        old_add_committed_range(&ref, first, end);
        int status = error;
        error = 0;
        add_committed_range(&v, first, end);
        assert(error == status && a.count == b.count);
        assert(!memcmp(a.ranges, b.ranges, a.count * sizeof(*a.ranges)));
        compare_commit(&v, first);
        compare_commit(&v, end);
        compare_commit(&v, random_word() % 16384 * page);
    }
    struct memory_view alias = {.start = 9 * page, .size = 6 * page, .committed = &a};
    for (unsigned i = 0; i <= 6; ++i) compare_commit(&alias, i * page);
    add_committed_range(&v, 0, v.size);
    assert(a.count == 1 && a.ranges[0].start == v.start && a.ranges[0].end == v.start + v.size);
    free(a.ranges);
    free(b.ranges);
}

static uint64_t now(void)
{
    struct timespec ts;
    assert(!clock_gettime(CLOCK_MONOTONIC, &ts));
    return ts.tv_sec * UINT64_C(1000000000) + ts.tv_nsec;
}

static int by_time(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void bench(unsigned n)
{
    enum { trials = 7, probes = 16384 };
    struct process p = {.page_size = page};
    struct ranges ranges = {n, n, calloc(n, sizeof(struct range))};
    struct memory_view v = {.size = 4 * n * page, .committed = &ranges};
    typedef struct memory_view *(*lookup)(struct process *, client_ptr_t);
    typedef int (*query)(struct memory_view *, file_pos_t, mem_size_t *);
    lookup lookups[2] = {old_find_mapped_addr, find_mapped_addr};
    query queries[2] = {old_find_committed_range, find_committed_range};
    static unsigned addresses[probes];
    double times[2][2][trials];
    assert(ranges.ranges);
    init_mapped_views(&p);
    for (unsigned i = 0; i < n; ++i) {
        unsigned base = 4 * i * page;
        insert(&p, base, 2 * page, 0);
        ranges.ranges[i] = (struct range){base, base + 2 * page};
    }
    for (unsigned i = 0; i < probes; ++i) addresses[i] = ((random_word() >> 8) % (4 * n)) * page;
    for (unsigned trial = 0; trial < trials; ++trial) {
        uint64_t sums[2] = {0};
        for (unsigned pass = 0; pass < 2; ++pass) {
            unsigned k = pass ^ (trial & 1);
            uint64_t tick = now();
            for (unsigned i = 0; i < probes; ++i) {
                struct memory_view *hit = lookups[k](&p, addresses[i]);
                sums[k] += hit ? hit->base + 1 : 0;
            }
            times[0][k][trial] = (double)(now() - tick) / probes;
            tick = now();
            for (unsigned i = 0; i < probes; ++i) {
                mem_size_t size = 0;
                sums[k] += queries[k](&v, addresses[i], &size);
                sums[k] += size;
            }
            times[1][k][trial] = (double)(now() - tick) / probes;
        }
        assert(sums[0] == sums[1]);
    }
    for (unsigned kind = 0; kind < 2; ++kind) {
        for (unsigned k = 0; k < 2; ++k) qsort(times[kind][k], trials, sizeof(double), by_time);
        printf("%s %u entries, median ns/query old=%.2f new=%.2f\n", kind ? "commit" : "view", n,
               times[kind][0][trials / 2], times[kind][1][trials / 2]);
    }
    free_mapped_views(&p);
    free(ranges.ranges);
}

int main(void)
{
    test_lifetime();
    test_ranges();
    puts("Wine mapping lookup: boundaries, order, reuse, isolation, commit and merge passed");
    bench(4);
    bench(64);
    bench(1024);
    bench(4096);
    return 0;
}
