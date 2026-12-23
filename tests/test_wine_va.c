/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host fixture for tests/test_wine_va.py. No actual address reservations. */
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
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
#define ROUND_SIZE(o,n,m) ((((uintptr_t)(o) & (m)) + (uintptr_t)(n) + (m)) & ~(uintptr_t)(m))
#define max(a,b) ((a) > (b) ? (a) : (b))
#define min(a,b) ((a) < (b) ? (a) : (b))
#define TRACE(...) ((void)0)
#define ERR(...) ((void)0)
#define host_page_mask 16383
#define LIST_FOR_EACH_ENTRY(it,...) for ((it) = ranges; (it) < ranges + used; ++(it))
#define LIST_FOR_EACH_ENTRY_REV(it,...) for ((it) = ranges + used; (it) != ranges && (--(it), 1); )
#define WINE_RB_FOR_EACH_ENTRY(it,...) for ((it) = NULL; (it); (it) = NULL)
struct reserved_area { void *base; size_t size; };
struct file_view { void *base; size_t size; unsigned protect; };
static const size_t granularity_mask = 65535;
static void *host_addr_space_limit = VA(1024);
/* This fixture models fully resident views. test_wine_demand_zero.py
 * exercises the backing state machine with the real protection cache. */
#define user_space_limit host_addr_space_limit
#define is_view_valloc(v) 1
static unsigned int ps5_prepare_refused;
static int refuse_zero;
#define ps5_zero_prepare(base,size) (!refuse_zero)
enum { PS5_RESTORE = 1 };
static int ps5_saved_pages, restore_calls, refuse_restore;
static int __wine_ps5_closed_range(const void *p, size_t bytes, int op)
{
    assert(p && bytes && op == PS5_RESTORE);
    ++restore_calls;
    return refuse_restore ? -1 : 0;
}
static struct reserved_area ranges[16];
static unsigned used, fixed_queries, upper_queries;
static int refuse_upper, refuse_probe;
static void *released;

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
    unsigned pos = used++;
    while (pos && (uintptr_t)ranges[pos - 1].base > (uintptr_t)p) {
        ranges[pos] = ranges[pos - 1];
        --pos;
    }
    ranges[pos] = (struct reserved_area){p, bytes};
    released = p;
}

static int find_view_range(void *p, size_t bytes)
{
    return mmap_is_in_reserved_area(p, bytes);
}

static int ps5_probe_virtual_hole(void *p, size_t bytes)
{
    assert((uintptr_t)p >= (uintptr_t)VA(512) && (uintptr_t)p + bytes <= (uintptr_t)VA(960));
    return !refuse_probe;
}

static int ps5_reserve_range(void *p, size_t bytes, int *err, size_t *done)
{
    assert(!err && !done);
    if ((uintptr_t)p >= (uintptr_t)VA(512)) {
        assert((uintptr_t)p + bytes <= (uintptr_t)VA(960));
        ++upper_queries;
        return refuse_upper;
    }
    assert((uintptr_t)p + bytes <= (uintptr_t)VA(256));
    return mmap_is_in_reserved_area(p, bytes);
}

static void *anon_mmap_tryfixed(void *p, size_t size, int prot, int flags)
{
    assert(!flags && !prot && size && fixed_queries++ < 4);
    assert((uintptr_t)p >= (uintptr_t)VA(512) || (uintptr_t)p + size <= (uintptr_t)VA(256));
    return p;
}

/* Only the selected range is free. Let Wine apply its own bounds, select
 * the arena and walk the reservations in the requested direction. */
static void *find_reserved_free_area_outside_preloader(void *low, void *high, size_t bytes,
                                                       int top_down, size_t mask)
{
    if (low != released || (uintptr_t)high - (uintptr_t)low < bytes) return NULL;
    return top_down ? ROUND_ADDR((uintptr_t)high - bytes, mask) : ROUND_ADDR((uintptr_t)low + mask, mask);
}

static void *anon_mmap_fixed(void *base, size_t size, int prot, int flags)
{
    assert(!prot && !flags && mmap_is_in_reserved_area(base, size) == 1);
    return base;
}

/* Keep Wine's per-page operations and host range coalescing in the fixture.
 * Mock only the view lookup, protection syscall and subpage tracking. */
typedef unsigned char BYTE;
#define SEC_IMAGE 0x1000000
enum { page_shift = 12, page_size = 4096, page_mask = page_size - 1,
       host_page_size = host_page_mask + 1 };
static BYTE pages_vprot[512];
static int use_kernel_writewatch, enable_write_exceptions;
static struct file_view test_view;
static unsigned lookups, forgotten, protects;
static void *protected_base;
static size_t protected_size;
static int protected_mode, refuse_protect;

static struct file_view *find_view(const void *p, size_t bytes)
{
    assert(p && !bytes);
    ++lookups;
    return &test_view;
}

static void subpage_forget(const void *p, size_t bytes)
{
    assert(p && bytes);
    ++forgotten;
}

static BOOL subpage_whole(const char *p) { (void)p; return FALSE; }
static BOOL is_vprot_exec_write(BYTE prot) { return (prot & 6) == 6; }

static int mprotect_exec(void *p, size_t size, int prot)
{
    ++protects;
    protected_base = p;
    protected_size = size;
    protected_mode = prot;
    if (refuse_protect) { errno = ENOMEM; return -1; }
    return 0;
}

#include "va.inc"

static void test_uniform_protection(void)
{
    char *base = (char *)(uintptr_t)host_page_size;
    size_t bytes = 64 * host_page_size;
    for (unsigned bits = 0; bits < 16; ++bits) {
        BYTE prot = VPROT_COMMITTED | bits;
        protects = lookups = forgotten = 0;
        assert(set_vprot(&test_view, base, bytes, prot));
        assert(!lookups && forgotten == 1 && protects == 1);
        assert(protected_base == base && protected_size == bytes);
        assert(get_page_vprot(base) == prot && get_page_vprot(base + bytes - 1) == prot);
        int mode = protected_mode;
        protects = 0;
        assert(!mprotect_range(base, bytes, 0, 0));
        assert(protects == 1 && protected_mode == mode && protected_size == bytes);
        if (bits) assert(lookups == 64);
    }

    BYTE rw = VPROT_COMMITTED | VPROT_READ | VPROT_WRITE;
    ps5_saved_pages = refuse_restore = 1;
    assert(set_vprot(&test_view, base, host_page_size, VPROT_COMMITTED));
    assert(!restore_calls);
    protects = 0;
    assert(!set_vprot(&test_view, base, host_page_size, rw) && errno == ENOMEM);
    assert(restore_calls == 1 && !protects && get_page_vprot(base) == VPROT_COMMITTED);
    assert(ps5_prepare_refused == 1);
    assert(!set_vprot(&test_view, base + page_size, page_size, VPROT_COMMITTED));
    assert(restore_calls == 2 && !protects);
    refuse_restore = 0;
    assert(set_vprot(&test_view, base, host_page_size, rw));
    assert(restore_calls == 3 && protects == 1);
    ps5_saved_pages = 0;
    refuse_zero = 1;
    /* Demand-zero preparation is restricted to the high VA partition. */
    assert(!set_vprot(&test_view, VA(8), host_page_size, rw) && errno == ENOMEM);
    assert(ps5_prepare_refused == 2 && protects == 1);
    ps5_prepare_refused = refuse_zero = 0;
    assert(set_vprot(&test_view, base, host_page_size, VPROT_COMMITTED | VPROT_READ));
    lookups = 0;
    assert(set_vprot(&test_view, base + page_size, host_page_size - page_size, rw));
    assert(lookups == 1 && protected_mode == PROT_READ && protected_base == base);
    assert(set_vprot(&test_view, base, host_page_size, rw | VPROT_GUARD));
    assert(protected_mode == PROT_NONE && (get_page_vprot(base) & VPROT_GUARD));
    enable_write_exceptions = 1;
    assert(set_vprot(&test_view, base, host_page_size, rw | VPROT_EXEC));
    assert((get_page_vprot(base) & VPROT_WRITEWATCH) && !(protected_mode & PROT_WRITE));
    enable_write_exceptions = 0;
    test_view.protect = VPROT_WRITEWATCH;
    set_page_vprot(base + page_size, page_size, rw);
    assert(set_vprot(&test_view, base, host_page_size, rw));
    assert((get_page_vprot(base) & VPROT_WRITEWATCH) && get_page_vprot(base + page_size) == rw);
    test_view.protect = 0;
    refuse_protect = 1;
    errno = 0;
    assert(!set_vprot(&test_view, base, bytes, rw) && errno == ENOMEM);
    assert(!ps5_prepare_refused);
    refuse_protect = 0;
    puts("Wine PS5 uniform protection: 64 host lookups avoided, partial pages, guard, writewatch and errno passed");
}

int main(void)
{
    test_uniform_protection();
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
    assert(ranges[2].base == VA(712) && ranges[2].size == 64 * GIB + page);
    assert(!ps5_grow_high_area(NULL, VA(256), 100 * GIB, mask, PROT_NONE, 0));
    assert(ps5_grow_high_area(NULL, VA(1024), page, mask, PROT_READ, 0));
    assert(ranges[0].base == VA(80) && ranges[0].size == 16 * GIB && ps5_high_top == VA(96));
    ps5_high_top = VA(252);
    assert(ps5_grow_high_area(NULL, VA(1024), page, mask, PROT_READ, 0));
    assert(ranges[1].base == VA(252) && ranges[1].size == 4 * GIB);
    assert(!ps5_grow_high_area(NULL, VA(1024), page, mask, PROT_READ, 0));
    /* Reproduce a 32 GiB top-down request after low growth stopped at 244 GiB. */
    used = 0;
    released = NULL;
    ps5_high_top = VA(244);
    host_addr_space_limit = (char *)VA(1024) - 65536;
    assert(!ps5_grow_high_area(NULL, host_addr_space_limit, 32 * GIB, mask, PROT_NONE, 1));
    assert(!ps5_map_overflow_area(NULL, VA(1024), 32 * GIB, 1, PROT_READ, mask));
    assert(!ps5_map_overflow_area(NULL, VA(1024), GIB, 1, PROT_NONE, mask));
    assert(!ps5_map_overflow_area(NULL, VA(540), 32 * GIB, 1, PROT_NONE, mask));
    assert(!ps5_map_overflow_area(VA(940), VA(1024), 32 * GIB, 1, PROT_NONE, mask));
    assert(!upper_queries && !used);
    for (unsigned i = 0; i < 8; ++i) {
        released = NULL;
        refuse_upper = i >= 4;
        void *p = ps5_map_overflow_area(NULL, host_addr_space_limit, 32 * GIB, 1, PROT_NONE, mask);
        assert(p == (char *)VA(928 - i * 32) - 65536);
        assert(ranges[0].size == 32 * GIB && ps5_high_top == VA(244));
    }
    assert(used == 8 && upper_queries == 8);
    released = ranges[1].base;
    assert(!map_reserved_area(NULL, host_addr_space_limit, 32 * GIB, 1, PROT_NONE, mask));
    assert(ps5_map_overflow_area(NULL, VA(1024), 32 * GIB, 1, PROT_NONE, mask) == released);
    assert(used == 8 && upper_queries == 8);
    released = NULL;
    refuse_upper = 1;
    assert(ps5_map_overflow_area(VA(512), VA(544), 32 * GIB, 0, PROT_NONE, mask) == VA(512));
    released = NULL;
    refuse_probe = 1;
    assert(!ps5_map_overflow_area(VA(544), VA(576), 32 * GIB, 0, PROT_NONE, mask));
    assert(used == 9 && upper_queries == 10 && fixed_queries == 2);
    puts("Wine PS5 VA partition: exact views, 32 GiB overflow, reuse, refusal and bounds passed");
}
