/* SPDX-License-Identifier: GPL-3.0-or-later
 * cc -std=gnu11 -pthread -ffunction-sections -fdata-sections -Wl,--gc-sections \
 *    -I"$PW/wine/ps5" tests/test_wine_zero_commit.c "$PW/wine/ps5/pw_wine_dmem.c" -o test-zero
 */
#define _GNU_SOURCE
#include <assert.h>
#define __real_open open
#define __real_close close
#include "pw_wine_dmem_ps5.c"

enum { OK, ALLOC_FAIL, TEMP_FAIL, UNMAP_FAIL, FIXED_FAIL, RELEASE_FAIL, WRONG_ADDRESS };
static int fault, physical;
static int64_t used;
static void *alias;
static unsigned attempts, publications;
static unsigned char dirty[16 * PAGE];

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
    assert(dmem.lock && alignment == PAGE && prot == (PROT_READ | PROT_WRITE) && !alias);
    if (!flags) {
        assert(!*p);
        if (fault == TEMP_FAIL || fault == RELEASE_FAIL) {
            *p = MAP_FAILED;
            return -1;
        }
    } else {
        assert(flags == KERNEL_FIXED && *p);
        unsigned char check[16 * PAGE];
        assert(pread(physical, check, bytes, offset) == (ssize_t)bytes);
        for (size_t i = 0; i < bytes; i++) assert(check[i] == 0);
        ++publications;
        if (fault == FIXED_FAIL) return -1;
        if (fault == WRONG_ADDRESS) {
            flags = 0;
            *p = NULL;
        }
    }
    *p = mmap(*p, bytes, prot, MAP_SHARED | (flags ? MAP_FIXED : 0), physical, offset);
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
size_t sceKernelGetDirectMemorySize(void) { return 32 * PAGE; }
int sceKernelAvailableDirectMemorySize(int64_t start, int64_t end, size_t alignment, int64_t *at, size_t *bytes)
{
    (void)start; (void)end; (void)alignment; (void)at; (void)bytes;
    return -1;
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
    state = 1;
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
    assert(!munmap(raw, 33 * PAGE) && !close(physical));
    puts("Wine pre-zeroed 16-256 KiB, rejected overlaps, recovered aliases and published once to 16 callers");
}
