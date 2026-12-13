/* SPDX-License-Identifier: GPL-3.0-or-later
 * Compile using -I"$PW/wine/ps5" -Itests. Run with ulimit -n 64. */
#define main run_existing_cache_test
#include "test_wine_file_cache.c"
#undef main

int main(void)
{
    char path[] = "/tmp/pc5-fd-pressure-XXXXXX";
    char second[] = "/tmp/pc5-fd-other-XXXXXX";
    int fds[1024], n = 0, fd = mkstemp(path);
    int fd2 = mkstemp(second);
    unsigned char *base;
    void *raw;
    struct file_cache_view *a, *b, *c;
    assert(fd >= 0 && !ftruncate(fd, 4 * FILE_BLOCK));
    assert(fd2 >= 0 && !ftruncate(fd2, 3 * FILE_BLOCK));
    assert(pwrite(fd2, "c", 1, FILE_BLOCK) == 1);
    assert(pwrite(fd2, "d", 1, 2 * FILE_BLOCK) == 1);
    assert(pwrite(fd, "a", 1, FILE_BLOCK) == 1);
    assert(pwrite(fd, "b", 1, 3 * FILE_BLOCK) == 1);
    phys = memfd_create("pool", 0);
    assert(phys >= 0 && !ftruncate(phys, POOL * PAGE));
    available = 2u << 30;
    raw = mmap(NULL, 7 * FILE_BLOCK + PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(raw != MAP_FAILED);
    base = (void *)(((uintptr_t)raw + PAGE - 1) & ~(uintptr_t)(PAGE - 1));
    a = __wine_ps5_file_begin(base, 2 * FILE_BLOCK, 0, fd, path);
    b = __wine_ps5_file_begin(base + 2 * FILE_BLOCK, 2 * FILE_BLOCK, 2 * FILE_BLOCK, fd, path);
    assert(a && b && a->fd == -1 && b->fd == -1);
    c = __wine_ps5_file_begin(base + 4 * FILE_BLOCK, 3 * FILE_BLOCK, 0, fd2, second);
    assert(c && c->fd == -1);
    for (int i = 0; i < FILE_HANDLES; ++i) assert(!file_handles[i]);
    assert(!file_open(b));
    int shared = b->fd;
    while (n < 1024) {
        int extra = open("/dev/null", O_RDONLY);
        if (extra < 0) break;
        fds[n++] = extra;
    }
    assert(n && n < 1024 && errno == EMFILE && b->fd >= 0);
    unsigned warm_allocations = allocation_calls;
    uint64_t warm_reads = cache_misses;
    /* Map-time reads must succeed with only the caller's open descriptor.
     * Cycle 700 views past the pager ring at a full process limit. */
    for (int i = 0; i < 700; ++i) {
        struct file_cache_view *header;
        unsigned char *dst = base + 4 * FILE_BLOCK;
        __wine_ps5_file_end(c);
        header = __wine_ps5_file_begin(dst, 2 * FILE_BLOCK, FILE_BLOCK, fd2, second);
        assert(header && header->fd == -1 && *dst == 'c' && b->fd == shared);
        __wine_ps5_file_end(header);
        c = __wine_ps5_file_begin(dst, 3 * FILE_BLOCK, 0, fd2, second);
        assert(c && c->fd == -1 && *dst == 0);
    }
    assert(cache_misses == warm_reads + 1 && allocation_calls == warm_allocations + 1);
    assert(parked_count == 1 && cache_bytes == 4 * FILE_BLOCK);
#if PC5_TRACE
    assert(pager_remaps == 1399);
#endif
    printf("1400 reopened views: %llu reads and %u physical allocations\n",
           (unsigned long long)(cache_misses - warm_reads), allocation_calls - warm_allocations);
    assert(!__wine_ps5_file_fault(a, base + FILE_BLOCK));
    assert(base[FILE_BLOCK] == 'a' && a->fd == shared && b->fd == -1);
    /* A different archive must reclaim an idle owner despite an empty ring slot. */
    assert(!__wine_ps5_file_fault(c, base + 5 * FILE_BLOCK));
    assert(base[5 * FILE_BLOCK] == 'c' && c->fd >= 0 && a->fd == -1);
    assert(!__wine_ps5_file_fault(b, base + 3 * FILE_BLOCK));
    assert(base[3 * FILE_BLOCK] == 'b' && c->fd == -1 && b->fd >= 0);
    file_close(b);
    fds[n++] = open("/dev/null", O_RDONLY);
    assert(fds[n-1] >= 0);
    assert(__wine_ps5_file_fault(c, base + 6 * FILE_BLOCK) && !c->slots[2]);
    assert(base[FILE_BLOCK] == 'a' && base[3 * FILE_BLOCK] == 'b' && base[5 * FILE_BLOCK] == 'c');
    assert(!close(fds[--n]));
    assert(!__wine_ps5_file_fault(c, base + 6 * FILE_BLOCK));
    assert(base[6 * FILE_BLOCK] == 'd');
    __wine_ps5_file_end(a);
    __wine_ps5_file_end(b);
    __wine_ps5_file_end(c);
    for (int i = 0; i < FILE_HANDLES; ++i) assert(!file_handles[i]);
    while (n) close(fds[--n]);
    assert(!munmap(raw, 7 * FILE_BLOCK + PAGE));
    assert(!count && !file_used && !cache_bytes);
    close(phys);
    close(fd);
    close(fd2);
    assert(!unlink(path));
    assert(!unlink(second));
    puts("Wine PS5 pager shared one archive, reclaimed idle opens and recovered after EMFILE");
    return 0;
}
