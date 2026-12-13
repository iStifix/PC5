/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host fixture for tests/test_wine_va.py. No actual address reservations. */
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>

typedef uintptr_t UINT_PTR;
typedef size_t SIZE_T;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define __PROSPERO__ 1
#define GIB ((size_t)1 << 30)
#define VA(n) ((void *)(uintptr_t)((n) * GIB))
#define ROUND_ADDR(p,m) ((void *)((uintptr_t)(p) & ~(uintptr_t)(m)))
#define ROUND_SIZE(o,n,m) (((o) + (n) + (m)) & ~(size_t)(m))
#define max(a,b) ((a) > (b) ? (a) : (b))
#define min(a,b) ((a) < (b) ? (a) : (b))
#define TRACE(...) ((void)0)
#define ERR(...) ((void)0)
#define LIST_FOR_EACH_ENTRY(it,...) for ((it) = NULL; (it); (it) = NULL)
#define WINE_RB_FOR_EACH_ENTRY LIST_FOR_EACH_ENTRY
struct reserved_area { void *base; size_t size; };
struct file_view { void *base; size_t size; };
static const size_t granularity_mask = 65535;
static void *host_addr_space_limit = VA(1024);
static struct reserved_area ranges[16];
static unsigned used, fixed_queries;

static int mmap_is_in_reserved_area(void *p, size_t bytes)
{
    uintptr_t base = (uintptr_t)p;
    for (unsigned i = 0; i < used; ++i) {
        uintptr_t lo = (uintptr_t)ranges[i].base, hi = lo + ranges[i].size;
        if (base < hi && base + bytes > lo) return base >= lo && base + bytes <= hi ? 1 : -1;
    }
    return 0;
}

static void mmap_add_reserved_area(void *p, size_t bytes)
{
    assert(used < 16 && !mmap_is_in_reserved_area(p, bytes));
    assert((uintptr_t)p >= (uintptr_t)VA(512) || (uintptr_t)p + bytes <= (uintptr_t)VA(256));
    ranges[used++] = (struct reserved_area){p, bytes};
}

static int find_view_range(void *p, size_t bytes)
{
    return mmap_is_in_reserved_area(p, bytes);
}

static int ps5_probe_virtual_hole(void *p, size_t bytes)
{
    assert((uintptr_t)p >= (uintptr_t)VA(512) && (uintptr_t)p + bytes <= (uintptr_t)VA(960));
    return 1;
}

static int ps5_reserve_range(void *p, size_t bytes, int *err, size_t *done)
{
    assert(!err && !done && (uintptr_t)p + bytes <= (uintptr_t)VA(256));
    return mmap_is_in_reserved_area(p, bytes);
}

static void *anon_mmap_tryfixed(void *p, size_t size, int prot, int flags)
{
    assert(!flags && !prot && size && fixed_queries++ < 4);
    assert((uintptr_t)p >= (uintptr_t)VA(512) || (uintptr_t)p + size <= (uintptr_t)VA(256));
    return p;
}

#include "va.inc"

int main(void)
{
    const size_t mask = granularity_mask, page = 16384;
    uintptr_t first, last;
    assert(!ps5_crosses_radv(VA(255), GIB));
    assert(ps5_crosses_radv(VA(255), GIB + page));
    assert(ps5_crosses_radv(VA(256), 1));
    assert(ps5_crosses_radv(VA(511), GIB));
    assert(!ps5_crosses_radv(VA(512), page));
    assert(!ps5_large_bounds(0, PS5_RADV_END, page, mask, &first, &last));
    assert(!ps5_large_bounds(UINTPTR_MAX - 5, UINTPTR_MAX, 1, mask, &first, &last));
    assert(!ps5_large_bounds(0, PS5_RADV_END + GIB, GIB + 1, mask, &first, &last));
    assert(!ps5_large_bounds(0, UINTPTR_MAX, 1, SIZE_MAX, &first, &last));
    assert(ps5_large_bounds(PS5_RADV_END + page, PS5_RADV_END + GIB, page, mask, &first, &last));
    assert(first == PS5_RADV_END + mask + 1 && !(last & mask));
    assert(try_map_free_area(VA(64), VA(960), 65536, VA(255), 2 * GIB, 0) == VA(512));
    assert(try_map_free_area(VA(64), VA(960), -65536, VA(500), 2 * GIB, 0) == VA(254));
    assert(!try_map_free_area(VA(256), VA(512), 65536, VA(256), GIB, 0));
    assert(fixed_queries == 2);
    ps5_high_top = VA(80);
    for (unsigned i = 0; i < 2; ++i) {
        assert(ps5_grow_high_area(NULL, VA(1024), 100 * GIB, mask, PROT_NONE, 0));
        assert(ranges[i].base == VA(512 + 100 * i) && ranges[i].size == 100 * GIB);
        assert(ps5_high_top == VA(80));
    }
    assert(ps5_grow_high_area(NULL, VA(1024), 100 * GIB, mask, PROT_NONE, 1));
    assert(ranges[2].base == VA(860) && ranges[2].size == 100 * GIB);
    assert(ps5_grow_high_area(NULL, VA(1024), 64 * GIB + page, mask, PROT_NONE, 0));
    assert(ranges[3].base == VA(712) && ranges[3].size == 64 * GIB + page);
    assert(!ps5_grow_high_area(NULL, VA(256), 100 * GIB, mask, PROT_NONE, 0));
    assert(ps5_grow_high_area(NULL, VA(1024), page, mask, PROT_READ, 0));
    assert(ranges[4].base == VA(80) && ranges[4].size == 16 * GIB && ps5_high_top == VA(96));
    ps5_high_top = VA(252);
    assert(ps5_grow_high_area(NULL, VA(1024), page, mask, PROT_READ, 0));
    assert(ranges[5].base == VA(252) && ranges[5].size == 4 * GIB);
    assert(!ps5_grow_high_area(NULL, VA(1024), page, mask, PROT_READ, 0));
    puts("Wine PS5 VA partition: exact large views, alignment, fixed probes, bounds and regular growth passed");
}
