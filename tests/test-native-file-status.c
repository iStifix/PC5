/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Run the real cache and growing-file fixtures through both native status
 * calls. The target build separately checks the FreeBSD structure layout. */
#define PC5_TEST_FILE_STATUS 1
#define PC5_TEST_SWAP_FD 1 /* expose the same SCE error decoder on Linux */
#define main cache_suite
#include "test_wine_file_cache.c"
#undef main

#define sceKernelReserveVirtualRange reserve_growing_page
#define main growing_suite
#include "test_wine_growing_file.c"
#undef main
#undef sceKernelReserveVirtualRange

static unsigned fd_calls, path_calls;
static int next_status;

static int status_result(int rc)
{
    return rc < 0 ? (int32_t)(UINT32_C(0x80020000) | errno) : 0;
}

static unsigned opens_native, closes_native, maps_native, syncs_native, clocks_native;
int sceKernelOpen(const char *path, int flags, uint16_t mode)
{
    assert(flags == O_RDONLY && !mode && path[0] == '/');
    __atomic_fetch_add(&opens_native, 1, __ATOMIC_RELAXED);
    int fd = open(path, flags);
    return fd < 0 ? status_result(-1) : fd;
}

int sceKernelClose(int fd)
{
    __atomic_fetch_add(&closes_native, 1, __ATOMIC_RELAXED);
    return status_result(close(fd));
}

int sceKernelClockGettime(clockid_t id, struct timespec *out)
{
    assert(id == CLOCK_MONOTONIC);
    __atomic_fetch_add(&clocks_native, 1, __ATOMIC_RELAXED);
    return status_result(clock_gettime(id, out));
}

int sceKernelMmap(void *want, size_t size, int prot, int flags, int fd, off_t off, void **target)
{
    assert(want && fd >= 0 && flags == (MAP_FIXED | MAP_SHARED));
    __atomic_fetch_add(&maps_native, 1, __ATOMIC_RELAXED);
    *target = mmap(want, size, prot, flags, fd, off);
    return status_result(*target == MAP_FAILED ? -1 : 0);
}

int sceKernelFsync(int fd)
{
    ++syncs_native;
    return status_result(fsync(fd));
}

int sceKernelFstat(int fd, struct stat *out)
{
    __atomic_fetch_add(&fd_calls, 1, __ATOMIC_RELAXED);
    if (next_status) {
        int status = next_status;
        next_status = 0;
        return status;
    }
    return status_result(fstat(fd, out));
}

int sceKernelStat(const char *path, struct stat *out)
{
    assert(path && path[0] == '/');
    __atomic_fetch_add(&path_calls, 1, __ATOMIC_RELAXED);
    return status_result(stat(path, out));
}

static void check_identity(void)
{
    char path[] = "/tmp/pc5-status-XXXXXX";
    int fd = mkstemp(path);
    off_t length = ((off_t)5 << 30) + 123;
    struct stat st;
    assert(fd >= 0 && !ftruncate(fd, length) && lseek(fd, 123, SEEK_SET) == 123);
    errno = ERANGE;
    assert(!pc5_file_fstat(fd, &st) && st.st_size == length && errno == ERANGE);
    struct file_cache_view v = {
        .device = st.st_dev, .inode = st.st_ino, .length = length,
        .modified = st.st_mtim, .changed = st.st_ctim, .path = path
    };
    assert(file_check(-1, &v, 1) && file_check(fd, &v, 1));
    v.changed.tv_nsec ^= 1;
    assert(!file_check(fd, &v, 1) && file_check(fd, &v, 0));
    v.modified.tv_nsec ^= 1;
    assert(!file_check(fd, &v, 0));
    v.modified = st.st_mtim;
    unsigned before = fd_calls;
    next_status = (int32_t)(UINT32_C(0x80020000) | EINTR);
    assert(file_check(fd, &v, 0) && fd_calls == before + 2);
    next_status = (int32_t)UINT32_C(0x80500004);
    assert(!file_check(fd, &v, 0) && errno == EIO && fd_calls == before + 3);
    assert(!unlink(path) && !file_check(-1, &v, 0) && errno == ENOENT);
    assert(file_check(fd, &v, 0) && lseek(fd, 0, SEEK_CUR) == 123);
    assert(!close(fd) && pc5_file_fstat(fd, &st) == -1 && errno == EBADF);
}

int main(void)
{
    check_identity();
    unsigned before = fd_calls, paths = path_calls;
    assert(!cache_suite() && fd_calls > before && path_calls > paths);
    before = fd_calls;
    paths = path_calls;
    assert(!growing_suite() && fd_calls > before && path_calls == paths);
    assert(opens_native && closes_native && clocks_native && maps_native && syncs_native);
    printf("Native file status: %u descriptor checks, %u resolved paths, identity and errno passed\n",
           fd_calls, path_calls);
    return 0;
}
