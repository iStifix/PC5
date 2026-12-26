/* SPDX-License-Identifier: GPL-3.0-or-later
 * cc -std=gnu11 -pthread -ffunction-sections -fdata-sections -Wl,--gc-sections \
 *    -I"$PW/wine/ps5" tests/test_wine_zero_commit.c "$PW/wine/ps5/pw_wine_dmem.c" -o test-zero
 */
#define _GNU_SOURCE
#include <assert.h>
#define __real_open open
#define __real_close close
#define __real_unlink unlink
#include "pw_wine_dmem_ps5.c"

enum { OK, ALLOC_FAIL, TEMP_FAIL, UNMAP_FAIL, FIXED_FAIL, RELEASE_FAIL, WRONG_ADDRESS, COMPAT_ONLY };
static int fault, physical;
static int64_t used;
static void *alias;
static unsigned attempts, publications;
static unsigned char dirty[16 * PAGE];
static const unsigned char *expected;

int sceKernelReserveVirtualRange(void **p, size_t bytes, int flags, size_t alignment)
{
    assert(alignment == PAGE && (flags & KERNEL_FIXED));
    return mmap(*p, bytes, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) != *p;
}
int sceKernelAllocateMainDirectMemory(size_t bytes, size_t alignment, int type, int64_t *offset)
{
    assert(dmem.lock && alignment == PAGE && type == MEMORY_TYPE && !alias);
    ++attempts;
    errno = ENOMEM;
    if (fault == ALLOC_FAIL) return -1;
    assert(bytes <= sizeof(dirty));
    assert(pwrite(physical, dirty, bytes, used) == (ssize_t)bytes);
    *offset = used;
    used += bytes;
    return 0;
}
int sceKernelMapDirectMemory(void **p, size_t bytes, int prot, int flags, int64_t offset, size_t alignment)
{
    assert(dmem.lock && alignment == PAGE && !alias);
    assert(prot == CPU_READ_WRITE || (!flags && prot == CPU_GPU_READ_WRITE));
    if (!flags) {
        assert(!*p);
        if (fault == TEMP_FAIL || fault == RELEASE_FAIL || (fault == COMPAT_ONLY && prot == CPU_READ_WRITE)) {
            *p = MAP_FAILED;
            return (int)0x80020016;
        }
    } else {
        assert(flags == KERNEL_FIXED && *p);
        unsigned char check[16 * PAGE];
        assert(pread(physical, check, bytes, offset) == (ssize_t)bytes);
        for (size_t i = 0; i < bytes; i++) assert(check[i] == (expected ? expected[i] : 0));
        ++publications;
        if (fault == FIXED_FAIL) return -1;
        if (fault == WRONG_ADDRESS) {
            flags = 0;
            *p = NULL;
        }
    }
    *p = mmap(*p, bytes, PROT_READ | PROT_WRITE, MAP_SHARED | (flags ? MAP_FIXED : 0), physical, offset);
    assert(*p != MAP_FAILED);
    if (!flags) alias = *p;
    else {
        /* A different core could start writing as soon as this map
         * becomes visible. A second memset here would erase its data. */
        ((unsigned char *)*p)[bytes-1] = 42;
    }
    return 0;
}
int sceKernelMprotect(const void *p, size_t bytes, int prot) { return mprotect((void *)p, bytes, prot); }
int sceKernelMunmap(void *p, size_t bytes)
{
    assert(dmem.lock);
    if (p == alias) {
        if (fault == UNMAP_FAIL) return -1;
        alias = NULL;
    }
    return munmap(p, bytes);
}
int sceKernelReleaseDirectMemory(int64_t offset, size_t bytes)
{
    assert(dmem.lock && !alias && offset + (int64_t)bytes == used);
    if (fault == RELEASE_FAIL) return -1;
    used -= bytes;
    return 0;
}
static size_t pool = (size_t)12 << 30, largest_extent;
static unsigned polls;
static int fail_poll, fragmented;
size_t sceKernelGetDirectMemorySize(void) { return pool; }
int sceKernelAvailableDirectMemorySize(int64_t start, int64_t end, size_t alignment, int64_t *at, size_t *bytes)
{
    if (fragmented) {
        assert(start >= 0 && end > start && (size_t)end <= pool && alignment == PAGE);
        ++polls;
        if (fragmented == 3) {
            *at = end + PAGE;
            *bytes = PAGE;
            return 0;
        }
        /* Each even page is a hole. Deliberately choose the leftmost
         * or rightmost hole on each query to stress the range stack. */
        int64_t lo = (start / PAGE + 1) & ~1LL, hi = (end / PAGE - 1) & ~1LL;
        if (lo > hi) return -1;
        *at = (fragmented == 1 ? lo : hi) * PAGE;
        *bytes = PAGE;
        return 0;
    }
    assert(!start && (size_t)end == pool && alignment == PAGE);
    ++polls;
    *at = 0;
    *bytes = largest_extent;
    errno = ENOMEM;
    return fail_poll;
}

static void test_pressure(void)
{
    const size_t window = 16u << 20, high = (size_t)8 << 30, low = 1536u << 20, band = 256u << 20;
    largest_extent = high + PAGE;
    errno = EDOM;
    assert(!__wine_ps5_private_pressure(PAGE) && polls == 1 && errno == EDOM);
    largest_extent = high;
    for (size_t n = PAGE; n < window; n += PAGE)
        assert(!__wine_ps5_private_pressure(PAGE) && polls == 1);
    assert(__wine_ps5_private_pressure(PAGE) == 1 && polls == 2);
    largest_extent = high + band - PAGE;
    assert(__wine_ps5_private_pressure(window + 1) == 1 && polls == 3);
    largest_extent += PAGE;
    assert(!__wine_ps5_private_pressure(window) && polls == 4);
    largest_extent = low;
    assert(__wine_ps5_private_pressure(window) == 2);
    largest_extent = low + band - PAGE;
    assert(__wine_ps5_private_pressure(window) == 2);
    largest_extent += PAGE;
    assert(__wine_ps5_private_pressure(window) == 1);
    fail_poll = 1;
    largest_extent = pool;
    assert(__wine_ps5_private_pressure(window) == 1 && errno == EDOM);
    fail_poll = 0;
    assert(!__wine_ps5_private_pressure(window));
    assert(polls == 9 && errno == EDOM);
}
static void test_recount(void)
{
    size_t capacity, extent;
    size_t original = pool;
    pool = 4096 * (size_t)PAGE;
    for (fragmented = 1; fragmented <= 2; ++fragmented) {
        int complete = 1;
        polls = 0;
        assert(free_bytes_until(pool, pool, &complete) < 2048 * PAGE && polls == 512 && !complete);
        polls = 0;
        assert(__wine_ps5_pool_recount(pool, &capacity, &extent) == 2048 * PAGE);
        assert(capacity == pool && extent == PAGE && polls <= 4097);
        polls = 0;
        assert(__wine_ps5_pool_recount(7 * PAGE, &capacity, &extent) == 7 * PAGE && polls <= 16);
    }
    assert(!pc5_free_bytes_bounded(pool, pool, 8192));
    fragmented = 0;
    pool = original;
    puts("Direct memory recount passed 2048 disjoint pages in both orders and rejected invalid ranges");
}
static void *race(void *addr)
{
    return (void *)(intptr_t)__wine_ps5_zero_commit(addr, PAGE);
}
int main(void)
{
    unsigned char *raw = mmap(NULL, 33 * PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(raw != MAP_FAILED);
    unsigned char *base = (void *)page_down(raw + PAGE);
    physical = memfd_create("zero-commit", 0);
    assert(physical >= 0 && !ftruncate(physical, 32 * PAGE));
    memset(dirty, 0xa5, sizeof(dirty));
    assert(!pw_wine_dmem_init(&dmem, &ops, runs, RUNS, 1));
    assert(!pw_wine_dmem_add_region(&dmem, (uintptr_t)base, 32 * PAGE, 1));
    assert(__wine_ps5_zero_commit(base, PAGE) == -1);
    assert(!__wine_ps5_can_defer(base, PAGE));
    assert(!__wine_ps5_private_pressure(PAGE) && !polls);
    state = 1;
    test_pressure();
    test_recount();
    assert(__wine_ps5_can_defer(base, 32 * PAGE));
    assert(!__wine_ps5_can_defer(base + 1, PAGE));
    assert(!__wine_ps5_can_defer(base, 33 * PAGE));
    assert(!__wine_ps5_can_defer(base, 0));
    dmem.run_capacity = 63;
    assert(!__wine_ps5_can_defer(base, 32 * PAGE));
    dmem.run_capacity = 64;
    assert(__wine_ps5_can_defer(base, 32 * PAGE));
    dmem.run_capacity = RUNS;
    assert(__wine_ps5_zero_commit(base + 1, PAGE) == -1);
    assert(__wine_ps5_zero_commit(base, PAGE - 1) == -1);
    assert(__wine_ps5_zero_commit(base, 17 * PAGE) == -1);
    assert(__wine_ps5_zero_commit(base + 31 * PAGE, 2 * PAGE) == -1);
    assert(__wine_ps5_zero_commit((void *)(UINTPTR_MAX - PAGE + 1), PAGE) == -1);
    assert(!attempts);
    for (fault = ALLOC_FAIL; fault <= WRONG_ADDRESS; ++fault) {
        errno = EDOM;
        assert(__wine_ps5_zero_commit(base, PAGE) == -1 && errno == EDOM);
        assert(!dmem.run_count && !dmem.stats.backed_bytes);
        if (fault == UNMAP_FAIL || fault == RELEASE_FAIL) {
            unsigned before = attempts;
            assert(__wine_ps5_zero_commit(base, PAGE) == -1 && attempts == before);
            assert(used == PAGE && zero_pending.bytes == PAGE);
        } else assert(!used && !alias && !zero_pending.bytes);
    }
    fault = OK;
    unsigned prior = publications;
    assert(!__wine_ps5_zero_commit(base + PAGE, 16 * PAGE));
    assert(publications == prior + 1 && base[17 * PAGE - 1] == 42 && dmem.run_count == 1);
    memset(base + PAGE, 0x57, 16 * PAGE);
    unsigned before = attempts;
    assert(__wine_ps5_zero_commit(base, 2 * PAGE) == -1);
    assert(__wine_ps5_zero_commit(base + PAGE, PAGE) == -1);
    assert(__wine_ps5_zero_commit(base + 16 * PAGE, 2 * PAGE) == -1);
    assert(!pw_wine_dmem_adopt(&dmem, (uintptr_t)base + 20 * PAGE, PAGE));
    assert(__wine_ps5_can_defer(base, PAGE));
    assert(!__wine_ps5_can_defer(base, 2 * PAGE));
    assert(!__wine_ps5_can_defer(base + 2 * PAGE, PAGE));
    assert(!__wine_ps5_can_defer(base + 16 * PAGE, 2 * PAGE));
    assert(__wine_ps5_can_defer(base + 17 * PAGE, 3 * PAGE));
    assert(!__wine_ps5_can_defer(base + 17 * PAGE, 4 * PAGE));
    assert(!__wine_ps5_can_defer(base + 20 * PAGE, PAGE));
    assert(__wine_ps5_zero_commit(base + 20 * PAGE, PAGE) == -1);
    dmem.run_capacity = dmem.run_count;
    assert(__wine_ps5_zero_commit(base, PAGE) == -1 && dmem.stats.table_full);
    assert(attempts == before && dmem.stats.backed_bytes == 16 * PAGE);
    for (size_t i = PAGE; i < 17 * PAGE; ++i) assert(base[i] == 0x57);
    dmem.run_capacity = RUNS;
    pthread_t threads[16];
    unsigned winners = 0;
    for (unsigned i = 0; i < 16; ++i) assert(!pthread_create(&threads[i], NULL, race, base + 17 * PAGE));
    for (unsigned i = 0; i < 16; ++i) {
        void *result;
        assert(!pthread_join(threads[i], &result));
        if (!result) ++winners;
        else assert((intptr_t)result == -1);
    }
    assert(winners == 1 && attempts == before + 1 && dmem.run_count == 2);
    assert(base[18 * PAGE - 1] == 42 && dmem.stats.backed_bytes == 17 * PAGE);
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)base, 32 * PAGE, 0));
    assert(!used && !dmem.run_count && !dmem.stats.backed_bytes);
    /* Adjacent physical blocks coalesced into one release. */
    assert(dmem.stats.allocations == dmem.stats.releases + 1);
    assert(zero_events[ZERO_REGION].count && zero_events[ZERO_FULL].count);
    assert(zero_events[ZERO_OVERLAP].count && zero_events[ZERO_CALLER].count);
    assert(zero_events[ZERO_ALLOC].count && zero_events[ZERO_FIXED].count);
    assert(zero_events[ZERO_ALIAS].rc == 0x80020016u && zero_events[ZERO_COMPAT].count);
    assert(zero_events[ZERO_ALIAS].protection == CPU_READ_WRITE);
    assert(zero_events[ZERO_COMPAT].protection == CPU_GPU_READ_WRITE);
    assert(zero_events[ZERO_TARGET].count && zero_events[ZERO_UNMAP].count && zero_events[ZERO_RELEASE].count);
    assert(__wine_ps5_restore_commit(base, NULL, PAGE) == -1);
    assert(__wine_ps5_restore_commit(base, base - 1, PAGE) == -1);
    assert(__wine_ps5_restore_commit(base, base + 1, PAGE) == -1);
    static unsigned char snapshot[16 * PAGE];
    for (size_t i = 0; i < sizeof(snapshot); ++i) snapshot[i] = (unsigned char)(i * 53 + 1);
    expected = snapshot;
    fault = FIXED_FAIL;
    assert(__wine_ps5_restore_commit(base, snapshot, PAGE) == -1);
    assert(!used && !dmem.run_count && !dmem.stats.backed_bytes);
    fault = COMPAT_ONLY;
    prior = publications;
    assert(!__wine_ps5_restore_commit(base, snapshot, sizeof(snapshot)));
    assert(!memcmp(base, snapshot, sizeof(snapshot)-1) && base[sizeof(snapshot)-1] == 42);
    assert(map_protection == CPU_READ_WRITE && zero_events[ZERO_RECOVERED].count == 1);
    assert(publications == prior + 1 && dmem.stats.backed_bytes == sizeof(snapshot));
    assert(__wine_ps5_restore_commit(base, snapshot, PAGE) == -1);
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)base, sizeof(snapshot), 0));
    expected = NULL;
    assert(!__wine_ps5_zero_commit(base, PAGE));
    assert(!base[0] && base[PAGE-1] == 42 && zero_events[ZERO_RECOVERED].count == 2);
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)base, PAGE, 0));
    assert(!used && !dmem.run_count && !dmem.stats.backed_bytes);
    zero_report();
    zero_report();
    assert(zero_events[ZERO_RECOVERED].reported == 2);
    assert(!munmap(raw, 33 * PAGE) && !close(physical));
    puts("Wine initialized 16-256 KiB, rejected overlaps, restored contents and published once to 16 callers");
}
