/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <time.h>
#include "pw_wine_dmem.c"

enum { PAGE = 16384, CAPACITY = 2048 };
static PwWineDmem dmem;
static PwWineDmemRun runs[CAPACITY];
static int state = 1, fail, checking;
static uint64_t digest, next_phys;
static unsigned external_calls, owned_calls;

static void mix(uint64_t n)
{
    digest = (digest ^ n) * UINT64_C(1099511628211);
}

static int record(int kind, uintptr_t address, size_t bytes, uint64_t parameter)
{
    if (checking) {
        assert(dmem.lock == (kind != 0));
        mix(kind);
        mix(address);
        mix(bytes);
        mix(parameter);
    }
    return fail == kind ? -1 : 0;
}

static int external(void *p, size_t bytes, int prot)
{
    external_calls++;
    return record(0, (uintptr_t)p, bytes, prot);
}

static int reserve(void *ctx, uintptr_t addr, size_t size)
{
    (void)ctx;
    return record(1, addr, size, 0);
}

static int allocate(void *ctx, size_t size, int64_t *offset)
{
    (void)ctx;
    *offset = next_phys;
    next_phys += size;
    return record(2, *offset, size, 0);
}

static int map(void *ctx, uintptr_t addr, size_t size, int64_t offset)
{
    (void)ctx;
    return record(3, addr, size, offset);
}

static int map_file(void *ctx, uintptr_t addr, size_t size, int64_t offset)
{
    (void)ctx;
    return record(4, addr, size, offset);
}

static int protect(void *ctx, uintptr_t addr, size_t size, unsigned prot)
{
    (void)ctx;
    owned_calls++;
    return record(5, addr, size, prot);
}

static int unmap(void *ctx, uintptr_t addr, size_t size)
{
    (void)ctx;
    return record(6, addr, size, 0);
}

static int release(void *ctx, int64_t offset, size_t size)
{
    (void)ctx;
    return record(7, offset, size, 0);
}

#define mprotect external
#include "adapter.inc"
#undef mprotect

static void reset(unsigned capacity)
{
    const PwWineDmemOps ops = {NULL, PAGE, reserve, allocate, map, protect, unmap, release, NULL, NULL};
    assert(!pw_wine_dmem_init(&dmem, &ops, runs, capacity, 0));
    fail = -1;
    next_phys = 0;
    external_calls = owned_calls = 0;
}

static void snapshot(int result)
{
    assert(!dmem.lock && dmem.run_count <= dmem.run_capacity);
    mix(result);
    mix(errno);
    mix(dmem.run_count);
    for (unsigned i = 0; i < dmem.run_count; ++i) {
        if (i) assert(end_of(&runs[i - 1]) <= runs[i].address);
        mix(runs[i].address);
        mix(runs[i].bytes);
        mix(runs[i].offset);
    }
    const unsigned char *stats = (const unsigned char *)&dmem.stats;
    for (size_t i = 0; i < sizeof(dmem.stats); ++i) mix(stats[i]);
}

static void test_ranges(void)
{
    checking = 1;
    reset(CAPACITY);
    assert(!pw_wine_dmem_add_region(&dmem, 8 * PAGE, 2 * PAGE, 1));
    assert(!pw_wine_dmem_add_region(&dmem, 2 * PAGE, 2 * PAGE, 1));
    assert(!pw_wine_dmem_adopt(&dmem, 2 * PAGE, 2 * PAGE));
    assert(!pw_wine_dmem_adopt(&dmem, 8 * PAGE, 2 * PAGE));
    errno = EDOM;
    assert(!protect_range((void *)(PAGE + 3), 10 * PAGE - 7, 0x41, map_file));
    assert(errno == EDOM && external_calls == 3 && owned_calls == 2);
    fail = 5;
    assert(protect_range((void *)PAGE, 10 * PAGE, 1, map) == -1);
    assert(errno == ENOMEM && external_calls == 6 && owned_calls == 4);
    assert(dmem.stats.failures == 2);
    fail = -1;
    assert(!pw_wine_dmem_add_region(&dmem, 4 * PAGE, 4 * PAGE, 1));
    assert(dmem.regions == 1);
    assert(!protect_range((void *)(2 * PAGE), 8 * PAGE, 0, map));
    assert(!dmem.stats.allocations);
    assert(!protect_range((void *)(2 * PAGE), 8 * PAGE, 3, map_file));
    assert(dmem.stats.allocations == 1 && dmem.stats.backed_bytes == 4 * PAGE);
    snapshot(0);
    assert(pw_wine_dmem_replace(&dmem, 2 * PAGE + 1, PAGE, 1) == -1);
    assert(pw_wine_dmem_adopt(&dmem, 2 * PAGE, 0) == -1);
    assert(pw_wine_dmem_replace(&dmem, UINTPTR_MAX - PAGE + 1, PAGE, 1) == -1);

    reset(2);
    assert(!pw_wine_dmem_add_region(&dmem, PAGE, 8 * PAGE, 1));
    assert(!pw_wine_dmem_replace(&dmem, PAGE, 8 * PAGE, 3));
    assert(pw_wine_dmem_replace(&dmem, 2 * PAGE, PAGE, 3) == -1);
    assert(pw_wine_dmem_adopt(&dmem, 2 * PAGE, PAGE) == -1);
    assert(dmem.stats.table_full == 2 && dmem.run_count == 1);
    assert(!pw_wine_dmem_replace(&dmem, 2 * PAGE, PAGE, 0));
    assert(protect_range((void *)(2 * PAGE), PAGE, 3, map) == -1);
    assert(dmem.stats.table_full == 3 && dmem.run_count == 2);
    snapshot(-1);

    reset(64);
    for (unsigned i = 0; i < 8; ++i)
        assert(!pw_wine_dmem_add_region(&dmem, (1 + (i * 5 % 8) * 12) * PAGE, 10 * PAGE, 1));
    uint32_t seed = 17;
    for (unsigned i = 0; i < 16000; ++i) {
        seed = seed * 1664525u + 1013904223u;
        uintptr_t addr = ((seed >> 16) % 99) * PAGE;
        size_t bytes = ((seed >> 8) % 22 + 1) * PAGE;
        unsigned mode = (seed >> 23) & 7;
        fail = i % 9 ? -1 : (int)((seed >> 12) & 7);
        errno = EDOM;
        switch (i % 5) {
        case 0: snapshot(pw_wine_dmem_replace(&dmem, addr, bytes, mode)); break;
        case 1: snapshot(pw_wine_dmem_adopt(&dmem, addr, bytes)); break;
        case 2: snapshot(pw_wine_dmem_protect(&dmem, addr, bytes, mode)); break;
        default: snapshot(protect_range((void *)(addr + (seed & 255)), bytes, mode, i & 1 ? map_file : map));
        }
    }
    checking = 0;
}

static uint64_t now(void)
{
    struct timespec ts;
    assert(!clock_gettime(CLOCK_MONOTONIC, &ts));
    return ts.tv_sec * UINT64_C(1000000000) + ts.tv_nsec;
}

static double bench(unsigned regions, int outside, int replace)
{
    enum { tries = 200000 };
    reset(CAPACITY);
    for (unsigned i = 0; i < regions; ++i)
        assert(!pw_wine_dmem_add_region(&dmem, (i * 4096 + 1) * PAGE, 3072 * PAGE, 1));
    uintptr_t base = ((regions - 1) * 4096 + 1) * PAGE;
    for (unsigned i = 0; i < 1024; ++i)
        assert(!pw_wine_dmem_adopt(&dmem, base + 2 * i * PAGE, PAGE));
    uint64_t tick = now();
    for (unsigned i = 0; i < tries; ++i) {
        uintptr_t addr = base + (outside ? 3500 : ((i * 17u) % 1024) * 2) * PAGE;
        if (replace) assert(!pw_wine_dmem_replace(&dmem, addr + PAGE, PAGE, 0));
        else assert(!protect_range((void *)addr, PAGE, (i & 3) + 1, map));
    }
    double result = (double)(now() - tick) / tries;
    if (!replace) assert((outside ? external_calls : owned_calls) == tries);
    return result;
}

int main(void)
{
    test_ranges();
    printf("%llu", (unsigned long long)digest);
    printf(" %.4f", bench(1, 0, 0));
    printf(" %.4f", bench(32, 0, 0));
    printf(" %.4f", bench(32, 1, 0));
    printf(" %.4f\n", bench(32, 0, 1));
    return 0;
}
