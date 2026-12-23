/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Use the actual PS5 binding header. The rest of the VM fixture stays
 * on the host. No production switch or run-time binding is required. */
#define _GNU_SOURCE
#define __PROSPERO__ 1
#include "pw_wine_pager_io.h"
#undef __PROSPERO__
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#ifdef PC5_TEST_LINK_WRAP
/* Also build with -DPC5_TEST_LINK_WRAP -Wl,--wrap=pread,--wrap=pwrite.
 * The control calls prove that both link wrappers are really active. */
/* The C compiler cannot see the linker's redirection of POSIX calls. */
static volatile unsigned wrapped;
extern ssize_t __real_pread(int, void *, size_t, off_t);
extern ssize_t __real_pwrite(int, const void *, size_t, off_t);
ssize_t sceKernelPread(int fd, void *dst, size_t n, off_t pos)
{
    ssize_t got = __real_pread(fd, dst, n, pos);
    return got < 0 ? (ssize_t)(int32_t)(UINT32_C(0x80020000) | errno) : got;
}
ssize_t sceKernelPwrite(int fd, const void *src, size_t n, off_t pos)
{
    ssize_t put = __real_pwrite(fd, src, n, pos);
    return put < 0 ? (ssize_t)(UINT32_C(0x80020000) | errno) : put;
}
ssize_t __wrap_pread(int fd, void *dst, size_t n, off_t pos)
{
    ++wrapped;
    return __real_pread(fd, dst, n, pos);
}
ssize_t __wrap_pwrite(int fd, const void *src, size_t n, off_t pos)
{
    ++wrapped;
    return __real_pwrite(fd, src, n, pos);
}
int main(void)
{
    char path[] = "/tmp/pc5-link-test-XXXXXX", byte = 0;
    int fd = mkstemp(path);
    assert(fd >= 0 && !unlink(path));
    /* Keep the reference read on pread even when Linux fortification
     * would choose the separate __pread_chk symbol for a local byte. */
    ssize_t (*volatile reference_read)(int, void *, size_t, off_t) = pread;
    assert(pwrite(fd, "a", 1, 0) == 1 && reference_read(fd, &byte, 1, 0) == 1 && byte == 'a');
    assert(wrapped == 2);
    off_t last = ((off_t)32 << 30) - 1;
    assert(pc5_pager_pwrite(fd, "z", 1, last) == 1);
    assert(pc5_pager_pread(fd, &byte, 1, last) == 1 && byte == 'z');
    assert(pc5_pager_pread(fd, &byte, 1, last + 1) == 0);
    assert(pc5_pager_pwrite(fd, "abc", 3, 75) == 3);
    char tail[3] = {0};
    assert(pc5_pager_pread(fd, tail, 3, 75) == 3 && !memcmp(tail, "abc", 3));
    assert(pc5_pager_pread(fd, tail, 3, last) == 1 && tail[0] == 'z');
    assert(pc5_pager_pread(fd, tail, 0, last + 1) == 0);
    assert(!lseek(fd, 0, SEEK_CUR) && !close(fd));
    assert(pc5_pager_pread(-1, &byte, 1, 0) < 0 && errno == EBADF);
    assert(pc5_pager_pwrite(-1, &byte, 1, 0) < 0 && errno == EBADF);
    assert(wrapped == 2);
    puts("Native pager I/O: real --wrap bindings, offset, EOF and errno passed");
    return 0;
}
#else

#define PC5_TEST_SWAP_AIO 1
#define main pc5_parallel_reference
#include "test_wine_parallel_restore.c"
#undef main

enum { VALID, SHORT_IN, INTERRUPT, SHORT_OUT, CORRUPT, WRITE_ERROR };
static unsigned scenario, native_in, native_out, posted, deleted;
static struct pc5_aio_request *pending;

ssize_t sceKernelPread(int fd, void *dst, size_t bytes, off_t offset)
{
    __atomic_fetch_add(&native_in, 1, __ATOMIC_RELAXED);
    assert(!pending);
    if (scenario == INTERRUPT) return (int32_t)(UINT32_C(0x80020000) | EINTR);
    ssize_t n = controlled_read(fd, dst, bytes, offset);
    if (scenario == CORRUPT) ((unsigned char *)dst)[bytes - 1] ^= 0x40;
    return n - (scenario == SHORT_IN);
}

ssize_t sceKernelPwrite(int fd, const void *src, size_t bytes, off_t offset)
{
    ++native_out;
    if (scenario == WRITE_ERROR) return UINT32_C(0x80020000) | ENOSPC;
    return pwrite(fd, src, bytes - (scenario == SHORT_OUT), offset);
}

int sceKernelAioSubmitWriteCommands(struct pc5_aio_request *r, int n, int priority, int *id)
{
    assert(!pending && n == 1 && priority == 2 && *id == -1);
    assert(r->fd != pc5_swap_fd && r->offset == LEN && r->nbyte == 2 * LEN);
    pending = r;
    *id = 13;
    ++posted;
    return 0;
}

int sceKernelAioPollRequest(int id, int *state)
{
    assert(pending && id == 13);
    pending->result->value = pwrite(pending->fd, pending->buf, pending->nbyte, pending->offset);
    assert(pending->result->value == 2 * LEN);
    pending->result->state = *state = PC5_AIO_COMPLETE;
    return 0;
}

int sceKernelAioDeleteRequest(int id, int *status)
{
    assert(pending && id == 13 && pending->result->state == PC5_AIO_COMPLETE);
    pending = NULL;
    *status = 0;
    ++deleted;
    return 0;
}

/* The scratch file has two disjoint ranges. A failed synchronous
 * write must not prevent the independent AIO round trip. */
static void check_probe(unsigned mode)
{
    unsigned posts = posted, reads = native_in, writes = native_out;
    scenario = mode;
    assert(!pending && !pc5_aio.pending);
    memset(&pc5_aio, 0, sizeof(pc5_aio));
    pc5_aio_probe();
    assert(pc5_aio.probing && pending && !pc5_aio.enabled);
    pc5_aio_probe();
    pc5_aio_probe();
    assert(!pending && !pc5_aio.probing && !pc5_aio.pending);
    assert(posted == posts + 1 && deleted == posted);
    unsigned write_ok = mode != WRITE_ERROR && mode != SHORT_OUT;
    unsigned aio_ok = mode == VALID || !write_ok;
    assert(native_in == reads + 1 + write_ok && native_out == writes + 1);
    assert(pc5_position_verified == (mode == VALID ? LEN : 0));
    assert(pc5_aio.enabled == aio_ok && pc5_aio.disabled == !aio_ok);
    assert(pc5_aio.rc == (aio_ok ? 0 : -6));
    scenario = VALID;
}

static void native_transfers(void)
{
    unsigned char src[LEN], dst[LEN];
    int fd = __real_open("", O_EXCL);
    assert(fd >= 0 && !__real_unlink(""));
    for (size_t i = 0; i < sizeof(src); ++i) src[i] = (unsigned char)(i ^ (i >> 7));
    off_t tail = ((off_t)32 << 30) - LEN;
    unsigned reads = native_in, writes = native_out;
    assert(pc5_pager_pwrite(fd, src, LEN, tail) == LEN);
    assert(pc5_pager_pread(fd, dst, LEN, tail) == LEN);
    assert(!memcmp(src, dst, LEN) && !lseek(fd, 0, SEEK_CUR));
    scenario = INTERRUPT;
    errno = 0;
    assert(pc5_pager_pread(fd, dst, LEN, tail) == -1 && errno == EINTR);
    scenario = SHORT_OUT;
    assert(pc5_pager_pwrite(fd, src, LEN, tail) == LEN - 1);
    scenario = WRITE_ERROR;
    assert(pc5_pager_pwrite(fd, src, LEN, tail) == -1 && errno == ENOSPC);
    assert(native_in == reads + 2 && native_out == writes + 3);
    assert(pc5_io_error(-1) == -1 && errno == EIO);
    assert(pc5_io_error(0x80020000) == -1 && errno == EIO);
    assert(pc5_io_error(0x180020004LL) == -1 && errno == EIO);
    assert(pc5_io_error(0x80020104) == -1 && errno == EIO);
    assert(pc5_pager_pwrite(fd, src, (size_t)INT32_MAX + 1, tail) == -1 && errno == EIO);
    assert(pc5_pager_pread(fd, dst, (size_t)INT32_MAX + 1, tail) == -1 && errno == EIO);
    assert(native_in == reads + 2 && native_out == writes + 3);
    scenario = VALID;
    assert(!__real_close(fd));
}

/* Validate the physical identity of both existing banks, including
 * reverse scans, a short speculative transfer, stale bytes and retries. */
static void exchange_banks(unsigned reverse, int mode, int bad, int retry)
{
    unsigned char (*fill)[LEN] = pc5_fill_pages;
    unsigned char (*front)[LEN] = pc5_front_pages;
    uint64_t moved = pc5_reads.exchanged, loans = pc5_reads.borrowed;
    start_stream(mode);
    for (unsigned i = 0; i < 3; ++i) assert(!restore(reverse ? 7 - i : i));
    if (mode == SHORT_RANGE) {
        assert(pc5_front_pages == front && pc5_fill_pages == fill && !pc5_window.valid);
        assert(pc5_reads.exchanged == moved && io.calls == 4);
        io.mode = NORMAL;
    } else {
        assert(pc5_front_pages == fill && pc5_fill_pages == front);
        assert(pc5_reads.exchanged == moved + 5 && io.calls == 3);
        assert(last_source == fill[reverse ? 5 : 0]);
    }
    for (unsigned i = 3; i < 8; ++i) {
        unsigned n = reverse ? 7 - i : i;
        if (bad && i == 3) {
            unsigned bit = slot_of(n) - pc5_window.base;
            assert(pc5_window.valid & (1u << bit));
            pc5_front_pages[bit][LEN - 1] ^= 0x30;
            assert(__wine_ps5_fault_read(va(n), &vm) == -EIO && !pc5_handoff);
            assert(!(pc5_window.valid & (1u << bit)) && commits == 3);
        }
        oom = retry && i == 3;
        assert(!restore(n));
        if (mode == NORMAL && !bad) {
            if (retry && i == 3) assert(last_source == pc5_store.decoded);
            else assert(last_source == fill[reverse ? 7 - i : i - 2]);
        }
    }
    if (mode == NORMAL && !bad) assert(pc5_reads.borrowed == loans + 5 && io.calls == 3);
    assert(!pc5_handoff && !pc5_lane_active && !pc5_window.valid);
    assert(!pthread_mutex_unlock(&vm));
}

static void joined_range(void)
{
    struct fault faults[2] = {{2, -1}, {2, -1}};
    pthread_t threads[2];
    start_stream(HOLD_RANGE);
    assert(!restore(0) && !restore(1));
    unsigned char (*fill)[LEN] = pc5_fill_pages;
    assert(!pthread_mutex_unlock(&vm));
    for (unsigned i = 0; i < 2; ++i) {
        assert(!pthread_create(threads + i, NULL, worker, faults + i));
        wait_for_reads(i + 1, 3);
    }
    assert(!pthread_mutex_lock(&vm));
    assert(pc5_lane[0].refs == 2 && pc5_fill_pages == fill);
    assert(!pthread_mutex_unlock(&vm));
    release_reads();
    for (unsigned i = 0; i < 2; ++i) assert(!pthread_join(threads[i], NULL));
    assert((!faults[0].rc && faults[1].rc == -EAGAIN) || (!faults[1].rc && faults[0].rc == -EAGAIN));
    assert(!pthread_mutex_lock(&vm));
    assert(pc5_fill_pages == fill && !pc5_lane_active && commits == 3);
    for (unsigned i = 3; i < 8; ++i) assert(!restore(i));
    assert(commits == 8 && !pc5_window.valid);
    assert(!pthread_mutex_unlock(&vm));
}

int main(void)
{
    alarm(20);
    native_transfers();
    check_probe(VALID);
    check_probe(SHORT_IN);
    check_probe(CORRUPT);
    check_probe(INTERRUPT);
    check_probe(SHORT_OUT);
    check_probe(WRITE_ERROR);
    /* A failed AIO check leaves both synchronous imports unchanged. */
    native_transfers();
    unsigned reads = native_in, writes = native_out;
    assert(!pthread_mutex_init(&vm, NULL));
    for (unsigned i = 0; i < PAGES; ++i)
        for (unsigned j = 0; j < LEN; ++j) data[i][j] = (unsigned char)(i + j * 17 + j / 101);
    for (unsigned i = 0; i < 16; ++i) exchange_banks(i & 1, NORMAL, 0, !!(i & 2));
    exchange_banks(0, SHORT_RANGE, 0, 0);
    exchange_banks(1, NORMAL, 1, 0);
    replace_neighbor();
    joined_range();
    assert(!pthread_mutex_destroy(&vm));
    alarm(0);
    assert(native_in > reads && native_out > writes);
    puts("Native pager I/O: fixed imports, AIO readback, errors, 32 GiB offsets, exchange, join and retry passed");
    return 0;
}
#endif
