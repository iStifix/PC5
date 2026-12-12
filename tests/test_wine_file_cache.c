/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise PC5's actual read-only pager with real Linux shared-memory aliases,
 * the PS5's 16 KiB granularity and a deliberately tiny physical pool. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

enum { PAGE = 16384, KERNEL_FIXED = 16, KERNEL_NO_OVERWRITE = 128, MEMORY_TYPE = 12, POOL = 1024 };
static int phys, dmem, state = 1, map_protection = PROT_READ | PROT_WRITE;
static int occupied[POOL], count, fail_publication, refuse_reservation;
static unsigned allocation_calls, released;
static size_t available;
static int pw_wine_dmem_owns(int *d, uintptr_t base, size_t bytes)
{
    return d == &dmem && base && !(bytes % PAGE);
}
static size_t page_span(const void *base, size_t bytes)
{
    assert(!((uintptr_t)base % PAGE));
    return (bytes + PAGE - 1) & ~(size_t)(PAGE - 1);
}
static size_t sceKernelGetDirectMemorySize(void) { return (size_t)12 << 30; }
static size_t free_bytes_until(size_t pool, size_t threshold)
{
    assert(pool >= available);
    assert(threshold == (512u << 20) || threshold == (1024u << 20) + 1u);
    return available > threshold ? threshold : available;
}
static int sceKernelAllocateMainDirectMemory(size_t bytes, size_t align, int type, int64_t *offset)
{
    assert(align == PAGE && type == MEMORY_TYPE && bytes && !(bytes % PAGE));
    allocation_calls++;
    for (size_t i = 0, run = 0; i < POOL; ++i) {
        run = occupied[i] ? 0 : run + 1;
        if (run * PAGE < bytes) continue;
        *offset = (int64_t)(i + 1 - run) * PAGE;
        for (size_t j = i + 1 - run; j <= i; ++j) { occupied[j] = 1; count++; }
        return 0;
    }
    return -1;
}
static int sceKernelReleaseDirectMemory(int64_t phys_offset, size_t bytes)
{
    released++;
    for (size_t i = 0; i < bytes; i += PAGE) {
        unsigned j = (unsigned)((phys_offset + (int64_t)i) / PAGE);
        assert(j < POOL && occupied[j]);
        occupied[j] = 0;
        count--;
    }
    return 0;
}
static int sceKernelMapDirectMemory(void **at, size_t n, int prot, int flags, int64_t off, size_t align)
{
    assert(align == PAGE && !(off % PAGE));
    if (flags) {
        assert(prot == PROT_READ && flags == KERNEL_FIXED);
        if (fail_publication) return -1;
    } else assert(!*at && prot == (PROT_READ | PROT_WRITE));
    void *p = mmap(*at, n, prot, MAP_SHARED | (flags ? MAP_FIXED : 0), phys, off);
    if (p == MAP_FAILED) return -1;
    *at = p;
    return 0;
}
static int sceKernelReserveVirtualRange(void **at, size_t n, int flags, size_t align)
{
    assert(flags == (KERNEL_FIXED | KERNEL_NO_OVERWRITE) && align == PAGE);
    if (refuse_reservation) return -1;
    return mmap(*at, n, PROT_NONE, MAP_ANONYMOUS | MAP_PRIVATE | MAP_FIXED_NOREPLACE, -1, 0) != *at;
}
static int sceKernelMunmap(void *base, size_t size) { return munmap(base, size); }
#define __real_open open
#define __real_close close
#include "pw_wine_file_cache.h"

int main(void)
{
    enum { BLOCKS = 96, LENGTH = BLOCKS * FILE_BLOCK + 173 };
    char tmp[] = "/tmp/pc5-pager-XXXXXX", folder[256], file[512];
    assert(mkdtemp(tmp));
    snprintf(folder, sizeof(folder), "%s/Game Data", tmp);
    assert(!mkdir(folder, 0700));
    snprintf(file, sizeof(file), "%s/world.pak", folder);
    int fd = open(file, O_RDWR | O_CREAT | O_EXCL, 0600);
    assert(fd >= 0);
    static unsigned char block[FILE_BLOCK];
    for (int i = 0; i <= BLOCKS; i++) {
        size_t size = i < BLOCKS ? FILE_BLOCK : 173;
        memset(block, i + 1, size);
        assert(write(fd, block, size) == (ssize_t)size);
    }
    phys = memfd_create("pool", 0);
    assert(phys >= 0 && !ftruncate(phys, POOL * PAGE));
    const size_t reserve = LENGTH + PAGE * 2;
    void *raw = mmap(NULL, reserve, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(raw != MAP_FAILED);
    unsigned char *base = (void *)(((uintptr_t)raw + PAGE - 1) & ~(uintptr_t)(PAGE - 1));
    assert(!__wine_ps5_file_begin(base, LENGTH, 0, fd, "/unrelated.bin"));
    assert(!__wine_ps5_file_begin(base, PAGE, 0, fd, file));
    available = 2u << 30;
    fail_publication = 1;
    assert(!__wine_ps5_file_begin(base, LENGTH, 0, fd, file) && !count);
    fail_publication = 0;
    struct file_cache_view *view = __wine_ps5_file_begin(base, LENGTH, 0, fd, file);
    assert(view && *base == 1 && count == 16);
    uint64_t reads = cache_misses;
    assert(!__wine_ps5_file_fault(view, base) && cache_misses == reads);
    for (int i = 1; i <= BLOCKS; ++i) {
        unsigned char *p = base + (size_t)i * FILE_BLOCK;
        assert(!__wine_ps5_file_fault(view, p) && p[0] == i + 1);
        assert(p[i == BLOCKS ? 172 : FILE_BLOCK - 1] == i + 1);
        assert(count <= POOL && cache_bytes == (size_t)count * PAGE);
        if (i == BLOCKS) assert(!p[173] && !p[PAGE - 1]);
    }
    assert(cache_evictions && !view->slots[0]);
    assert(!__wine_ps5_file_fault(view, base) && *base == 1 && cache_refaults);
    assert(__wine_ps5_file_fault(view, base + LENGTH));
    available = 16u << 20;
    unsigned initial = file_limit;
    for (int i = 0; i < BLOCKS; ++i) {
        unsigned char *p = base + (size_t)i * FILE_BLOCK;
        assert(!__wine_ps5_file_fault(view, p) && *p == i + 1);
    }
    assert(file_limit < initial);
    __wine_ps5_file_end(view);
    assert(!count && !file_used && !cache_bytes);
    for (int i = 0; i < FILE_HANDLES; ++i) assert(!file_handles[i]);

    /* Keep the budget smaller than the physical pool. A streaming workload
     * must transfer ownership of each victim exactly once without allocating
     * physical storage for the next block or exposing stale bytes. */
    available = 768u << 20;
    file_limit = 4;
    view = __wine_ps5_file_begin(base, LENGTH, 0, fd, file);
    assert(view);
    for (unsigned i = 1; i < file_limit; ++i)
        assert(!__wine_ps5_file_fault(view, base + i * FILE_BLOCK));
    unsigned allocations = allocation_calls, releases = released;
    assert(cache_bytes == file_limit * FILE_BLOCK);
    for (int i = 4; i < BLOCKS; ++i) {
        unsigned char *p = base + (size_t)i * FILE_BLOCK;
        assert(!__wine_ps5_file_fault(view, p));
        assert(p[0] == i + 1 && p[FILE_BLOCK - 1] == i + 1);
        assert(cache_bytes == 4u * FILE_BLOCK && file_used == 4);
    }
    assert(allocation_calls == allocations && released == releases);
    printf("pager reuse: %u consecutive full blocks, zero allocations or releases after warmup\n", BLOCKS - 4);
    /* A failed reservation may not cause reuse of a still reachable block. */
    refuse_reservation = 1;
    assert(__wine_ps5_file_fault(view, base));
    assert(!view->slots[0] && file_used == 4 && count == 64);
    for (int i = BLOCKS - 4; i < BLOCKS; ++i)
        assert(view->slots[i] && base[(size_t)i * FILE_BLOCK] == i + 1);
    refuse_reservation = 0;
    fail_publication = 1;
    assert(__wine_ps5_file_fault(view, base));
    assert(!view->slots[0] && file_used == 3 && count == 48);
    fail_publication = 0;
    assert(!__wine_ps5_file_fault(view, base) && *base == 1);
    __wine_ps5_file_end(view);
    assert(!count && !file_used && !cache_bytes);
    file_limit = FILE_SLOTS;
    view = __wine_ps5_file_begin(base, 2 * FILE_BLOCK, FILE_BLOCK, fd, file);
    assert(view && *base == 2);
    file_close(view);
    assert(!unlink(file));
    int replacement = open(file, O_CREAT | O_WRONLY | O_EXCL, 0600);
    assert(replacement >= 0 && !ftruncate(replacement, LENGTH));
    assert(__wine_ps5_file_fault(view, base + FILE_BLOCK) && !view->slots[1]);
    __wine_ps5_file_end(view);
    assert(!count && !file_used && !cache_bytes);
    close(phys);
    close(fd);
    close(replacement);
    assert(!munmap(raw, reserve));
    assert(!unlink(file) && !rmdir(folder) && !rmdir(tmp));
    printf("file cache: %llu reads, %llu evictions, %llu refaults, no retained pages or descriptors\n",
           (unsigned long long)cache_misses, (unsigned long long)cache_evictions,
           (unsigned long long)cache_refaults);
    return 0;
}
