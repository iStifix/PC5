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

int __real_close(int);
int __wrap_close(int fd)
{
    int rc = __real_close(fd);
    if (fail_close) { errno = EIO; return -1; }
    return rc;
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
    char data[255], part[sizeof(path) + 5];
    for (unsigned i = 0; i < sizeof(data); ++i) data[i] = (char)i;
    Pc5Buf out = {0};
    int fd = mkstemp(path);
    assert(fd >= 0 && !close(fd));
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
    assert(!unlink(path));
    puts("Native title files: interruptions, growing EOF, durable replace, error precedence passed");
    return 0;
}
