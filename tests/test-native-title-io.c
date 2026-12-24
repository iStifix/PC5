/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise the SCE adapter only. The callers own retry and EOF policy. */
#define PC5_TEST_TITLE_IO 1
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include "pc5_native_io.h"

enum operation { OP_READ, OP_PREAD, OP_WRITE, OP_PWRITE };
static enum operation expected;
static unsigned char bytes[32];
static size_t requested;
static off_t position;
static ssize_t response;
static unsigned calls;
static int sync_result;

static ssize_t transfer(enum operation op, int fd, const void *buf, size_t count)
{
    assert(op == expected && fd == 73 && buf == bytes + 1);
    assert(count == (requested > INT32_MAX ? (size_t)INT32_MAX : requested));
    assert(++calls == 1);
    return response;
}

ssize_t sceKernelRead(int fd, void *buf, size_t count)
{
    return transfer(OP_READ, fd, buf, count);
}

ssize_t sceKernelPread(int fd, void *buf, size_t count, off_t offset)
{
    assert(offset == position);
    return transfer(OP_PREAD, fd, buf, count);
}

ssize_t sceKernelWrite(int fd, const void *buf, size_t count)
{
    return transfer(OP_WRITE, fd, buf, count);
}

ssize_t sceKernelPwrite(int fd, const void *buf, size_t count, off_t offset)
{
    assert(offset == position);
    return transfer(OP_PWRITE, fd, buf, count);
}

static int time_status;
static struct timespec sample;
static unsigned clock_calls, sleep_calls;
int sceKernelClockGettime(clockid_t id, struct timespec *ts)
{
    assert(id == CLOCK_MONOTONIC);
    ++clock_calls;
    *ts = sample;
    return time_status;
}

int sceKernelNanosleep(const struct timespec *request, struct timespec *remaining)
{
    assert(request == &sample && !remaining);
    ++sleep_calls;
    return time_status;
}

static void check_time(void)
{
    struct timespec out;
    sample = (struct timespec){123, 999999999};
    assert(!pc5_clock_monotonic(&out) && out.tv_sec == 123 && out.tv_nsec == 999999999);
    assert(!pc5_sleep_once(&sample));
    time_status = (int32_t)(UINT32_C(0x80020000) | EINTR);
    assert(pc5_sleep_once(&sample) == -1 && errno == EINTR && sleep_calls == 2);
    assert(pc5_clock_monotonic(&out) == -1 && errno == EINTR);
    time_status = 0;
    sample.tv_nsec = 1000000000;
    assert(pc5_clock_monotonic(&out) == -1 && errno == EIO);
    sample.tv_nsec = -1;
    assert(pc5_clock_monotonic(&out) == -1 && errno == EIO);
    sample = (struct timespec){-1, 0};
    assert(pc5_clock_monotonic(&out) == -1 && errno == EIO && clock_calls == 5);
}

int sceKernelFsync(int fd)
{
    assert(fd == 91 && ++calls == 1);
    return sync_result;
}

static void check(enum operation op, size_t n, off_t offset, ssize_t reply, int error)
{
    expected = op;
    requested = n;
    position = offset;
    response = reply;
    calls = 0;
    errno = EDOM;
    ssize_t got;
    switch (op) {
    case OP_READ:  got = pc5_fd_read(73, bytes + 1, n); break;
    case OP_PREAD: got = pc5_fd_pread(73, bytes + 1, n, offset); break;
    case OP_WRITE: got = pc5_fd_write(73, bytes + 1, n); break;
    case OP_PWRITE: got = pc5_fd_pwrite(73, bytes + 1, n, offset); break;
    default: assert(0); return;
    }
    assert(calls == 1);
    assert(got == (error ? -1 : reply));
    assert(errno == (error ? error : EDOM));
}

static void check_sync(int status, int error)
{
    sync_result = status;
    calls = 0;
    errno = EDOM;
    int rc = pc5_fd_sync(91);
    assert(calls == 1 && rc == (error ? -1 : 0));
    assert(errno == (error ? error : EDOM));
}

int main(void)
{
    _Static_assert(sizeof(off_t) == 8 && sizeof(ssize_t) == 8 && sizeof(size_t) == 8,
                   "native title IO requires a 64-bit host");
    const off_t big = (off_t)UINT64_C(0x7fffffffeaa);
    const uint32_t base = UINT32_C(0x80020000);
    const int errors[] = { EINTR, EBADF, EINVAL, ENOSPC, EAGAIN, EACCES };
    for (enum operation op = OP_READ; op <= OP_PWRITE; ++op) {
        check(op, 0, 0, 0, 0);
        check(op, 31, 0, 31, 0);
        check(op, 31, big, 13, 0);
        check(op, 31, INT64_MAX - 31, 0, 0);
        check(op, 31, -1, (int32_t)(base + EINVAL), EINVAL);
        check(op, INT32_MAX, big, INT32_MAX, 0);
        check(op, (size_t)INT32_MAX + 1, big, 19, 0);
        check(op, SIZE_MAX, big, INT32_MAX, 0);
        check(op, 31, big, 32, EIO);
        check(op, SIZE_MAX, big, (ssize_t)INT32_MAX + 1, EIO);
        check(op, 31, big, -1, EIO);
        check(op, 31, big, base, EIO);
        check(op, 31, big, base + 256, EIO);
        check(op, 31, big, (ssize_t)INT64_MIN, EIO);
        check(op, SIZE_MAX, big, (ssize_t)(UINT64_C(0x100000000) | base | EINTR), EIO);
        for (unsigned i = 0; i < sizeof(errors) / sizeof(errors[0]); ++i) {
            const uint32_t code = base + errors[i];
            check(op, 31, big, (ssize_t)(int32_t)code, errors[i]);
            check(op, SIZE_MAX, big, (ssize_t)code, errors[i]);
        }
    }
    check_sync(0, 0);
    for (unsigned i = 0; i < sizeof(errors) / sizeof(errors[0]); ++i)
        check_sync((int32_t)(base + errors[i]), errors[i]);
    check_sync(-1, EIO);
    check_sync(1, EIO);
    check_sync((int32_t)base, EIO);
    check_sync((int32_t)(base + 256), EIO);
    check_time();
    puts("Native title I/O: bounded reads and writes, 64-bit offsets, error codes, time and sync passed");
    return 0;
}
