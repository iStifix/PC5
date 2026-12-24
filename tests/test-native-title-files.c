/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Drive pc5_base through the SCE ABI on local, short-transfer files. */
#include "pc5.h"
#include "pc5_native_io.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char path[] = "/tmp/pc5-file-XXXXXX";
static int reads, writes, syncs, growth, fail_sync, fail_write, fail_read, fail_close;
static const uint32_t base = UINT32_C(0x80020000);
static unsigned opens, closes, fd_stats, path_stats, removals, maps, unmaps;
static int fail_open, fail_stat, fail_remove, fail_map, fail_unmap;

static int status(int rc)
{
    return rc < 0 ? (int32_t)(base | errno) : rc;
}

int sceKernelOpen(const char *name, int flags, uint16_t mode)
{
    ++opens;
    assert(!(flags & O_CREAT) ? !mode : (flags & O_TRUNC) && mode == 0666);
    if (fail_open) return (int32_t)(base | EACCES);
    return status(open(name, flags, mode));
}

int sceKernelFstat(int fd, struct stat *st)
{
    ++fd_stats;
    if (fail_stat) return (int32_t)(base | EBADF);
    return status(fstat(fd, st));
}

int sceKernelStat(const char *name, struct stat *st)
{
    ++path_stats;
    return status(stat(name, st));
}

int sceKernelUnlink(const char *name)
{
    ++removals;
    if (fail_remove) return (int32_t)(base | EACCES);
    return status(unlink(name));
}

int __real_close(int);
int __wrap_close(int fd)
{
    int rc = __real_close(fd);
    if (fail_close) { errno = EIO; return -1; }
    return rc;
}

int sceKernelClose(int fd)
{
    ++closes;
    return status(close(fd));
}

enum { PAGE = 16384 };
int sceKernelMmap(void *hint, size_t len, int prot, int flags, int fd, off_t off, void **p)
{
    ++maps;
    assert(!hint && len && !(len % PAGE) && prot == (PROT_READ | PROT_WRITE));
    assert(flags == (MAP_PRIVATE | MAP_ANON) && fd == -1 && !off);
    if (fail_map) {
        *p = fail_map == 1 ? (void *)(uintptr_t)PAGE : (void *)(uintptr_t)17;
        return fail_map == 1 ? (int32_t)(base | ENOMEM) : 0;
    }
    void *raw = mmap(NULL, len + PAGE, prot, flags, fd, off);
    assert(raw != MAP_FAILED);
    size_t prefix = (-(uintptr_t)raw) & (PAGE - 1);
    if (prefix) assert(!munmap(raw, prefix));
    *p = (char *)raw + prefix;
    assert(!munmap((char *)*p + len, PAGE - prefix));
    return 0;
}

int sceKernelMunmap(void *p, size_t len)
{
    ++unmaps;
    assert(p && !((uintptr_t)p % PAGE) && len && !(len % PAGE));
    if (fail_unmap) return (int32_t)(base | EINVAL);
    return status(munmap(p, len));
}

static void check_pages(void)
{
    fail_map = 1;
    assert(pc5_map_pages(PAGE) == MAP_FAILED && errno == ENOMEM);
    fail_map = 2;
    assert(pc5_map_pages(PAGE) == MAP_FAILED && errno == EIO && maps == 2 && !unmaps);
    fail_map = 0;
    unsigned char *p = pc5_map_pages(PAGE);
    assert(p != MAP_FAILED && !p[0] && !p[PAGE - 1]);
    p[7] = 17;
    fail_unmap = 1;
    assert(pc5_unmap_pages(p, PAGE) == -1 && errno == EINVAL && p[7] == 17);
    fail_unmap = 0;
    assert(!pc5_unmap_pages(p, PAGE) && maps == 3 && unmaps == 2);
#ifndef PC5_HEAP_ONLY
    p = pc5_alloc(65536);
    assert(p && !p[0] && !p[65535] && maps == 4);
    p[65535] = 91;
    p = pc5_realloc(p, 131072);
    assert(p && p[65535] == 91 && !p[131071] && maps == 5 && unmaps == 3);
    pc5_free(p);
    assert(unmaps == 4);
#endif
}

ssize_t sceKernelRead(int fd, void *buf, size_t n)
{
    assert(n);
    if (++reads == 1) {
        if (growth) {
            int more = open(path, O_WRONLY | O_APPEND);
            assert(more >= 0 && write(more, "++", 2) == 2 && !close(more));
        }
        return (ssize_t)(int32_t)(base + EINTR);
    }
    if (fail_read) return base + EACCES;
    return read(fd, buf, n < 7 ? n : 7);
}

ssize_t sceKernelWrite(int fd, const void *buf, size_t n)
{
    assert(n);
    if (++writes == 1) return base + EINTR;
    if (fail_write && writes == 3) return fail_write == 1 ? base + ENOSPC : 0;
    return write(fd, buf, n < 5 ? n : 5);
}

int sceKernelFsync(int fd)
{
    ++syncs;
    return fail_sync ? (int)(base + ENOSPC) : fsync(fd);
}

int main(void)
{
    check_pages();
    char data[255], part[sizeof(path) + 5];
    for (unsigned i = 0; i < sizeof(data); ++i) data[i] = (char)i;
    Pc5Buf out = {0};
    int fd = mkstemp(path);
    assert(fd >= 0 && !close(fd));
    assert(pc5_is_file(path) && !pc5_is_dir(path) && pc5_is_dir("/tmp") && path_stats == 3);
    fail_open = 1;
    assert(pc5_read_file(path, &out, 255) == -1 && errno == EACCES && opens == 1 && !closes);
    fail_open = 0;
    fail_stat = 1;
    assert(pc5_read_file(path, &out, 255) == -1 && errno == EBADF && fd_stats == 1 && closes == 1);
    fail_stat = 0;
    snprintf(part, sizeof(part), "%s.part", path);
    assert(!pc5_write_file(path, data, sizeof(data)) && syncs == 1 && writes == 52);
    assert(!pc5_read_file(path, &out, sizeof(data)) && out.cap == 256 && out.len == 255);
    assert(reads > 2 && !memcmp(out.data, data, out.len) && !out.data[out.len]);
    for (int fault = 1; fault <= 4; ++fault) {
        writes = syncs = 0;
        fail_write = fault <= 2 ? fault : 0;
        fail_sync = fault == 3;
        fail_close = 1;
        assert(pc5_write_file(path, data + 1, 16) < 0);
        assert(errno == (fault == 1 || fault == 3 ? ENOSPC : EIO));
        assert(syncs == (fault >= 3) && access(part, F_OK) && errno == ENOENT);
        fail_close = 0;
        assert(!pc5_read_file(path, &out, sizeof(data)));
        assert(out.len == sizeof(data) && !memcmp(out.data, data, out.len));
    }
    fail_read = fail_close = 1;
    assert(pc5_read_file(path, &out, 255) < 0 && errno == EACCES);
    fail_read = fail_close = reads = 0;
    growth = 1;
    assert(pc5_read_file(path, &out, 255) < 0 && errno == EFBIG);
    reads = 0;
    assert(!truncate(path, 255) && !pc5_read_file(path, &out, 257));
    assert(out.len == 257 && !memcmp(out.data, data, 255) && !memcmp(out.data + 255, "++", 3));
    pc5_buf_free(&out);
    assert(opens == closes + 1 && removals == 4);
    fail_remove = 1;
    assert(pc5_path_unlink(path) == -1 && errno == EACCES && pc5_is_file(path));
    fail_remove = 0;
    assert(!pc5_path_unlink(path) && !pc5_is_file(path) && errno == ENOENT);
    puts("Native title files: map ownership, metadata, short transfers, growing EOF and durable replace passed");
    return 0;
}
