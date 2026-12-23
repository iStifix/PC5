/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise the production store through SCE descriptor imports. Host
 * positioned I/O verifies the file is already anonymous and CLOEXEC. */
#define PC5_TEST_SWAP_FD 1
#define main reference_store_suite
#include "test_wine_private_store.c"
#undef main

static unsigned created, removed, released;
static int open_error, remove_error, close_error;

static int status(int error)
{
    errno = ENOTTY;
    return error ? (int32_t)(UINT32_C(0x80020000) | (unsigned)error) : 0;
}

int sceKernelOpen(const char *path, int flags, uint16_t mode)
{
    assert(!strcmp(path, "/data/prospero-win/.pc5-page-store"));
    assert(flags == (O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC) && mode == 0600);
    ++created;
    if (open_error) return status(open_error);
    int fd = open(name, flags, mode);
    if (fd < 0) return status(errno);
    errno = ECHILD;
    return fd;
}

int sceKernelUnlink(const char *path)
{
    assert(!strcmp(path, "/data/prospero-win/.pc5-page-store"));
    ++removed;
    if (remove_error) return status(remove_error);
    assert(!unlink(name));
    return status(0);
}

int sceKernelClose(int fd)
{
    ++released;
    assert(!close(fd));
    /* Simulate an ambiguous close that consumed the descriptor. */
    return status(close_error);
}

int main(void)
{
    char dir[] = "/tmp/pc5-swap-fd-XXXXXX";
    struct stat st;
    assert(mkdtemp(dir));
    assert(snprintf(name, sizeof(name), "%s/scratch", dir) < (int)sizeof(name));
    int other = open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    assert(other >= 0 && write(other, "x", 1) == 1);
    assert(pc5_write_run(0, source[0], 1) == -1 && errno == EEXIST);
    assert(created == 1 && !removed && !released && pc5_swap_fd == -1 && !write_calls);
    assert(!fstat(other, &st) && st.st_nlink == 1 && st.st_size == 1);
    assert(!close(other) && !unlink(name));

    open_error = EINTR;
    assert(pc5_write_run(0, source[0], 1) == -1 && errno == EINTR);
    assert(created == 2 && !removed && !released && pc5_swap_fd == -1);
    open_error = 0;
    remove_error = EACCES;
    close_error = EIO;
    assert(pc5_write_run(0, source[0], 1) == -1 && errno == EACCES);
    assert(created == 3 && removed == 1 && released == 1 && pc5_swap_fd == -1 && !write_calls);
    assert(!stat(name, &st) && st.st_size == 0 && !unlink(name));
    remove_error = close_error = 0;

    /* Zero is a valid descriptor. Only this process's stdin is closed. */
    if (close(0)) assert(errno == EBADF);
    errno = EDOM;
    assert(!pc5_write_run(0, source[0], 1) && !pc5_swap_fd && errno == EDOM);
    assert(!pc5_write_run(1, source[1], 1) && !pc5_swap_fd && errno == EDOM);
    assert(created == 4 && removed == 2 && released == 1 && write_calls == 2);
    assert(!fstat(0, &st) && !st.st_nlink && st.st_size == 2 * LEN);
    assert((st.st_mode & 0777) == 0600 && (fcntl(0, F_GETFD) & FD_CLOEXEC));
    pc5_store.disk.used = 1;
    pc5_close_if_idle();
    assert(!pc5_swap_fd && released == 1);
    pc5_store.disk.used = 0;
    close_error = EINTR;
    pc5_close_if_idle();
    assert(pc5_swap_fd == -1 && released == 2 && errno == EINTR);
    pc5_close_if_idle();
    assert(released == 2 && !opens && !unlinks && !closes);
    assert(!rmdir(dir));
    puts("Native swap descriptors passed exclusive creation, anonymous writes, fd 0 and failed cleanup");
    return 0;
}
