/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>

typedef int64_t LONG64;
typedef unsigned int HANDLE;
typedef int BOOL, NTSTATUS;
enum server_fd_type { FD_TYPE_INVALID, FD_TYPE_FILE, FD_TYPE_SOCKET };
enum { TRUE = 1, FALSE = 0, STATUS_SUCCESS = 0, STATUS_INVALID_HANDLE = -2, DENIED = -3 };
#define C_ASSERT(expr) _Static_assert(expr, #expr)
#define FIXME(...) ((void)0)
#define wine_server_obj_handle(h) (h)
#define InterlockedCompareExchange64(p, v, expected) __sync_val_compare_and_swap(p, expected, v)
#define interlocked_xchg64(p, v) __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST)
static int fail_alloc;

static void *anon_mmap_alloc(size_t len, int prot)
{
    assert(len == 65536 && prot == (PROT_READ | PROT_WRITE));
    return fail_alloc ? MAP_FAILED : calloc(1, len);
}

#include "fd.inc"

enum { READERS = 6, ITERATIONS = 500000 };
static pthread_barrier_t barrier;
static HANDLE key;

static void *reader(void *arg)
{
    int warm = arg != NULL;
    pthread_barrier_wait(&barrier);
    for (int i = 0; i < ITERATIONS; i++)
    {
        int fd = -1;
        enum server_fd_type type = FD_TYPE_INVALID;
        unsigned access = 0, options = 0;
        NTSTATUS status = get_cached_fd(key, &fd, &type, &access, &options);
        if (warm)
        {
            assert(!status && fd == 7 && access == 3);
            continue;
        }
        if (status)
        {
            assert(status == STATUS_INVALID_HANDLE || status == DENIED);
            assert(fd == -1 && !access && !options && type == FD_TYPE_INVALID);
        }
        else if (fd == 7)
            assert(type == FD_TYPE_FILE && access == 3 && options == 0x123456);
        else
            assert(fd == 13 && type == FD_TYPE_SOCKET && access == 6 && options == 0xfedcba);
    }
    return NULL;
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    assert(!clock_gettime(CLOCK_MONOTONIC, &ts));
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

int main(int argc, char **argv)
{
    pthread_t workers[READERS];
    int fd = -1, warm = argc > 1;
    int n = warm ? atoi(argv[1]) : READERS;
    assert(n > 0 && n <= READERS);
    assert(!add_fd_to_cache(0, 0, FD_TYPE_FILE, 1, 1));
    assert(get_cached_fd(0, &fd, NULL, NULL, NULL) == STATUS_INVALID_HANDLE);
    assert(add_fd_to_cache(4, 0, FD_TYPE_FILE, 1, 1));
    assert(!get_cached_fd(7, &fd, NULL, NULL, NULL) && !fd);
    assert(remove_fd_from_cache(5) == 0 && remove_fd_from_cache(4) == -1);
    key = (FD_CACHE_BLOCK_SIZE + 1) * 4;
    fail_alloc = 1;
    assert(!add_fd_to_cache(key, 7, FD_TYPE_FILE, 3, 0x123456));
    fail_alloc = 0;
    /* Initialize the retained block before all workers start. The original
     * implementation published the pointer without atomic synchronization. */
    assert(add_fd_to_cache(key, 7, FD_TYPE_FILE, 3, 0x123456));
    assert(!pthread_barrier_init(&barrier, NULL, n + 1));
    for (int j = 0; j < n; j++)
        assert(!pthread_create(&workers[j], NULL, reader, warm ? &key : NULL));
    uint64_t start = now_ns();
    pthread_barrier_wait(&barrier);
    if (!warm)
    {
        for (int i = 0; i < 100000; i++)
        {
            assert(remove_fd_from_cache(key) == 7);
            assert(add_fd_to_cache(key, DENIED, FD_TYPE_INVALID, 0, 0));
            assert(remove_fd_from_cache(key) == -1);
            assert(add_fd_to_cache(key, 13, FD_TYPE_SOCKET, 6, 0xfedcba));
            assert(remove_fd_from_cache(key) == 13);
            assert(add_fd_to_cache(key, 7, FD_TYPE_FILE, 3, 0x123456));
        }
    }
    for (int j = 0; j < n; j++) assert(!pthread_join(workers[j], NULL));
    uint64_t elapsed = now_ns() - start;
    assert(remove_fd_from_cache(key) == 7);
    assert(!pthread_barrier_destroy(&barrier));
    if (warm) printf("%.5f\n", (double)elapsed / n / ITERATIONS);
    else puts("FD cache: descriptor zero, tags, cache errors, allocation failure and concurrent reuse passed");
    return 0;
}
