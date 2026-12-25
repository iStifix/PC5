/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#define PC5_TEST_FRESH_RUN
#include <stddef.h>
static size_t extent;
#include "kernel.inc"

static void policy(unsigned mb)
{
    extent = (size_t)mb << 20;
    __wine_ps5_private_pressure(32u << 20);
    assert(pc5_fresh.width == (mb >= 32 ? 16 : mb >= 4 ? 8 : 0));
}

static void touch(unsigned i, unsigned n)
{
    assert(i + n <= PAGES);
    unsigned char *p = base + i * PAGE;
    assert(!__wine_ps5_zero_commit(p, n * PAGE));
    for (unsigned j = 0; j < n * PAGE; ++j) assert(p[j] == 0);
    for (unsigned j = 0; j < n; ++j) memset(p + j * PAGE, 1 + i + j, PAGE);
}

static void cleanup(void)
{
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)base, PAGES * PAGE, 0));
    policy(1);
    assert(!pages && !alias && !dmem.run_count && !dmem.stats.backed_bytes && !pc5_fresh.left);
}

/* Interleave the same number of short-lived CPU pages and longer-lived
 * external pages, then evict the CPU FIFO. Count the disjoint holes. */
static unsigned interleave(int enabled, unsigned *holes, unsigned *longest)
{
    enum { N = 24 };
    int64_t external[N];
    policy(enabled ? 64 : 1);
    unsigned before = allocation_calls;
    for (unsigned i = 0; i < N; ++i) {
        touch(i, 1);
        dmem.lock = 1;
        assert(!sceKernelAllocateMainDirectMemory(PAGE, PAGE, MEMORY_TYPE, &external[i]));
        dmem.lock = 0;
    }
    unsigned cpu = allocation_calls - before - N;
    assert(dmem.stats.backed_bytes == N * PAGE);
    assert(pages == 2 * N + (int)pc5_fresh.left);
    for (unsigned i = 0; i < N; ++i) {
        assert(!__wine_ps5_spill_commit(base + i * PAGE, snapshot));
        for (unsigned k = 0; k < PAGE; ++k) assert(snapshot[k] == 1+i);
    }
    policy(1);
    assert(pages == N);
    *holes = *longest = 0;
    unsigned run = 0;
    for (unsigned i = 0; i < (unsigned)external[N-1] / PAGE; ++i) {
        if (occupied[i]) run = 0;
        else {
            if (!run) ++*holes;
            ++run;
            if (run > *longest) *longest = run;
        }
    }
    dmem.lock = 1;
    for (unsigned i = 0; i < N; ++i) assert(!sceKernelReleaseDirectMemory(external[i], PAGE));
    dmem.lock = 0;
    cleanup();
    return cpu;
}

static void test_placement(void)
{
    unsigned old, old_run, grouped, grouped_run;
    unsigned baseline = interleave(0, &old, &old_run);
    unsigned calls = interleave(1, &grouped, &grouped_run);
    assert(baseline == 24 && old == 24 && old_run == 1);
    assert(calls == 4 && grouped == 4 && grouped_run >= 15);
    printf("Wine cold FIFO model, 24 interleaved first touches: kernel allocations %u -> %u,"
           " holes %u -> %u, longest %u -> %u KiB\n", baseline, calls, old, grouped, old_run*16, grouped_run*16);
}

static void prime(void)
{
    policy(64);
    touch(0, 1);
    touch(1, 4);
    touch(5, 2);
    assert(pc5_fresh.split == 1 && pc5_fresh.left == 13);
    assert(pages == 20 && dmem.stats.backed_bytes == 7 * PAGE);
}

static void test_pressure(void)
{
    prime();
    assert(pw_wine_dmem_try_service(&dmem, pc5_usage_dmem));
    assert(pc5_usage.reserve == 13 * PAGE && pc5_usage.direct == 7 * PAGE);
    policy(6);
    assert(!pc5_fresh.left && pages == 7);
    touch(7,1); touch(8,1); touch(9,1);
    assert(pc5_fresh.left == 7);
    size_t capacity, largest;
    unsigned flags, queries;
    __wine_ps5_pool_recount_ex(2 * PAGE, &capacity, &largest, &flags, &queries);
    assert(!pc5_fresh.width && !pc5_fresh.left && pages == 10);
    for (unsigned i=0; i<10; ++i) assert(base[i*PAGE+123] == i+1);
}

static void test_failure(void)
{
    prime();
    fault = TARGET_FAIL;
    assert(__wine_ps5_zero_commit(base + 7*PAGE, PAGE) < 0);
    assert(pages == 19 && pc5_fresh.left == 12 && !zero_pending.bytes);
    fault = RELEASE_FAIL;
    policy(0);
    assert(pc5_fresh.left == 12 && pages == 19);
    fault = OK;
    policy(0);
    assert(!pc5_fresh.left && pages == 7);
    policy(64);
    touch(7,1); touch(8,1);
    allocation_error = (int)0x8002000c;
    assert(__wine_ps5_zero_commit(base + 9*PAGE, PAGE) == -ENOMEM);
    assert(pc5_fresh.backoff && !pc5_fresh.left && pages == 9);
    allocation_error = 0;
    touch(9,1);
    assert(pages == 10);
}

static void test_probe(void)
{
    policy(64);
    touch(0,1); touch(1,1);
    fault = RELEASE_FAIL;
    touch(2,1);
    assert(pc5_fresh.split < 0 && pc5_fresh.left == 16 && pages == 19);
    fault = OK;
    policy(1);
    assert(!pc5_fresh.left && pages == 3);
    policy(64);
    touch(3,1); touch(4,1); touch(5,1);
    assert(pages == 6 && !pc5_fresh.left);
}

static void test_credit(void)
{
    prime();
    memset(snapshot, 33, PAGE);
    const unsigned before = allocation_calls;
    assert(!__wine_ps5_restore_commit(base + 7*PAGE, snapshot, PAGE));
    assert(pc5_fresh.left == 13 && allocation_calls == before + 1);
    assert(!memcmp(snapshot, base + 7*PAGE, PAGE));
    __wine_ps5_fault_recycle(1);
    assert(!__wine_ps5_spill_commit(base + 2*PAGE, snapshot));
    __wine_ps5_fault_recycle(0);
    assert(fault_bank.credit == 1 && fault_bank.count == 1);
    touch(8,1);
    assert(!fault_bank.credit && !fault_bank.count && pc5_fresh.left == 13);
    assert(snapshot[0] == 3 && base[4*PAGE+9] == 5 && base[8*PAGE+2] == 9);
}

static void test_shutdown(void)
{
    prime();
    dmem.lock = 1;
    __wine_ps5_fault_drain();
    assert(pc5_fresh.left == 13 && fault_bank.closing);
    dmem.lock = 0;
    __wine_ps5_fault_drain();
    __wine_ps5_fault_drain();
    assert(!pc5_fresh.left && pages == 7);
    touch(7,1); touch(8,1); touch(9,1);
    assert(!pc5_fresh.left && pages == 10);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    unsigned char *raw = mmap(NULL, RAW_BYTES, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(raw != MAP_FAILED);
    base = (void *)page_down(raw + PAGE);
    physical = memfd_create("private-runs", 0);
    assert(physical >= 0 && !ftruncate(physical, PAGES * PAGE));
    assert(!pw_wine_dmem_init(&dmem, &ops, runs, RUNS, 1));
    assert(!pw_wine_dmem_add_region(&dmem, (uintptr_t)base, PAGES * PAGE, 1));
    state = 1;
    if (!strcmp(argv[1], "placement")) test_placement();
    else if (!strcmp(argv[1], "pressure")) test_pressure();
    else if (!strcmp(argv[1], "failure")) test_failure();
    else if (!strcmp(argv[1], "probe")) test_probe();
    else if (!strcmp(argv[1], "credit")) test_credit();
    else if (!strcmp(argv[1], "shutdown")) test_shutdown();
    else abort();
    cleanup();
    assert(!munmap(raw, RAW_BYTES) && !close(physical));
}
