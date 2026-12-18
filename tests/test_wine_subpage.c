/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Test the actual Wine training, whole-page lookup and invalidation code
 * without accessing the emulated addresses or changing any permissions. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

typedef int BOOL;
typedef unsigned char BYTE;
typedef uintptr_t UINT_PTR;
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
enum { FALSE = 0, TRUE = 1, page_size = 4096, VPROT_COMMITTED = 32,
       VPROT_GUARD = 16, VPROT_WRITEWATCH = 64, VPROT_EXEC = 4 };
static UINT_PTR host_page_size, host_page_mask;
static char *arena;
static int mapped_pe;
static char *read_only;

static void *find_view(char *page, size_t size) { assert(!size); return page; }
static BOOL view_is_mapped_pe(const void *view) { assert(view); return mapped_pe; }
static BYTE get_page_vprot(char *p)
{
    return VPROT_COMMITTED | PROT_READ | (p == read_only ? 0 : PROT_WRITE);
}
static int get_unix_prot(BYTE p) { return p & (PROT_READ | PROT_WRITE); }

#include "subpages.inc"

static char *page(unsigned n) { return arena + n * host_page_size; }

static void compare(void)
{
    for (unsigned i = 0; i < ARRAY_SIZE(subpage_heat); ++i) {
        assert(subpage_heat[i].page == old_subpage_heat[i].page);
        assert(subpage_heat[i].steps == old_subpage_heat[i].steps);
        assert(subpage_heat[i].whole == old_subpage_heat[i].whole);
    }
}

static void forget(char *p, size_t bytes)
{
    old_subpage_forget(p, bytes);
    subpage_forget(p, bytes);
    compare();
}

static void heat(char *p, int write, unsigned steps)
{
    for (unsigned j = 0; j < steps; ++j) {
        char *a = NULL, *b = NULL;
        int result = old_subpage_hot(p, write, &a);
        assert(subpage_hot(p, write, &b) == result && a == b);
        assert(subpage_whole(p) == old_subpage_whole(p));
    }
    compare();
}

static void run_cases(size_t host)
{
    host_page_size = host;
    host_page_mask = host - 1;
    memset(old_subpage_heat, 0, sizeof(old_subpage_heat));
    memset(subpage_heat, 0, sizeof(subpage_heat));
    mapped_pe = 0;
    read_only = page(63) + page_size;
    heat(page(63), TRUE, SUBPAGE_HOT_STEPS);
    if (host > page_size) assert(!subpage_whole(page(63)));
    mapped_pe = 1;
    heat(page(63), TRUE, SUBPAGE_HOT_STEPS);
    heat(page(64), FALSE, SUBPAGE_HOT_STEPS + 3);
    assert(subpage_whole(page(63)) && subpage_whole(page(64)));
    forget(page(127), host);
    assert(subpage_whole(page(63)));
    forget(page(62), host);
    assert(subpage_whole(page(63)));
    forget(page(64) - 1, 2);
    if (host > page_size) assert(!subpage_whole(page(63)) && !subpage_whole(page(64)));
    assert(subpage_heat[subpage_slot(page(64))].steps == 3);
    heat(page(128), FALSE, 7);
    assert(!subpage_whole(page(64)));
    unsigned seed = 47;
    for (unsigned i = 0; i < 30000; ++i) {
        seed = seed * 1664525u + 1013904223u;
        unsigned n = (seed >> 8) % 192;
        mapped_pe = seed & 1;
        read_only = page(n) + page_size;
        heat(page(n), (seed >> 12) & 1, 1 + ((seed >> 16) & 255));
        size_t length = i % 4 ? (seed >> 16) % (16 * host + 1) : seed % (80 * host);
        forget(page((seed >> 16) % 192) + (seed & host_page_mask), length);
    }
    forget(page(4), 0);
    forget(page(8) + 1, 0);
    forget(page(7) + 1, 16 * host);
    forget(page(7) + 1, 16 * host + 1);
}

static uint64_t now(void)
{
    struct timespec ts;
    assert(!clock_gettime(CLOCK_MONOTONIC, &ts));
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static int by_time(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void benchmark(unsigned pages)
{
    enum { trials = 7, iterations = 200000 };
    double times[2][trials];
    void (*impl[2])(const void *, size_t) = {old_subpage_forget, subpage_forget};
    host_page_size = 16384;
    host_page_mask = host_page_size - 1;
    for (unsigned trial = 0; trial < trials; ++trial) {
        for (unsigned pass = 0; pass < 2; ++pass) {
            unsigned k = pass ^ (trial & 1);
            uint64_t start = now();
            for (unsigned i = 0; i < iterations; ++i) {
                char *p = page(i % 128);
                impl[k](p, pages * host_page_size);
            }
            times[k][trial] = (double)(now() - start) / iterations;
        }
    }
    for (unsigned i = 0; i < 2; ++i) qsort(times[i], trials, sizeof(double), by_time);
    printf("forget %u pages median ns/op old=%.2f new=%.2f\n",
           pages, times[0][trials / 2], times[1][trials / 2]);
}

int main(void)
{
    arena = aligned_alloc(65536, 288 * 65536);
    assert(arena);
    for (unsigned size = page_size; size <= 65536; size <<= 1) run_cases(size);
    puts("Wine subpage lookup: 150000 updates, thresholds, PE views, collisions, wrap and mixed ranges passed");
    benchmark(1);
    benchmark(4);
    benchmark(16);
    benchmark(64);
    benchmark(128);
    free(arena);
    return 0;
}
