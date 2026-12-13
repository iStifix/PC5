/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Model the largest possible effect of a page-granular host discard.
 * Every non-target byte must survive, even if the host eagerly discards. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

typedef int NTSTATUS, BOOL;
enum { FALSE, TRUE, STATUS_SUCCESS = 0, STATUS_ACCESS_DENIED = 1, STATUS_NO_MEMORY = 2,
       VPROT_COMMITTED = 32, page_size = 4096, count = 16, total = count * page_size };
struct file_view { size_t size; };
static _Alignas(16384) char arena[total];
static unsigned prot[count];
static size_t host_page_size, host_page_mask;
static unsigned opens, restored, maps, discards, registrations, fail_open, fail_map;
static int open_host[count];
#define min(a,b) ((a) < (b) ? (a) : (b))
#define max(a,b) ((a) > (b) ? (a) : (b))
#define ROUND_ADDR(v,m) ((char *)((uintptr_t)(v) & ~(m)))
#define ROUND_SIZE(o,n,m) ((((uintptr_t)(o) & (m)) + (uintptr_t)(n) + (m)) & ~(m))
#ifndef MADV_DONTNEED
#define MADV_DONTNEED 4
#endif

static unsigned get_page_vprot(char *p)
{
    assert(p >= arena && p < arena + total);
    return prot[(p - arena) / page_size];
}
static unsigned get_host_page_vprot(char *p)
{
    assert(p == ROUND_ADDR(p, host_page_mask));
    return get_page_vprot(p);
}
static int get_unix_prot(unsigned flags)
{
    return (flags & VPROT_COMMITTED) ? PROT_READ : PROT_NONE;
}
static int mprotect_exec(char *p, size_t n, int flags)
{
    assert(n == host_page_size && p == ROUND_ADDR(p, host_page_mask));
    assert(flags & PROT_WRITE);
    if (++opens == fail_open) return -1;
    open_host[(p - arena) / host_page_size] = 1;
    return 0;
}
static int mprotect_range(char *p, size_t n, unsigned set, unsigned clear)
{
    assert(n && !set && !clear);
    assert(ROUND_ADDR(p, host_page_mask) == ROUND_ADDR(p + n - 1, host_page_mask));
    open_host[(p - arena) / host_page_size] = 0;
    ++restored;
    return 0;
}
static void set_page_vprot_bits(char *p, size_t n, unsigned set, unsigned clear)
{
    assert(!set && clear == VPROT_COMMITTED);
    for (size_t i = 0; i < n; i += page_size) prot[(p + i - arena) / page_size] &= ~clear;
}
static char *anon_mmap_fixed(char *p, size_t n, int protection, int flags)
{
    assert(p == ROUND_ADDR(p, host_page_mask) && n && !(n & host_page_mask));
    assert(protection == PROT_NONE && !flags);
    ++maps;
    if (fail_map) return MAP_FAILED;
    memset(p, 0, n);
    return p;
}
static void kernel_writewatch_register_range(struct file_view *view, char *p, size_t n)
{
    assert(view->size == total && p == ROUND_ADDR(p, host_page_mask));
    assert(n && !(n & host_page_mask));
    ++registrations;
}
static int discard(char *p, size_t n, int advice)
{
    assert(p == ROUND_ADDR(p, host_page_mask) && n && !(n & host_page_mask));
    assert(advice == MADV_DONTNEED);
    ++discards;
    memset(p, 0, n);
    return 0;
}
#define madvise discard
#include "edges.inc"

static void init(void)
{
    for (unsigned j = 0; j < count; ++j) prot[j] = VPROT_COMMITTED | (j & 1);
    memset(arena, 0x5a, sizeof(arena));
    opens = restored = maps = discards = registrations = fail_open = fail_map = 0;
}

int main(void)
{
    struct file_view view = {total};
    unsigned cases = 0;
    for (host_page_size = page_size; host_page_size <= 16384; host_page_size *= 4) {
        host_page_mask = host_page_size - 1;
        for (unsigned i = 0; i < count; ++i) for (unsigned end = i + 1; end <= count; ++end) {
            char *p = arena + i * page_size;
            size_t bytes = (end - i) * page_size;
            unsigned first = (i * page_size + host_page_mask) & ~host_page_mask;
            unsigned last = (end * page_size) & ~host_page_mask;
            init();
            reset_pages(p, bytes);
            assert(discards == (first < last));
            for (unsigned j = 0; j < total; ++j)
                assert(arena[j] == ((j >= first && j < last) ? 0 : 0x5a));
            init();
            assert(decommit_pages(&view, p, bytes == total ? 0 : bytes) == STATUS_SUCCESS);
            assert(maps == (first < last) && registrations == maps && opens <= 2 && restored <= 2);
            for (unsigned j = 0; j < total; ++j) {
                int inside = j >= i * page_size && j < end * page_size;
                assert(arena[j] == (inside ? 0 : 0x5a));
                assert(!!(prot[j / page_size] & VPROT_COMMITTED) != inside);
            }
            for (unsigned j = 0; j < count; ++j) assert(!open_host[j]);
            ++cases;
        }
    }

    host_page_size = 16384;
    host_page_mask = host_page_size - 1;
    for (unsigned fail = 0; fail <= 2; ++fail) {
        init();
        fail_open = fail;
        fail_map = !fail;
        assert(decommit_pages(&view, arena + page_size, total - 2 * page_size) ==
               (fail ? STATUS_ACCESS_DENIED : STATUS_NO_MEMORY));
        assert(!registrations && maps == !fail);
        for (unsigned i = 0; i < count; ++i) assert((prot[i] & VPROT_COMMITTED) && !open_host[i]);
        for (unsigned i = 0; i < total; ++i) assert(arena[i] == 0x5a);
    }
    printf("Wine page edges: %u reset and decommit ranges, both edge refusals and remap failure passed\n", cases);
}
