/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Real Wine protection-cache code, mock native page size and protection call.
 * Allocate actual leaves so ASan can detect reads beyond either endpoint. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

typedef uint64_t ULONG64;
typedef int BOOL;
enum { TRUE = 1, FALSE = 0, PAGE = 16384, LEAF = 65536 };
static unsigned fail_maps, map_calls, protect_calls;
static int fail_protect;

static void *mock_map(void *p, size_t bytes, int prot, int flags, int fd, off_t off)
{
    assert(!p && prot == (PROT_READ | PROT_WRITE) && flags == (MAP_PRIVATE | MAP_ANON));
    assert(fd == -1 && !off);
    map_calls++;
    if (fail_maps) {
        --fail_maps;
        errno = ENOMEM;
        return MAP_FAILED;
    }
    void *data = calloc(1, bytes);
    assert(data);
    return data;
}

static int host_mprotect(void *p, size_t n, int prot)
{
    (void)p;
    (void)n;
    (void)prot;
    protect_calls++;
    if (!fail_protect) return 0;
    errno = EACCES;
    return -1;
}

#define mmap mock_map
/* Wine learns the host page size at runtime. A compile-time constant
 * here would let the optimizer remove the divisions in the reference. */
static volatile size_t runtime_page = PAGE;
#define sysconf(n) runtime_page
#include "vm.inc"
#undef sysconf
#undef mmap

static void *address(size_t page) { return (void *)(page * PAGE); }

static void compare_leaves(void)
{
    assert(host_prot_leaf_count == old_host_prot_leaf_count);
    for (size_t i = 0; i < host_prot_leaf_count; ++i) {
        assert(!!host_prot_leaves[i] == !!old_host_prot_leaves[i]);
        if (host_prot_leaves[i])
            assert(!memcmp(host_prot_leaves[i], old_host_prot_leaves[i], LEAF));
    }
    assert(!memcmp(vm_stats, old_vm_stats, sizeof(vm_stats)));
}

static void compare_record(void *p, size_t len, unsigned char value, unsigned failures)
{
    fail_maps = failures;
    map_calls = 0;
    old_host_prot_record(p, len, value);
    unsigned calls = map_calls;
    fail_maps = failures;
    map_calls = 0;
    host_prot_record(p, len, value);
    assert(map_calls == calls);
}

static void compare_call(void *p, size_t len, int prot)
{
    errno = EDOM;
    protect_calls = 0;
    int ref = old_counted_mprotect(p, len, prot);
    int old_errno = errno;
    unsigned calls = protect_calls;
    errno = EDOM;
    protect_calls = 0;
    assert(counted_mprotect(p, len, prot) == ref && errno == old_errno && protect_calls == calls);
}

static void test_cache(void)
{
    const int rw = PROT_READ | PROT_WRITE;
    unsigned char known = HOST_PROT_KNOWN | rw;
    compare_record(address(LEAF - 6), 14 * PAGE, known, 2);
    compare_leaves();
    assert(!host_prot_unchanged(address(LEAF - 6), 14 * PAGE, rw));
    assert(host_prot_unchanged(address(LEAF - 4), 12 * PAGE, rw));
    compare_record(address(2 * LEAF - 1), 2 * PAGE, known, 1);
    assert(!host_prot_unchanged(address(2 * LEAF - 1), 2 * PAGE, rw));
    assert(!host_prot_leaves[2]);
    compare_record(address(2 * LEAF), LEAF * (size_t)PAGE, 0, 0);
    assert(!host_prot_leaves[2] && !map_calls);
    compare_record(address(LEAF - 3), (LEAF + 12) * (size_t)PAGE, known, 0);
    assert(host_prot_unchanged(address(LEAF - 3), (LEAF + 12) * (size_t)PAGE, rw));
    for (unsigned n = 1; n <= 33; ++n) {
        size_t start = LEAF - (n + 1) / 2;
        for (unsigned i = 0; i < n; ++i) {
            compare_record(address(start + i), PAGE, HOST_PROT_KNOWN, 0);
            assert(!host_prot_unchanged(address(start), n * PAGE, rw));
            compare_record(address(start + i), PAGE, known, 0);
            assert(host_prot_unchanged(address(start), n * PAGE, rw));
        }
    }
    /* Hit every byte in each four-word chunk, including the final byte
     * before the leaf boundary, then force a short unaligned tail. */
    compare_record(address(LEAF - 64), 67 * PAGE, known, 0);
    for (unsigned i = 0; i < 67; ++i) {
        size_t begin = LEAF - 64;
        compare_record(address(begin + i), PAGE, 0, 0);
        assert(!host_prot_unchanged(address(begin), 67 * PAGE, rw));
        compare_record(address(begin + i), PAGE, known, 0);
        assert(host_prot_unchanged(address(begin), 67 * PAGE, rw));
    }
    compare_call(address(LEAF - 2), 4 * PAGE, rw);
    assert(!protect_calls);
    fail_protect = 1;
    compare_call(address(LEAF - 2), 4 * PAGE, PROT_EXEC);
    assert(protect_calls && !host_prot_unchanged(address(LEAF - 2), 4 * PAGE, rw));
    fail_protect = 0;
    compare_call(address(LEAF - 2), 4 * PAGE, rw);
    assert(protect_calls);
    compare_call(address(1), 0, rw);
    compare_call(address(host_prot_leaf_count * LEAF), PAGE, rw);
    unsigned seed = 15;
    for (unsigned i = 0; i < 12000; ++i) {
        seed = seed * 1664525u + 1013904223u;
        void *p = (void *)((uintptr_t)(seed % (4 * LEAF)) * PAGE + (seed >> 21));
        size_t size = 1 + ((seed >> 7) % (300 * PAGE));
        fail_protect = !(i % 23);
        if (i % 5) compare_call(p, size, (seed >> 14) & 7);
        else compare_record(p, size, 0, 0);
    }
    compare_leaves();
    assert(!host_prot_unchanged((void *)(UINTPTR_MAX - PAGE + 1), 2 * PAGE, rw));
    puts("Native VM cache: leaf boundaries, failure retries, invalidation and 12000 mixed operations passed");
}

static uint64_t clock_ns(void)
{
    struct timespec now;
    assert(!clock_gettime(CLOCK_MONOTONIC, &now));
    return (uint64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

static int by_time(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void bench(size_t pages)
{
    enum { trials = 7 };
    size_t length = pages * PAGE;
    unsigned iterations = 5000000 / pages;
    if (iterations > 500000) iterations = 500000;
    double times[2][2][trials];
    void (*record[2])(const void *, size_t, unsigned char) = {old_host_prot_record, host_prot_record};
    BOOL (*check[2])(const void *, size_t, int) = {old_host_prot_unchanged, host_prot_unchanged};
    for (unsigned t = 0; t < trials; ++t) {
        for (unsigned pass = 0; pass < 2; ++pass) {
            unsigned k = pass ^ (t & 1), sum = 0;
            uint64_t start = clock_ns();
            for (unsigned i = 0; i < iterations; ++i)
                record[k](address(LEAF - 3 + (i & 7)), length, HOST_PROT_KNOWN | (i & 7));
            times[0][k][t] = (double)(clock_ns() - start) / iterations;
            record[k](address(LEAF - 3), length + 7 * PAGE, HOST_PROT_KNOWN | PROT_READ);
            start = clock_ns();
            for (unsigned i = 0; i < iterations; ++i)
                sum += check[k](address(LEAF - 3 + (i & 7)), length, PROT_READ);
            times[1][k][t] = (double)(clock_ns() - start) / iterations;
            assert(sum == iterations);
        }
    }
    for (unsigned op = 0; op < 2; ++op) {
        for (unsigned k = 0; k < 2; ++k) qsort(times[op][k], trials, sizeof(double), by_time);
        printf("%s %zu pages: median ns/op old=%.2f new=%.2f\n",
               op ? "check" : "record", pages, times[op][0][trials / 2], times[op][1][trials / 2]);
    }
}

/* Measure the exported protection path with the same mock platform and
 * counters on both sides. A hit must skip the platform, an alternating
 * protection must call it once, and a failed update must invalidate it. */
static void bench_protect(size_t pages)
{
    enum { hit, change, failed, trials = 9 };
    const unsigned iterations = pages > 64 ? 20000 : 300000;
    int (*protect[2])(void *, size_t, int) = {old_counted_mprotect, counted_mprotect};
    void *addr = address(LEAF + 16);
    size_t length = pages * PAGE;
    const char *const names[] = {"hit", "change", "failure"};
    double samples[2][trials];

    for (unsigned mode = hit; mode <= failed; ++mode) {
        for (unsigned trial = 0; trial < trials; ++trial) {
            for (unsigned pass = 0; pass < 2; ++pass) {
                unsigned k = pass ^ (trial & 1);
                fail_protect = 0;
                assert(!protect[k](addr, length, PROT_READ));
                fail_protect = mode == failed;
                protect_calls = 0;
                unsigned errors = 0;
                uint64_t start = clock_ns();
                for (unsigned i = 0; i < iterations; ++i) {
                    int prot = mode == hit || (i & 1) ? PROT_READ : PROT_WRITE;
                    errors += protect[k](addr, length, prot) != 0;
                }
                samples[k][trial] = (double)(clock_ns() - start) / iterations;
                assert(protect_calls == (mode == hit ? 0u : iterations));
                assert(errors == (mode == failed ? iterations : 0u));
            }
        }
        for (unsigned k = 0; k < 2; ++k)
            qsort(samples[k], trials, sizeof(double), by_time);
        printf("protect %s %zu pages: median ns/op old=%.2f new=%.2f\n",
               names[mode - hit], pages, samples[0][trials / 2], samples[1][trials / 2]);
    }
    fail_protect = 0;
}

int main(void)
{
    test_cache();
    bench(1);
    bench(2);
    bench(4);
    bench(8);
    bench(64);
    bench(4096);
    bench_protect(1);
    bench_protect(4);
    bench_protect(64);
    bench_protect(4096);
    for (size_t i = 0; i < host_prot_leaf_count; ++i) {
        free(old_host_prot_leaves[i]);
        free(host_prot_leaves[i]);
    }
    free(old_host_prot_leaves);
    free(host_prot_leaves);
    return 0;
}
