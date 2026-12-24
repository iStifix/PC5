/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PC5_NATIVE_IO_H
#define PC5_NATIVE_IO_H

#include <errno.h>
#include <stdint.h>
#include <sys/types.h>
#include <unistd.h>

/* Real title file descriptors only. The owner decides how to handle a
 * short transfer, EINTR, or EOF. The SCE status field occupies the low
 * 32 bits, so never request a single transfer in the error range. */
#if defined(__PROSPERO__) || defined(PC5_TEST_TITLE_IO)
_Static_assert(sizeof(off_t) == 8 && sizeof(ssize_t) == 8 && sizeof(size_t) == 8, "PS5 file ABI");
extern ssize_t sceKernelRead(int, void *, size_t);
extern ssize_t sceKernelPread(int, void *, size_t, off_t);
extern ssize_t sceKernelWrite(int, const void *, size_t);
extern int sceKernelFsync(int);

static __attribute__((cold, noinline)) ssize_t pc5_transfer_error(ssize_t value)
{
    uint32_t code = (uint32_t)value;
    unsigned error = code - UINT32_C(0x80020000);
    errno = (value == (ssize_t)code || value == (ssize_t)(int32_t)code) &&
            error && error < 256 ? (int)error : EIO;
    return -1;
}

static inline __attribute__((always_inline)) ssize_t pc5_fd_read(int fd, void *data, size_t count)
{
    if (count > INT32_MAX) count = INT32_MAX;
    ssize_t n = sceKernelRead(fd, data, count);
    return (size_t)n <= count ? n : pc5_transfer_error(n);
}

static inline __attribute__((always_inline)) ssize_t pc5_fd_pread(int fd, void *data, size_t count, off_t pos)
{
    if (count > INT32_MAX) count = INT32_MAX;
    ssize_t n = sceKernelPread(fd, data, count, pos);
    return (size_t)n <= count ? n : pc5_transfer_error(n);
}

static inline __attribute__((always_inline)) ssize_t pc5_fd_write(int fd, const void *data, size_t count)
{
    if (count > INT32_MAX) count = INT32_MAX;
    ssize_t n = sceKernelWrite(fd, data, count);
    return (size_t)n <= count ? n : pc5_transfer_error(n);
}

static inline __attribute__((always_inline)) int pc5_fd_sync(int fd)
{
    int rc = sceKernelFsync(fd);
    return rc ? (int)pc5_transfer_error(rc) : 0;
}
#else
#define pc5_fd_read read
#define pc5_fd_pread pread
#define pc5_fd_write write
#define pc5_fd_sync fsync
#endif
#endif
