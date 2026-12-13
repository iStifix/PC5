/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise the Wine adapter on a real file through two shared mappings. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>
#define PAGE 16384
#define KERNEL_FIXED MAP_FIXED
#define __real_close close

static int sceKernelReserveVirtualRange(void **base, size_t size, int flags, size_t alignment)
{
    assert((uintptr_t)*base % alignment == 0);
    return mmap(*base, size, PROT_NONE, flags | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) != *base;
}
static int injected;
static ssize_t concurrent_write(int fd, const void *data, size_t size, off_t offset)
{
    if (!injected++) assert(pwrite(fd, "P", 1, offset + 20) == 1);
    return pwrite(fd, data, size, offset);
}
#define pwrite concurrent_write
#include "pw_wine_growing_file.h"
#undef pwrite

static unsigned char *reserve(size_t bytes)
{
    void *raw = mmap(NULL, bytes + PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(raw != MAP_FAILED);
    uintptr_t base = ((uintptr_t)raw + PAGE - 1) & ~(uintptr_t)(PAGE - 1);
    size_t head = base - (uintptr_t)raw;
    if (head) assert(!munmap(raw, head));
    assert(!munmap((void *)(base + bytes), PAGE - head));
    return (unsigned char *)base;
}

static int is_readable(const unsigned char *target)
{
    FILE *fp = fopen("/proc/self/maps", "r");
    char line[512], prot[5];
    uintptr_t base, end;
    assert(fp);
    while (fgets(line, sizeof(line), fp)) {
        if (sscanf(line, "%lx-%lx %4s", &base, &end, prot) == 3 &&
            base <= (uintptr_t)target && (uintptr_t)target < end) {
            fclose(fp);
            return prot[0] == 'r';
        }
    }
    fclose(fp);
    return 0;
}

int main(void)
{
    const size_t bytes = PAGE * (GROW_SLOTS + 2u);
    unsigned char *rw = reserve(bytes), *ro = reserve(bytes);
    char path[] = "/tmp/pc5-map-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0 && !unlink(path));
    assert(!ftruncate(fd, 8192));
    struct stat st;
    assert(!fstat(fd, &st) && !__wine_ps5_file_shared(&st));
    assert(!__wine_ps5_growing_begin(rw + 1, bytes, 0, fd, 1));
    unsigned epoch = __wine_ps5_shared_epoch();
    void *a = __wine_ps5_growing_begin(rw, bytes, 0, fd, 1);
    void *b = __wine_ps5_growing_begin(ro, bytes, 0, fd, 0);
    assert(a && b && !__wine_ps5_growing_commit(a, rw + 3 * PAGE, PAGE));
    assert(__wine_ps5_file_shared(&st));
    unsigned char expected;
    int lost = pread(fd, &expected, 1, 4 * PAGE + 19) != 1 || expected != 'P';
    printf("%s concurrent append preserved after growth\n", lost ? "FAIL" : "PASS");
    assert(!__wine_ps5_growing_fault(a, rw + 3 * PAGE));
    int gap_readable = is_readable(rw + PAGE);
    assert(!__wine_ps5_growing_commit(b, ro + 3 * PAGE, PAGE));
    assert(!__wine_ps5_growing_fault(b, ro + 3 * PAGE));
    rw[3 * PAGE] = 71;
    assert(ro[3 * PAGE] == 71);
    assert(pwrite(fd, "X", 1, 3 * PAGE + 1) == 1 && ro[3 * PAGE + 1] == 'X');
    assert(!__wine_ps5_growing_commit(a, rw, bytes));
    for (size_t i = 1; i < GROW_SLOTS + 2u; ++i) {
        size_t offset = i * PAGE;
        assert(!__wine_ps5_growing_fault(a, rw + offset));
        rw[offset] = (unsigned char)i;
    }
    assert(!__wine_ps5_growing_fault(a, rw + 3 * PAGE));
    assert(rw[3 * PAGE] == 3 && rw[3 * PAGE + 1] == 'X');
    assert(!__wine_ps5_growing_flush(a));
    assert(__wine_ps5_growing_commit(a, rw + bytes, 1) == EINVAL);
    assert(__wine_ps5_growing_fault(a, rw + bytes));
    assert(!close(fd));
    __wine_ps5_growing_end(a);
    assert(__wine_ps5_file_shared(&st) && __wine_ps5_shared_epoch() != epoch);
    __wine_ps5_growing_end(b);
    assert(!__wine_ps5_file_shared(&st));
    assert(!munmap(rw, bytes) && !munmap(ro, bytes));
    printf("PASS aliases, external writes, eviction, reload, flush and bounds\n");
    printf("%s reserved full host page between two distinct commits must stay inaccessible\n",
           gap_readable ? "FAIL" : "PASS");
    return gap_readable || lost;
}
