/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PC5_NATIVE_IO_H
#define PC5_NATIVE_IO_H

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Real title file descriptors only. The owner decides how to handle a
 * short transfer, EINTR, or EOF. The SCE status field occupies the low
 * 32 bits, so never request a single transfer in the error range. */
#if defined(__PROSPERO__) || defined(PC5_TEST_TITLE_IO)
_Static_assert(sizeof(off_t) == 8 && sizeof(ssize_t) == 8 && sizeof(size_t) == 8, "PS5 file ABI");
extern ssize_t sceKernelRead(int, void *, size_t);
extern ssize_t sceKernelPread(int, void *, size_t, off_t);
extern ssize_t sceKernelPwrite(int, const void *, size_t, off_t);
extern ssize_t sceKernelWrite(int, const void *, size_t);
extern int sceKernelFsync(int);
extern int sceKernelOpen(const char *, int, uint16_t);
extern int sceKernelClose(int);
extern int sceKernelFstat(int, struct stat *);
extern int sceKernelStat(const char *, struct stat *);
extern int sceKernelUnlink(const char *);
extern int sceKernelMmap(void *, size_t, int, int, int, off_t, void **);
extern int sceKernelMunmap(void *, size_t);
extern int sceKernelClockGettime(clockid_t, struct timespec *);
extern int sceKernelNanosleep(const struct timespec *, struct timespec *);
#ifdef __PROSPERO__
_Static_assert(sizeof(int) == 4 && sizeof(mode_t) == 2 && O_RDONLY == 0 && O_WRONLY == 1 &&
               O_CREAT == 0x200 && O_TRUNC == 0x400, "libkernel file flags");
_Static_assert(sizeof(struct stat) == 120 && _Alignof(struct stat) == 8 &&
               offsetof(struct stat, st_dev) == 0 && sizeof(dev_t) == 4 &&
               offsetof(struct stat, st_ino) == 4 && sizeof(ino_t) == 4 &&
               offsetof(struct stat, st_mode) == 8 && offsetof(struct stat, st_mtim) == 40 &&
               offsetof(struct stat, st_ctim) == 56 && offsetof(struct stat, st_size) == 72,
               "libkernel file status ABI");
_Static_assert((PROT_READ | PROT_WRITE) == 3 && (MAP_PRIVATE | MAP_ANON) == 0x1002,
               "libkernel anonymous pages");
_Static_assert(sizeof(clockid_t) == 4 && CLOCK_MONOTONIC == 4 && sizeof(struct timespec) == 16 &&
               sizeof(((struct timespec *)0)->tv_sec) == 8 && sizeof(((struct timespec *)0)->tv_nsec) == 8,
               "libkernel time ABI");
#endif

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

static inline __attribute__((always_inline)) ssize_t pc5_fd_pwrite(int fd, const void *data, size_t count, off_t pos)
{
    if (count > INT32_MAX) count = INT32_MAX;
    ssize_t n = sceKernelPwrite(fd, data, count, pos);
    return (size_t)n <= count ? n : pc5_transfer_error(n);
}

/* Native file ownership only. Preserve the caller's decision to create,
 * truncate or open an existing file. Never retry a failed close. */
static inline int pc5_fd_open(const char *path, int flags, uint16_t mode)
{
    int fd = sceKernelOpen(path, flags, mode);
    return fd < 0 ? (int)pc5_transfer_error(fd) : fd;
}

static inline int pc5_fd_close(int fd)
{
    int rc = sceKernelClose(fd);
    return rc ? (int)pc5_transfer_error(rc) : 0;
}

static inline int pc5_fd_stat(int fd, struct stat *out)
{
    int rc = sceKernelFstat(fd, out);
    return rc ? (int)pc5_transfer_error(rc) : 0;
}

static inline int pc5_path_stat(const char *path, struct stat *out)
{
    int rc = sceKernelStat(path, out);
    return rc ? (int)pc5_transfer_error(rc) : 0;
}

static inline int pc5_path_unlink(const char *path)
{
    int rc = sceKernelUnlink(path);
    return rc ? (int)pc5_transfer_error(rc) : 0;
}

/* The allocator asks for private, zero-filled pages only. An error
 * output is never an owned mapping, even if the native call wrote it. */
static inline void *pc5_map_pages(size_t bytes)
{
    void *p = NULL;
    int rc = sceKernelMmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0, &p);
    if (rc) {
        (void)pc5_transfer_error(rc);
        return MAP_FAILED;
    }
    uintptr_t addr = (uintptr_t)p;
    if (!addr || (addr & 16383u) || addr > UINTPTR_MAX - bytes) {
        errno = EIO;
        return MAP_FAILED;
    }
    return p;
}

static inline int pc5_unmap_pages(void *p, size_t bytes)
{
    int rc = sceKernelMunmap(p, bytes);
    return rc ? (int)pc5_transfer_error(rc) : 0;
}

static inline int pc5_clock_monotonic(struct timespec *ts)
{
    int rc = sceKernelClockGettime(CLOCK_MONOTONIC, ts);
    if (rc) return (int)pc5_transfer_error(rc);
    if (ts->tv_sec < 0 || (uint64_t)ts->tv_nsec >= 1000000000u) { errno = EIO; return -1; }
    return 0;
}

static inline int pc5_sleep_once(const struct timespec *delay)
{
    int rc = sceKernelNanosleep(delay, NULL);
    return rc ? (int)pc5_transfer_error(rc) : 0;
}

static inline __attribute__((always_inline)) int pc5_fd_sync(int fd)
{
    int rc = sceKernelFsync(fd);
    return rc ? (int)pc5_transfer_error(rc) : 0;
}
#else
#define pc5_fd_read read
#define pc5_fd_pread pread
#define pc5_fd_pwrite pwrite
#define pc5_fd_write write
#define pc5_fd_sync fsync
#define pc5_fd_open open
#define pc5_fd_close close
#define pc5_fd_stat fstat
#define pc5_path_stat stat
#define pc5_path_unlink unlink
#define pc5_map_pages(bytes) mmap(NULL, (bytes), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0)
#define pc5_unmap_pages munmap
#define pc5_clock_monotonic(ts) clock_gettime(CLOCK_MONOTONIC, (ts))
#define pc5_sleep_once(delay) nanosleep((delay), NULL)
#endif
#endif
