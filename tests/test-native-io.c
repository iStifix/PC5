/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Same unlinked files, data model, fault protocol and concurrent readers
 * as the ordinary restore test. Only the calibration clock is synthetic. */
#define PC5_TEST_NATIVE_IO 1
#define main pc5_parallel_reference
#include "test_wine_parallel_restore.c"
#undef main

enum {
    VALID, SHORT_IN, INTERRUPT, SHORT_OUT, CORRUPT, READ_BUDGET, WRITE_BUDGET, STOPPED,
    BAD_WRITE, STALE_READ, STALE_WRITE, BACKWARDS, SLOW_DISK, LATE_ERROR, ONE_LOSS
};
static unsigned scenario, stamp, fast_mask, native_in, native_out, seen_offsets;
static uint64_t ticks, cost;

ssize_t __real_pread(int fd, void *dst, size_t bytes, off_t offset)
{
    ++native_in;
    if (!native_out && (offset == LEN || offset == LEN * 2)) seen_offsets |= 1u << (offset == LEN * 2);
    cost = fast_mask & 1 ? 30 : 100;
    if (scenario == READ_BUDGET) cost = 500000;
    if (scenario == INTERRUPT) { errno = EINTR; return -1; }
    if (scenario == STALE_READ) return (ssize_t)bytes;
    ssize_t n = controlled_read(fd, dst, bytes, offset);
    if (scenario == CORRUPT) ((unsigned char *)dst)[LEN / 2] ^= 0x40;
    return n - (scenario == SHORT_IN);
}

ssize_t __real_pwrite(int fd, const void *src, size_t bytes, off_t offset)
{
    ++native_out;
    cost = fast_mask & 2 ? 40 : 100;
    if (scenario == WRITE_BUDGET) cost = 10000000;
    if (scenario == SLOW_DISK) cost = 490000;
    if (scenario == ONE_LOSS && native_out == 2) cost = 110;
    if (scenario == STALE_WRITE) return (ssize_t)bytes;
    if (scenario == LATE_ERROR && native_out == 5) { errno = EIO; return -1; }
    ssize_t n = pwrite(fd, src, bytes - (scenario == SHORT_OUT), offset);
    if (scenario == BAD_WRITE) {
        unsigned char wrong = ((const unsigned char *)src)[LEN / 2] ^ 0xa1;
        assert(pwrite(fd, &wrong, 1, offset + LEN / 2) == 1);
    }
    return n;
}

/* Each call with no measured operation costs 100 ns by default. For the
 * disk latency case, only the paired legacy writes take 570 microseconds.
 * This models a series that the old shared 2-ms timer could not finish. */
static uint64_t calibration_clock(void)
{
    if (scenario == STOPPED) return 0;
    ++stamp;
    if (scenario == BACKWARDS && stamp == 8) return ticks - 1;
    if (scenario == SLOW_DISK && stamp > 34 && (stamp - 35) % 3 == 1 && !cost)
        cost = 570000;
    ticks += cost ? cost : 100;
    cost = 0;
    return ticks;
}

static void qualify(unsigned mode, unsigned select, unsigned rstop, unsigned wstop)
{
    unsigned char src[2 * LEN], dst[2 * LEN];
    struct pc5_io_sample samples[2];
    int fd = __real_open("", O_EXCL);
    assert(fd >= 0 && !__real_unlink(""));
    scenario = mode;
    stamp = native_in = native_out = seen_offsets = 0;
    ticks = cost = 0;
    fast_mask = select;
    pc5_pager_reader = controlled_read;
    pc5_pager_writer = pwrite;
    for (size_t i = 0; i < sizeof(src); ++i)
        src[i] = (unsigned char)((i * 29u) ^ (i >> 7) ^ 0xa7u);
    assert(memcmp(src, src + LEN, LEN));
    /* The real probe borrows exactly these two pre-verified SCE AIO pages. */
    assert(pwrite(fd, src, sizeof(src), LEN) == (ssize_t)sizeof(src));
    assert(pread(fd, dst, sizeof(dst), LEN) == (ssize_t)sizeof(dst) && !memcmp(src, dst, sizeof(src)));
    unsigned rc = pc5_pager_probe(fd, src, dst, calibration_clock, samples);
    assert(samples[0].stop == rstop && samples[1].stop == wstop);
    assert(pc5_io_tested(samples) == (rstop == PC5_CAL_DONE));
    assert(pc5_io_tested(samples + 1) == (wstop == PC5_CAL_DONE || wstop == PC5_CAL_SLOW));
    if (!rstop) {
        assert(samples[0].pairs == 8 && native_in == 8 && seen_offsets == 3);
        assert(samples[0].routed == 800 && samples[0].direct == (select & 1 ? 240 : 800));
        assert(samples[0].wins == (select & 1 ? 8 : 0));
    } else select &= ~1u;
    if (!wstop) {
        assert(samples[1].pairs == 5 && native_out == 5);
        if (mode == SLOW_DISK) {
            assert(samples[1].routed == 2850000 && samples[1].direct == 2450000);
            assert(ticks > 5000000 && ticks < 10000000);
        } else {
            assert(samples[1].routed == 500 && samples[1].direct == (mode == ONE_LOSS ? 270 : 200));
            assert(samples[1].wins == (mode == ONE_LOSS ? 4 : 5));
        }
    } else {
        if (wstop == PC5_CAL_SLOW) assert(samples[1].pairs == 2 && native_out == 2);
        if (mode == LATE_ERROR) assert(samples[1].pairs == 4 && samples[1].wins == 4);
        select &= ~2u;
    }
    assert(rc == select);
    assert(pc5_pager_reader == (select & 1 ? __real_pread : controlled_read));
    assert(pc5_pager_writer == (select & 2 ? __real_pwrite : pwrite));
    assert(pread(fd, dst + LEN, LEN, 2 * LEN) == LEN && !memcmp(dst + LEN, src + LEN, LEN));
    if (mode == VALID && select == 3) {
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
    qualify(SHORT_IN, 3, PC5_CAL_SHORT, 0);
    qualify(INTERRUPT, 3, PC5_CAL_SHORT, 0);
    qualify(SHORT_OUT, 3, 0, PC5_CAL_SHORT);
    qualify(CORRUPT, 3, PC5_CAL_CONTENT, 0);
    qualify(READ_BUDGET, 3, PC5_CAL_BUDGET, 0);
    qualify(WRITE_BUDGET, 3, 0, PC5_CAL_BUDGET);
    qualify(STOPPED, 3, PC5_CAL_CLOCK, PC5_CAL_CLOCK);
    qualify(BAD_WRITE, 3, 0, PC5_CAL_CONTENT);
    qualify(STALE_READ, 3, PC5_CAL_CONTENT, 0);
    qualify(STALE_WRITE, 3, 0, PC5_CAL_CONTENT);
    qualify(BACKWARDS, 3, PC5_CAL_CLOCK, 0);
    qualify(SLOW_DISK, 3, 0, 0);
    qualify(LATE_ERROR, 3, 0, PC5_CAL_SHORT);
    qualify(ONE_LOSS, 3, 0, 0);
    for (unsigned i = 0; i < 4; ++i) qualify(VALID, i, 0, i & 2 ? 0 : PC5_CAL_SLOW);
    assert(!pc5_io_faster(&(struct pc5_io_sample){1000, 948, 3, 5, 0}));
    assert(!pc5_io_faster(&(struct pc5_io_sample){1000, 950, 5, 5, 0}));
    assert(!pc5_io_faster(&(struct pc5_io_sample){1000, 940, 6, 8, 0}));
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
