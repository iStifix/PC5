/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Same unlinked files, data model, fault protocol and concurrent readers
 * as the ordinary restore test. Only the calibration clock is synthetic. */
#define PC5_TEST_NATIVE_IO 1
#define main pc5_parallel_reference
#include "test_wine_parallel_restore.c"
#undef main

enum { VALID, SHORT_IN, INTERRUPT, SHORT_OUT, CORRUPT, BUDGET, STOPPED };
static unsigned scenario, stamp, fast_mask;
static unsigned native_in, native_out;
static uint64_t ticks;

ssize_t __real_pread(int fd, void *dst, size_t bytes, off_t offset)
{
    ++native_in;
    if (scenario == INTERRUPT) { errno = EINTR; return -1; }
    ssize_t n = controlled_read(fd, dst, bytes, offset);
    if (scenario == CORRUPT) ((unsigned char *)dst)[LEN / 2] ^= 0x40;
    return n - (scenario == SHORT_IN);
}
ssize_t __real_pwrite(int fd, const void *src, size_t bytes, off_t offset)
{
    ++native_out;
    return pwrite(fd, src, bytes - (scenario == SHORT_OUT), offset);
}

/* The collection order is AB, BA, AB, BA, AB. Each pair is made of
 * two (out, in) transactions, using opposite bindings to cross-check. */
static uint64_t calibration_clock(void)
{
    if (scenario == STOPPED) return 0;
    if (!stamp++) return ticks = 1;
    unsigned step = stamp - 2;
    unsigned direct = ((step / 6) ^ (step / 3)) & 1;
    if (step % 3 == 0) return ++ticks;
    if (scenario == BUDGET) return ticks += 2000000;
    if (step % 3 == 1) return ticks += direct && (fast_mask & 2) ? 40 : 100;
    return ticks += !direct && (fast_mask & 1) ? 30 : 100;
}

static void qualify(unsigned mode, unsigned select)
{
    unsigned char src[LEN], dst[LEN];
    struct pc5_io_sample samples[2] = {{0}};
    int fd = __real_open("", O_EXCL);
    assert(fd >= 0 && !__real_unlink(""));
    scenario = mode;
    stamp = native_in = native_out = 0;
    fast_mask = select;
    pc5_pager_reader = controlled_read;
    pc5_pager_writer = pwrite;
    memset(src, 0x57, sizeof(src));
    memset(dst, 0xd8, sizeof(dst));
    unsigned rc = pc5_pager_probe(fd, src, dst, calibration_clock, samples);
    if (mode == VALID) {
        assert(rc == (4 | select));
        assert(native_in == 5 && native_out == 5);
        assert(samples[0].routed == 500 && samples[1].routed == 500);
        assert(samples[0].direct == (select & 1 ? 150 : 500));
        assert(samples[1].direct == (select & 2 ? 200 : 500));
    } else {
        assert(!rc);
        select = 0;
    }
    assert(pc5_pager_reader == (select & 1 ? __real_pread : controlled_read));
    assert(pc5_pager_writer == (select & 2 ? __real_pwrite : pwrite));
    if (select == 3) {
        off_t tail = ((off_t)32 << 30) - LEN;
        assert(pc5_pager_pwrite(fd, src, LEN, tail) == LEN);
        assert(pc5_pager_pread(fd, dst, LEN, tail) == LEN);
        assert(!memcmp(src, dst, LEN) && !lseek(fd, 0, SEEK_CUR));
        unsigned in = native_in, out = native_out;
        scenario = INTERRUPT;
        assert(pc5_pager_pread(fd, dst, LEN, tail) == -1 && errno == EINTR);
        scenario = SHORT_OUT;
        assert(pc5_pager_pwrite(fd, src, LEN, tail) == LEN - 1);
        assert(native_in == in + 1 && native_out == out + 1);
        scenario = VALID;
    }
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
    for (unsigned i = SHORT_IN; i <= STOPPED; ++i) qualify(i, 3);
    for (unsigned i = 0; i < 4; ++i) qualify(VALID, i);
    assert(!pc5_io_faster(&(struct pc5_io_sample){1000, 948, 3}));
    assert(!pc5_io_faster(&(struct pc5_io_sample){1000, 950, 5}));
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
    puts("Native pager I/O: calibration, error paths, 32 GiB offsets, bank exchange, join and retry passed");
    return 0;
}
