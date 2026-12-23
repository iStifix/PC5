/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#if defined(PC5_TEST_CPU_LOANS) && defined(PC5_TEST_AIO_WAIT)
enum { N = 640 }; /* Six simultaneous CPU prefixes, plus GPU traffic. */
#else
enum { N = 160 };
#endif
enum { LEN = 16384, DISK_SLOTS = 2097152 };
static unsigned char source[N][LEN], restored[N][LEN], closed[N];
static uintptr_t address[N];
static unsigned opens, closes, unlinks, spills, restores;
static size_t last_write;
static unsigned write_calls, short_call;
static int fail_write;
static unsigned read_calls, read_ranges;
static int partial_prefetch, deny_read;
static uint64_t read_bytes;
static int deny_open, deny_unlink, short_write, fail_spill = -1, fail_restore = -1;
static char name[128];

/* Redirect the title's file into our private temporary directory. Verify
 * the original descriptor flags and use the actual host file operations. */
int __real_open(const char *path, int flags, ...)
{
    va_list args;
    va_start(args, flags);
    int mode = va_arg(args, int);
    va_end(args);
    assert(path && mode == 0600 && (flags & O_ACCMODE) == O_RDWR);
    assert((flags & (O_CREAT | O_EXCL | O_CLOEXEC)) == (O_CREAT | O_EXCL | O_CLOEXEC));
    if (deny_open) { errno = EACCES; return -1; }
    int fd = open(name, flags, mode);
    if (fd >= 0) ++opens;
    return fd;
}
int __real_close(int fd)
{
    ++closes;
    return close(fd);
}
int __real_unlink(const char *path)
{
    assert(path);
    if (deny_unlink) { errno = EACCES; return -1; }
    ++unlinks;
    return unlink(name);
}
static pthread_barrier_t writer_join;
static int interleave_io;
static void handoff(void)
{
    int result = pthread_barrier_wait(&writer_join);
    assert(!result || result == PTHREAD_BARRIER_SERIAL_THREAD);
}
static ssize_t write_record(int fd, const void *p, size_t size, off_t offset)
{
    if (interleave_io && size == 16 * LEN) {
        handoff();
        handoff();
    }
    struct stat st;
    assert(!fstat(fd, &st) && !st.st_nlink && (fcntl(fd, F_GETFD) & FD_CLOEXEC));
    assert(size && size <= 64 * LEN && !(size % LEN));
    assert(offset >= 0 && offset + (off_t)size <= (off_t)LEN * DISK_SLOTS && !(offset % LEN));
    ++write_calls;
    last_write = size;
    if (fail_write) { errno = ENOSPC; return -1; }
    return pwrite(fd, p, short_write || short_call == write_calls ? (size > LEN ? LEN + 97 : 97) : size, offset);
}
static unsigned index_of(const void *addr)
{
    for (unsigned i = 0; i < N; ++i) if ((uintptr_t)addr == address[i]) return i;
    abort();
}
int __wine_ps5_closed_spill(void *addr, void *contents)
{
    unsigned i = index_of(addr);
    assert(!closed[i]);
    ++spills;
    errno = EBUSY;
    if ((int)i == fail_spill) return -1;
    memcpy(contents, source[i], LEN);
    closed[i] = 1;
    return 0;
}
int __wine_ps5_closed_restore(void *addr, const void *contents)
{
    unsigned i = index_of(addr);
    assert(closed[i] && !memcmp(contents, source[i], LEN));
    ++restores;
    errno = ENOMEM;
    if ((int)i == fail_restore) return -1;
    memcpy(restored[i], contents, LEN);
    closed[i] = 0;
    return 0;
}

static unsigned rw_spills, rw_restores;
static void check_destination(void *contents);
int __wine_ps5_spill_commit(void *addr, void *contents)
{
    check_destination(contents);
    ++rw_spills;
    return __wine_ps5_closed_spill(addr, contents);
}
int __wine_ps5_restore_commit(void *addr, const void *contents, size_t bytes)
{
    assert(bytes == LEN);
    ++rw_restores;
    return __wine_ps5_closed_restore(addr, contents);
}

static ssize_t read_record(int fd, void *p, size_t size, off_t offset)
{
    assert(size && size <= 8 * LEN && !(size % LEN));
    assert(offset >= 0 && offset + (off_t)size <= (off_t)LEN * DISK_SLOTS && !(offset % LEN));
    ++read_calls;
    if (size > LEN) ++read_ranges;
    if (deny_read) { errno = EIO; return -1; }
    if (partial_prefetch && size > LEN) size = LEN + 71;
    ssize_t got = pread(fd, p, size, offset);
    if (got > 0) read_bytes += (size_t)got;
    return got;
}

/* Keep real I/O. Script only the monotonic timestamps in the cost test. */
static int fault_recycling;
static uint64_t ticks[8];
static unsigned tick_count, tick, reports;
static char summary[1024];
static int test_clock(clockid_t id, struct timespec *ts)
{
    assert(id == CLOCK_MONOTONIC);
    if (!tick_count) return clock_gettime(id, ts);
    assert(tick < tick_count);
    uint64_t us = ticks[tick++];
    errno = EAGAIN;
    if (!us) return -1;
    ts->tv_sec = us / 1000000;
    ts->tv_nsec = (us % 1000000) * 1000;
    return 0;
}
static int capture_report(FILE *stream, const char *fmt, ...)
{
    assert(stream == stderr);
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(summary, sizeof(summary), fmt, args);
    va_end(args);
    assert(n > 0 && n < (int)sizeof(summary) && summary[n - 1] == '\n');
    assert(!strncmp(summary, "wine-ps5: swap_io pread_calls=", strlen("wine-ps5: swap_io pread_calls=")));
    ++reports;
    errno = EIO;
    return n;
}

static void *track_copy(void *dst, const void *src, size_t bytes);
#define memcpy track_copy
#define pwrite write_record
#define pread read_record
#define clock_gettime test_clock
#define fprintf capture_report
#define PC5_TEST_SPANS 1
#include "pw_wine_private_store.h"
#undef fprintf
#undef clock_gettime
#undef pwrite
#undef pread
#undef memcpy
_Static_assert((int)PC5_STORE_DISK == DISK_SLOTS, "32 GiB logical swap limit");

static unsigned staged, duplicate_copies;
static unsigned span_transactions, span_moves;
static uint64_t expected_from, expected_to;
int __wine_ps5_spill_span(void *addr, void *contents, unsigned pages)
{
    assert(pages >= 2 && pages <= 16 && !pc5_store.pending && pc5_batch.active && !pc5_batch.writing);
    unsigned start = index_of(addr);
    assert(start + pages <= N && !fault_recycling);
    for (unsigned i = 0; i < pages; ++i) {
        assert(!closed[start + i] && address[start + i] == (uintptr_t)addr + i * LEN);
        uint32_t id = *pc5_store_find(address[start + i]);
        assert(id && pc5_record(id)->length == PC5_STORE_BUSY);
        unsigned bit = pc5_record(id)->first - 1 - pc5_batch.base;
        assert(bit < 64 && !(pc5_batch.mask & (UINT64_C(1) << bit)));
        assert(pc5_batch.pages[bit] == (unsigned char *)contents + i * LEN);
        if ((int)(start + i) == fail_spill) return -1;
    }
    ++span_transactions;
    memcpy(contents, source[start], pages * LEN);
    memset(closed + start, 1, pages);
    return 0;
}
static void *track_copy(void *dst, const void *src, size_t bytes)
{
    uintptr_t target = (uintptr_t)dst - (uintptr_t)pc5_batch.pages;
    if (target < sizeof(pc5_batch.pages)) {
        uintptr_t origin = (uintptr_t)src - (uintptr_t)pc5_batch.pages;
        if (origin < sizeof(pc5_batch.pages) && expected_from && expected_to) {
            assert(bytes == LEN && origin > target && !(origin % LEN) && !(target % LEN));
            uint64_t from = UINT64_C(1) << (origin / LEN), to = UINT64_C(1) << (target / LEN);
            assert((from & expected_from) && (to & expected_to));
            assert(!((from | to) & pc5_batch.mask));
            expected_from ^= from;
            expected_to ^= to;
            ++span_moves;
        } else ++duplicate_copies;
    }
    return memcpy(dst, src, bytes);
}
static void check_destination(void *contents)
{
    assert(!((uintptr_t)contents % LEN));
    assert(pc5_store.pending && pc5_store.records[pc5_store.pending - 1].length == PC5_STORE_BUSY);
#ifdef PC5_DEFERRED_WRITE
    if (pc5_defer_capture) {
        unsigned slot = pc5_store.records[pc5_store.pending - 1].first - 1;
        unsigned i = slot - pc5_defer_capture->base;
        assert(!pc5_batch.active && i < PC5_BATCH_PAGES);
        assert(!(pc5_defer_capture->mask & (UINT64_C(1) << i)));
        assert(contents == pc5_defer_capture->pages[i]);
        ++staged;
        return;
    }
#endif
    if (!pc5_batch.active) {
        assert(contents == pc5_store.capture);
        return;
    }
    unsigned slot = pc5_store.records[pc5_store.pending - 1].first - 1;
    unsigned i = slot - pc5_batch.base;
    assert(i < PC5_BATCH_PAGES && !(pc5_batch.mask & (UINT64_C(1) << i)));
    assert(contents == pc5_batch.pages[i]);
    ++staged;
}

static int visit(uintptr_t at, size_t size, int op)
{
    errno = EDOM;
    int rc = __wine_ps5_closed_range((void *)at, size, op);
    assert(errno == EDOM);
    return rc;
}
static void save(unsigned i)
{
    errno = EDOM;
    assert(!__wine_ps5_save_closed((void *)address[i]) && errno == EDOM);
    assert(closed[i] && visit(address[i], LEN, 0) == 1);
}
static void restore(unsigned i)
{
    assert(!visit(address[i], LEN, 1) && !closed[i]);
    assert(!memcmp(restored[i], source[i], LEN) && !visit(address[i], LEN, 0));
}
static void empty(void)
{
    assert(!pc5_store_active() && pc5_swap_fd == -1 && opens == closes);
}
static void ranges(void)
{
    fail_spill = 0;
    errno = EDOM;
    assert(__wine_ps5_save_closed((void *)address[0]) == -1 && errno == EDOM);
    assert(!closed[0] && spills == 1);
    empty();
    fail_spill = -1;
    save(0);
    assert(__wine_ps5_save_closed((void *)address[0]) == -1 && spills == 2);
    assert(!visit(address[0] - 1, 1, 0) && !visit(address[0], 0, 0));
    assert(visit(address[0] - 1, 2, 0) == 1 && visit(address[1] - 1, 1, 0) == 1);
    assert(!visit(address[1], LEN, 0) && visit(UINTPTR_MAX - 2, 4, 0) == -1);
    assert(visit(address[0], LEN, -1) == -1 && visit(address[0], LEN, 5) == -1);
    assert(!visit(address[0], LEN, 4));
    assert(visit(address[0], LEN, 3) == 1);
    save(1);
    save(2);
    assert(opens == 0 && !private_reads && !private_writes);
    fail_restore = 1;
    assert(visit(address[1] - 1, LEN + 2, 1) == -1);
    assert(!closed[0] && closed[1] && closed[2] && pc5_store_active() == 2);
    fail_restore = -1;
    assert(!visit(address[1] - 1, LEN + 2, 1));
    empty();
    memset(source[0], 0x5e, LEN);
    save(0);
    restore(0);
    empty();
}
static void raw_io(void)
{
    unsigned old = restores;
    save(3);
    save(4);
    assert(opens == 1 && private_writes == 2 && pc5_swap_fd >= 0);
    unsigned char byte;
    assert(pread(pc5_swap_fd, &byte, 1, 11) == 1 && byte == source[3][11]);
    byte ^= 0x80;
    assert(pwrite(pc5_swap_fd, &byte, 1, 11) == 1);
    assert(visit(address[3], LEN, 1) == -1 && restores == old && closed[3]);
    assert(visit(address[3], 1, 0) == 1);
    assert(pwrite(pc5_swap_fd, source[3], LEN, 0) == LEN);
    restore(3);
    assert(pc5_swap_fd >= 0 && !ftruncate(pc5_swap_fd, LEN + 89));
    assert(visit(address[4], LEN, 1) == -1 && restores == old + 1 && closed[4]);
    assert(pwrite(pc5_swap_fd, source[4], LEN, LEN) == LEN);
    fail_restore = 4;
    assert(visit(address[4], LEN, 1) == -1 && closed[4] && pc5_swap_fd >= 0);
    fail_restore = -1;
    restore(4);
    empty();
    source[3][108] ^= 0x3a;
    save(3);
    restore(3);
    empty();
}
static void failed_write(void)
{
    for (int failure = 0; failure < 3; ++failure) {
        deny_open = failure == 0;
        deny_unlink = failure == 1;
        short_write = failure == 2;
        unsigned before = spills;
        uint64_t reads = private_reads;
        save(3);
        assert(__wine_ps5_save_closed((void *)address[4]) == -1 && spills == before + 1);
        if (deny_unlink) {
            struct stat st;
            assert(!stat(name, &st) && !st.st_size && !unlink(name));
        }
        restore(3);
        assert(private_reads == reads);
        empty();
    }
    deny_open = deny_unlink = short_write = 0;
}
static void large_range(void)
{
    save(0);
    save(4);
    save(6);
    save(7);
    assert(address[6] - address[0] > (uintptr_t)LEN * PC5_STORE_BUCKETS);
    assert(visit(address[1], address[6] - address[1], 0) == 1);
    uint64_t reads = private_reads;
    assert(!visit(address[1], address[6] - address[1], 2));
    closed[4] = 0; /* destructive decommit */
    assert(!visit(address[4], LEN, 0) && reads == private_reads && pc5_store_active() == 3);
    assert(!visit(address[0] + 1, address[7] - address[0], 1));
    assert(!closed[0] && !closed[6] && !closed[7]);
    empty();
    save(4);
    restore(4);
    empty();
}
static void read_write(void)
{
    void *a = (void *)address[1], *b = (void *)address[3], *c = (void *)address[4];
    save(1);
    assert(__wine_ps5_load_rw(a) == -1 && __wine_ps5_drop_rw(a) == -1);
    assert(__wine_ps5_save_rw(a) == -1 && !rw_spills);
    assert(!__wine_ps5_save_rw(b) && rw_spills == 1);
    assert(!visit(address[3], LEN, 0) && visit(address[3], LEN, 3) == 1);
    assert(visit(address[3], LEN, 4) == 1);
    assert(!visit(address[1], address[7]-address[1], 1));
    assert(!closed[1] && closed[3] && !rw_restores);
    fail_restore = 3;
    assert(__wine_ps5_load_rw(b) == -1 && visit(address[3], LEN, 3));
    fail_restore = -1;
    assert(!__wine_ps5_load_rw(b) && rw_restores == 2 && !memcmp(source[3], restored[3], LEN));
    empty();
    short_write = 1;
    assert(!__wine_ps5_save_rw(b) && pc5_store.pending);
    assert(__wine_ps5_save_rw(c) == -1 && !closed[4]);
    assert(!__wine_ps5_load_rw(b) && !pc5_store.pending);
    short_write = 0;
    empty();
    assert(!__wine_ps5_save_rw(a));
    assert(!__wine_ps5_drop_rw(a) && __wine_ps5_drop_rw(a) == -1);
    closed[1] = 0;
    save(1);
    assert(!__wine_ps5_save_rw(b));
    assert(!visit(address[1], address[7]-address[1], 2));
    closed[1] = closed[3] = 0;
    empty();
    /* Address the last slot without allocating a 32 GiB file. */
    memset(&pc5_store.disk, 0, sizeof(pc5_store.disk));
    pc5_store.disk.high = PC5_STORE_DISK - 1;
    assert(!__wine_ps5_save_rw(c));
    struct stat st;
    assert(!fstat(pc5_swap_fd, &st) && st.st_size == (off_t)PC5_STORE_DISK * LEN);
    assert(!__wine_ps5_load_rw(c) && !memcmp(restored[4], source[4], LEN));
    empty();
}

static void fresh_batch(void)
{
    empty();
    assert(!pc5_batch.active && !pc5_batch.mask && !pc5_batch.failed);
    memset(&pc5_store.disk, 0, sizeof(pc5_store.disk));
    write_calls = 0;
    last_write = 0;
    errno = EDOM;
    __wine_ps5_batch_begin();
}
static void save_rw(unsigned i)
{
    errno = EDOM;
    assert(!__wine_ps5_save_rw((void *)address[i]) && errno == EDOM);
    assert(closed[i] && visit(address[i], LEN, 4));
}
static void load_rw(unsigned i)
{
    errno = EDOM;
    assert(!__wine_ps5_load_rw((void *)address[i]) && errno == EDOM);
    assert(!closed[i] && !memcmp(source[i], restored[i], LEN));
}
static void grouped_staging(void)
{
    for (unsigned pages = 2; pages <= 16; ++pages) {
        fresh_batch();
        save_rw(7);
        unsigned before = span_transactions;
        for (unsigned i = 0; i < pages; ++i) {
            fail_spill = 8 + i;
            assert(__wine_ps5_save_span((void *)address[8], pages) && errno == EDOM);
            assert(!pc5_store.pending && pc5_store.active == 1 && pc5_batch.mask == 1);
            assert(pc5_store.disk.used == 1 && !write_calls && before == span_transactions);
        }
        fail_spill = -1;
        assert(!__wine_ps5_save_span((void *)address[8], pages));
        assert(span_transactions == before + 1 && !pc5_store.pending && !write_calls);
        assert(__wine_ps5_save_span((void *)address[8], pages));
        assert(!__wine_ps5_batch_end() && write_calls == 1 && last_write == (pages + 1) * LEN);
        for (unsigned j = pages + 1; j; --j) load_rw(6 + j);
        empty();
    }
    fresh_batch();
    save_rw(15); /* An interior conflict cancels all earlier BUSY claims. */
    assert(__wine_ps5_save_span((void *)address[8], 16));
    assert(pc5_store.active == 1 && pc5_store.disk.used == 1 && !pc5_store.pending && pc5_batch.mask == 1);
    assert(!__wine_ps5_batch_end());
    load_rw(15);
    fresh_batch();
    pc5_store.disk.high = PC5_STORE_DISK - 2;
    assert(__wine_ps5_save_span((void *)address[8], 16));
    assert(!pc5_store.active && !pc5_store.disk.used && !pc5_store.pending && !pc5_batch.mask);
    assert(!__wine_ps5_batch_end());
    fresh_batch();
    memset(source[11], 0, LEN);
    memset(source[13], 0x32, LEN);
    expected_from = 3u << 14;
    expected_to = (1u << 3) | (1u << 5);
    assert(!__wine_ps5_save_span((void *)address[8], 16));
    assert(!pc5_store.pending && pc5_live_zeros && pc5_store.ram.used);
    assert(!expected_from && !expected_to && span_moves == 2);
    assert(pc5_batch.mask == 0x3fff && pc5_store.disk.used == 14);
    assert(!__wine_ps5_batch_end());
    assert(write_calls == 1 && last_write == 14 * LEN);
    for (unsigned i = 0; i < 16; ++i) load_rw(8 + (i * 7 % 16));
    for (unsigned i = 8; i < 24; ++i)
        for (unsigned j = 0; j < LEN; ++j) source[i][j] = (unsigned char)(j * 29 + i);
    fresh_batch();
    for (unsigned i = 0; i < 4; ++i) assert(!__wine_ps5_save_span((void *)address[8 + 16 * i], 16));
    assert(pc5_batch.mask == UINT64_MAX && __wine_ps5_save_span((void *)address[72], 2) != 0);
    short_write = 1;
    assert(__wine_ps5_batch_end() && pc5_batch.failed && pc5_batch.mask == UINT64_MAX);
    short_write = 0;
    for (unsigned i = 0; i < 64; ++i) load_rw(8 + (i * 13 % 64));
    empty();
    assert(!pc5_batch.mask && !pc5_store.pending);
    puts("Grouped staging: 2..16 pages, rollback at every slot, full, packed, zero and short writes passed");
}
/* Verify one dense suffix at arbitrary bank positions, including bit
 * 63. Each donor is copied once and the staged prefix never moves. */
static void compact_staging(void)
{
    static const unsigned raw_masks[] = {0, 0xffff, 0x00ff, 0xff00, 0xaaaa, 0x8119, 0x8001, 0x900f};
    unsigned before = span_moves, groups = 0, calls = 0;
    for (unsigned trial = 0; trial < 2; ++trial)
    for (unsigned m = 0; m < sizeof(raw_masks) / sizeof(raw_masks[0]); ++m) {
        unsigned raw = raw_masks[m], live = __builtin_popcount(raw), prefix = (1u << live) - 1;
        unsigned offset = trial ? 48 : 0;
        fresh_batch();
        for (unsigned i = 0; i < offset; ++i) save_rw(8 + i);
        for (unsigned i = 0; i < 16; ++i)
            if (!(raw & (1u << i))) memset(source[64 + i], i & 2 ? 0x4c : 0, LEN);
        expected_from = (uint64_t)(raw & ~prefix) << offset;
        expected_to = (uint64_t)(prefix & ~raw) << offset;
        unsigned moves = span_moves;
        assert(!__wine_ps5_save_span((void *)address[64], 16));
        assert(span_moves - moves == (unsigned)__builtin_popcount(raw & ~prefix));
        assert(!expected_from && !expected_to && !pc5_store.pending && !write_calls);
        assert(pc5_store.disk.used == offset + live);
        uint64_t dense = ((UINT64_C(1) << offset) - 1) | ((uint64_t)prefix << offset);
        assert(pc5_batch.mask == dense);
        for (unsigned i = 0; i < offset; ++i)
            assert(!memcmp(pc5_batch.pages[i], source[8 + i], LEN));
        unsigned seen = 0;
        for (unsigned i = 0; i < 16; ++i) {
            const struct pc5_page_record *r = pc5_record(*pc5_store_find(address[64 + i]));
            if (raw & (1u << i)) {
                unsigned pos = r->first - 1 - pc5_batch.base - offset;
                assert(pos < live && !(seen & (1u << pos)));
                assert(i >= live || pos == i);
                assert(r->length == LEN && !memcmp(pc5_batch.pages[offset + pos], source[64 + i], LEN));
                seen |= 1u << pos;
            } else if (i & 2) assert(r->first && r->length && r->length < LEN);
            else assert(!r->first && !r->length);
            assert(pc5_disk_is_free(&pc5_store.disk, pc5_batch.base + offset + i) == (i >= live));
        }
        assert(seen == prefix);
        /* A second capture can immediately reuse the returned suffix. */
        if (live < 16) {
            save_rw(90);
            dense |= UINT64_C(1) << (offset + live);
            assert(pc5_batch.mask == dense && pc5_store.disk.used == offset + live + 1);
        }
        short_write = trial;
        assert(!!__wine_ps5_batch_end() == !!short_write);
        short_write = 0;
        assert(write_calls == 1 && last_write == (size_t)__builtin_popcountll(dense) * LEN);
        assert(pc5_batch.mask == (trial ? dense : 0));
        if (live < 16) load_rw(90);
        for (unsigned i = 0; i < 16; ++i) load_rw(64 + (i * 11 % 16));
        for (unsigned i = offset; i; --i) load_rw(7 + i);
        assert(!pc5_batch.mask && !pc5_batch.failed && !pc5_live_zeros && !pc5_store.ram.used);
        empty();
        for (unsigned i = 64; i < 80; ++i)
            for (unsigned j = 0; j < LEN; ++j) source[i][j] = (unsigned char)(j * 29 + i);
        ++groups;
        calls += write_calls;
    }
    printf("Mixed spans: %u layouts, %u donor moves, %u writes including short transfers\n",
           groups, span_moves - before, calls);
}

static void direct_staging(void)
{
    fresh_batch();
    memset(pc5_store.capture, 0x5a, LEN);
    save_rw(3);
    assert(pc5_batch.mask == 1 && !memcmp(pc5_batch.pages[0], source[3], LEN));
    save_rw(1); /* Packed in RAM. The second raw slot stays free. */
    assert(pc5_batch.mask == 1 && pc5_store.disk.used == 1);
    fail_spill = 4;
    assert(__wine_ps5_save_rw((void *)address[4]) == -1 && errno == EDOM);
    assert(!closed[4] && !pc5_store.pending && pc5_batch.mask == 1 && pc5_store.disk.used == 1);
    fail_spill = -1;
    save_rw(4);
    assert(pc5_batch.mask == 3 && !memcmp(pc5_batch.pages[1], source[4], LEN));
    for (unsigned i = 0; i < LEN; ++i) assert(pc5_store.capture[i] == 0x5a);
    assert(!__wine_ps5_batch_end() && write_calls == 1 && last_write == 2 * LEN);
    load_rw(4);
    load_rw(1);
    load_rw(3);
    empty();

    /* A rejected publication must leave a durable HELD copy even if
     * the staging address is immediately clobbered. Simulate an invalid
     * batch base after capture, which a real VM writer cannot race. */
    fresh_batch();
    assert(pc5_store_begin(address[3], PC5_KIND_RW));
    unsigned char *slot = pc5_batch.pages[0];
    pc5_batch.base = 0;
    assert(!__wine_ps5_spill_commit((void *)address[3], slot));
    pc5_batch.base = PC5_BATCH_PAGES;
    pc5_store_finish(address[3], slot);
    assert(pc5_store.pending && !pc5_batch.mask && !write_calls);
    assert(pc5_store.records[pc5_store.pending - 1].length == PC5_STORE_HELD);
    memset(slot, 0xcc, LEN);
    assert(!__wine_ps5_batch_end() && !write_calls);
    assert(__wine_ps5_save_rw((void *)address[4]) == -1 && !closed[4]);
    load_rw(3);
    empty();
}

static void batched_io(void)
{
    fresh_batch();
    assert(!__wine_ps5_batch_end() && !write_calls);
    fresh_batch();
    uint64_t count = private_writes;
    for (unsigned i = 3; i < 67; ++i) save_rw(i);
    assert(!write_calls);
    assert(pc5_batch.mask == UINT64_MAX);
    save_rw(67);
    assert(write_calls == 1 && last_write == 64 * LEN);
    assert(pc5_batch.mask == 1 && pc5_batch.base == 64);
    assert(!__wine_ps5_batch_end() && errno == EDOM);
    assert(write_calls == 2 && last_write == LEN && private_writes - count == 65);
    for (unsigned i = 3; i <= 67; ++i) load_rw(i);
    empty();
    /* An entirely released run is reusable in a single write. */
    write_calls = 0;
    __wine_ps5_batch_begin();
    for (unsigned i = 3; i < 35; ++i) save_rw(i);
    assert(!__wine_ps5_batch_end() && write_calls == 1 && last_write == 32 * LEN);
    for (unsigned i = 3; i < 35; ++i) load_rw(i);

    /* Remove two interior records without flushing or reading stale
     * bytes, reuse one slot, then flush the two remaining runs. */
    fresh_batch();
    for (unsigned i = 3; i < 10; ++i) save_rw(i);
    load_rw(5);
    assert(!visit(address[7], LEN, 2));
    closed[7] = 0;
    save_rw(12);
    assert(!write_calls && !__wine_ps5_batch_end() && write_calls == 2);
    for (unsigned i = 3; i < 10; ++i) if (closed[i]) load_rw(i);
    load_rw(12);
    empty();
    for (int partial = 0; partial < 2; ++partial) {
        fresh_batch();
        count = private_reads;
        for (unsigned i = 3; i < 67; ++i) save_rw(i);
        short_write = partial;
        fail_write = !partial;
        if (partial) {
            /* Failure on a full batch must not capture the next page. */
            assert(__wine_ps5_save_rw((void *)address[67]) == -1 && !closed[67]);
        }
        assert(__wine_ps5_batch_end() == -1 && write_calls == 1);
        assert(pc5_batch.failed && pc5_batch.mask == UINT64_MAX);
        short_write = fail_write = 0;
        assert(__wine_ps5_save_rw((void *)address[67]) == -1);
        assert(__wine_ps5_save_closed((void *)address[1]) == -1);
        fail_restore = 3;
        assert(__wine_ps5_load_rw((void *)address[3]) == -1);
        fail_restore = -1;
        pc5_batch.pages[0][LEN - 1] ^= 0x80;
        assert(__wine_ps5_load_rw((void *)address[3]) == -1);
        pc5_batch.pages[0][LEN - 1] ^= 0x80;
        for (unsigned i = 67; i-- > 4;) load_rw(i);
        assert(pc5_batch.failed && !pc5_store.pending && private_reads == count);
        assert(__wine_ps5_save_rw((void *)address[67]) == -1);
        load_rw(3);
        assert(!pc5_batch.failed && !pc5_batch.mask && private_reads == count);
        save_rw(35);
        assert(write_calls == 2 && last_write == LEN);
        load_rw(35);
        empty();
    }
}

static void disk_index_pressure(void)
{
    static struct pc5_disk_list disk;
    static unsigned char occupied[PC5_STORE_DISK];
    pc5_batch.active = 1;
    for (unsigned i = 0; i < PC5_STORE_DISK; ++i) {
        unsigned id = pc5_disk_take(&disk);
        assert(id == i + 1);
        occupied[i] = 1;
    }
    assert(!pc5_disk_take(&disk));
    for (unsigned round = 0; round < 5; ++round) {
        /* Cover the whole index once and rotate smaller windows across
         * upper rows on the remaining rounds to bound sanitizer time. */
        unsigned span = round ? PC5_STORE_DISK_BASE : PC5_STORE_DISK;
        for (unsigned i = 0; i < span; ++i) {
            unsigned slot = (i * 65537u + round) % PC5_STORE_DISK;
            if (slot % 3 && slot / 32 % 13) continue;
            assert(occupied[slot]);
            occupied[slot] = 0;
            pc5_disk_put(&disk, slot + 1);
        }
        while (disk.used < PC5_STORE_DISK) {
            unsigned id = pc5_disk_take(&disk);
            assert(id && id <= PC5_STORE_DISK && !occupied[id - 1]);
            occupied[id - 1] = 1;
            pc5_batch.base = id - 1;
            pc5_batch.mask = 1;
        }
        assert(!pc5_disk_take(&disk) && !disk.hint && !disk.any.root);
        assert(!disk.full.root && !disk.pair.root);
        for (unsigned i = 0; i < 5; ++i) assert(!disk.runs[i].root);
    }
    pc5_batch.active = pc5_batch.mask = pc5_batch.base = 0;
}

static void fragmented_slots(void)
{
    fresh_batch();
    for (unsigned i = 3; i < 99; ++i) save_rw(i);
    assert(!__wine_ps5_batch_end() && write_calls == 2);
    /* Interleave releases from three different 512 KiB groups. */
    for (unsigned i = 0; i < 32; ++i) {
        load_rw(35 + (i * 13 % 32));
        if (!(i & 1)) load_rw(3 + i);
        else load_rw(67 + i);
    }
    write_calls = 0;
    __wine_ps5_batch_begin();
    for (unsigned i = 99; i < 131; ++i) save_rw(i);
    assert(!__wine_ps5_batch_end() && write_calls == 1 && last_write == 32 * LEN);
    assert(pc5_store.disk.high == 96);
    for (unsigned i = 3; i < 131; ++i) if (closed[i]) load_rw(i);
    empty();
}

static void moving_batch(void)
{
    /* A partial file tail and isolated holes previously forced a split
     * at the next multiple of 32. Each old live neighbour must survive. */
    for (unsigned n = 32; n <= 64; n += 32) {
        for (unsigned first = 1; first < 32; ++first) {
            fresh_batch();
            for (unsigned i = 3; i < 35 + first; ++i) save_rw(i);
            assert(!__wine_ps5_batch_end());
            load_rw(4);
            load_rw(9);
            write_calls = 0;
            __wine_ps5_batch_begin();
            for (unsigned i = 0; i < n; ++i) {
                save_rw(70 + i);
                assert(pc5_batch.base == 32 + first);
                assert(pc5_batch.mask == (UINT64_MAX >> (63 - i)));
            }
            assert(!write_calls && !__wine_ps5_batch_end());
            assert(write_calls == 1 && last_write == n * LEN);
            for (unsigned i = 3; i < N; ++i) if (closed[i]) load_rw(i);
            empty();
        }
    }
    /* A compressed candidate gives its temporary tail slot back. */
    fresh_batch();
    for (unsigned i = 3; i < 34; ++i) save_rw(i);
    for (unsigned i = 0; i < 128; ++i) {
        save_rw(1);
        load_rw(1);
        assert(pc5_store.disk.high == 32 && pc5_store.disk.used == 31);
    }
    for (unsigned i = 34; i < 67; ++i) save_rw(i);
    assert(!__wine_ps5_batch_end() && write_calls == 1 && last_write == 64 * LEN);
    for (unsigned i = 3; i < 67; ++i) load_rw(i);
    empty();

    /* Commit the low run, short-write the high run, and verify the
     * authoritative bytes in both places, including the very last bit. */
    fresh_batch();
    for (unsigned i = 3; i < 67; ++i) save_rw(i);
    load_rw(34);
    assert(pc5_batch.mask == ~(UINT64_C(1) << 31));
    short_call = 2;
    assert(__wine_ps5_batch_end() == -1 && write_calls == 2 && last_write == 32 * LEN);
    short_call = 0;
    assert(pc5_batch.mask == (UINT64_MAX << 32) && pc5_batch.failed);
    unsigned calls = read_calls;
    for (unsigned i = 35; i < 67; ++i) load_rw(i);
    assert(!pc5_batch.failed && !pc5_batch.mask && read_calls == calls);
    for (unsigned i = 3; i < 34; ++i) load_rw(i);
    assert(read_calls > calls);
    empty();

    /* Cross 4 GiB and write the final MiB below the 32 GiB limit.
     * Check 64-bit offsets on both directions, including read-ahead. */
    const unsigned ends[] = {PC5_STORE_DISK_BASE + 32, PC5_STORE_DISK};
    for (unsigned k = 0; k < 2; ++k) {
        fresh_batch();
        pc5_store.disk.high = pc5_store.disk.used = ends[k] - 64;
        for (unsigned i = 3; i < 67; ++i) save_rw(i);
        assert(!__wine_ps5_batch_end() && write_calls == 1 && last_write == 64 * LEN);
        struct stat st;
        assert(!fstat(pc5_swap_fd, &st) && st.st_size == (off_t)ends[k] * LEN);
        assert(st.st_blocks * 512 < (off_t)16 * 1024 * 1024);
        if (k) assert(!pc5_store_begin(address[67], PC5_KIND_RW) && !pc5_store.pending);
        for (unsigned i = 3; i < 67; ++i) load_rw(i);
        assert(pc5_store.disk.used == ends[k] - 64);
        pc5_store.disk.used = 0;
        pc5_close_if_idle();
        empty();
    }
    puts("Private staging: 62 unaligned runs in 62 writes, 4 GiB crossing and 32 GiB endpoint passed");
}

static void indexed_runs(void)
{
    struct pc5_disk_index map = {0};
    unsigned per_row = 64 * 64;
    /* First and last bit of every directory row, crossing both old
     * top words, including the highest legal disk group. */
    for (unsigned row = 16; row-- > 0;) {
        pc5_disk_mark(&map, (row + 1) * per_row - 1, 1);
        pc5_disk_mark(&map, row * per_row, 1);
        assert(pc5_disk_pick(&map) == row * per_row);
    }
    assert(map.root == 65535);
    for (unsigned row = 0; row < 16; ++row) {
        assert(pc5_disk_pick(&map) == row * per_row);
        pc5_disk_mark(&map, row * per_row, 0);
        assert(pc5_disk_pick(&map) == (row + 1) * per_row - 1);
        pc5_disk_mark(&map, (row + 1) * per_row - 1, 0);
        assert(!map.top[row] && !(map.root & (UINT64_C(1) << row)));
    }
    assert(!map.root && pc5_disk_pick(&map) == PC5_STORE_DISK / 32);
    static struct pc5_disk_list slots;
    pc5_batch.active = 1;
    pc5_batch.mask = 0;
    slots.high = slots.used = 8192;
    /* Isolated group, plus three empty groups crossing index words. */
    for (unsigned i = 0; i < 32; ++i) pc5_disk_put(&slots, 1 + i);
    for (unsigned i = 0; i < 96; ++i) pc5_disk_put(&slots, 63 * 32 + 1 + i);
    assert(pc5_disk_pick(&slots.pair) == 63);
    assert(pc5_disk_take(&slots) == 63 * 32 + 1);
    assert(pc5_disk_pick(&slots.pair) == 64);
    pc5_batch.base = 63 * 32;
    for (unsigned i = 1; i < 64; ++i) {
        pc5_batch.mask = (UINT64_C(1) << i) - 1;
        assert(pc5_disk_take(&slots) == 63 * 32 + 1 + i);
    }
    assert(pc5_disk_pick(&slots.pair) == PC5_STORE_DISK / 32);
    assert(slots.high == 8192);
    pc5_batch.mask = 0;
    assert(pc5_disk_take(&slots) == 1);
    memset(&slots, 0, sizeof(slots));
    slots.high = slots.used = 32;
    pc5_disk_put(&slots, 32);
    for (unsigned i = 0; i < 128; ++i) {
        assert(pc5_disk_take(&slots) == 32 && slots.high == 32);
        pc5_disk_put(&slots, 32);
    }
    memset(&slots, 0, sizeof(slots));
    slots.high = slots.used = 4096 + 16384 + 16384 / 4;
    for (unsigned i = 1; i < 2 * (4096 + 16384 / 4); i += 2) pc5_disk_put(&slots, i);
    unsigned high = slots.high;
    assert(slots.used == 16384 && !pc5_disk_can_extend(&slots));
    assert(pc5_disk_take(&slots) == high + 1 && slots.high == high + 1);
    pc5_batch.active = 0;
    assert(pc5_disk_take(&slots) <= high && pc5_disk_can_extend(&slots));
    pc5_batch.active = 1;
    memset(&slots, 0, sizeof(slots));
    slots.high = slots.used = PC5_STORE_DISK - 1;
    for (unsigned i = 0; i < PC5_DISK_GAP_MAX; ++i) pc5_disk_put(&slots, 1 + 2 * i);
    assert(!pc5_disk_can_extend(&slots) && pc5_disk_take(&slots) == PC5_STORE_DISK);
    assert(pc5_disk_take(&slots) == 1);
    /* Above the soft budget, use an eight-page run before extension.
     * The run crosses two directory rows near the top of the store. */
    memset(&slots, 0, sizeof(slots));
    slots.high = slots.used = PC5_STORE_DISK - 64;
    for (unsigned i = 0; i < PC5_DISK_GAP_MAX; ++i) pc5_disk_put(&slots, 1 + 2 * i);
    pc5_batch.base = 15 * per_row * 32 - 4;
    for (unsigned i = 0; i < 8; ++i) pc5_disk_put(&slots, pc5_batch.base + i + 1);
    for (unsigned i = 0; i < 8; ++i) {
        pc5_batch.mask = (UINT64_C(1) << i) - 1;
        assert(pc5_disk_take(&slots) == pc5_batch.base + i + 1);
    }
    pc5_batch.mask = 0;
    assert(pc5_disk_take(&slots) == PC5_STORE_DISK - 63);
    pc5_batch.active = 0;
}

static unsigned frag_unlocks, frag_locks;
static void frag_unlock(void)
{
    assert(pc5_batch.writing && !pc5_batch.active);
    ++frag_unlocks;
}
static void frag_lock(void)
{
    assert(frag_unlocks > frag_locks);
    ++frag_locks;
}

/* Model a file with 4128 holes. The first 32 choices in ascending
 * position are 23 isolated slots and one run of nine. Remaining holes
 * are isolated. Keep live sentinels both before and between these runs. */
static void split_write_pressure(void)
{
    fresh_batch();
    save_rw(3);
    assert(!__wine_ps5_batch_end());
    struct pc5_disk_list *d = &pc5_store.disk;
    const unsigned high = 16384;
    d->high = d->used = high;
    for (unsigned i = 0; i < 23; ++i) pc5_disk_put(d, 2 + 2 * i);
    for (unsigned i = 0; i < 9; ++i) pc5_disk_put(d, 48 + i);
    for (unsigned i = 0; i < 4096; ++i) pc5_disk_put(d, 128 + 2 * i);
    assert(pwrite(pc5_swap_fd, source[77], LEN, 2 * LEN) == LEN);
    unsigned before = d->used;
    uint64_t split = pc5_batch_cost.split;
    write_calls = 0;
    __wine_ps5_batch_begin();
    fail_spill = 4;
    assert(__wine_ps5_save_rw((void *)address[4]) == -1 && !pc5_store.pending && !pc5_batch.mask);
    assert(!closed[4] && d->used == before && pc5_disk_is_free(d, high));
    fail_spill = -1;
    for (unsigned i = 4; i < 36; ++i) save_rw(i);
    assert(!__wine_ps5_batch_gpu(frag_unlock, frag_lock));
    printf("Fragmented store: pages=32 holes=%u writes=%u unlocked=%u growth=%u\n",
           high - before, write_calls, frag_unlocks, d->high - high);
    assert(write_calls == 1 && frag_unlocks == 1 && frag_locks == 1);
    assert(d->used == before + 32 && d->high == high + 32);
    assert(pc5_batch_cost.split == split && pc5_batch_cost.disk_high == d->high);
    assert(pc5_batch_cost.disk_holes == high - before);
    assert(pread(pc5_swap_fd, restored[77], LEN, 2 * LEN) == LEN);
    assert(!memcmp(restored[77], source[77], LEN));
    for (unsigned i = 4; i < 36; ++i) load_rw(i);
    assert(d->used == before);
    d->used = 1; /* Remove the synthetic live neighbours. */
    load_rw(3);
    empty();
}

static void fragmented_run_index(void)
{
    static struct pc5_disk_list slots;
    slots.high = slots.used = PC5_STORE_DISK;
    pc5_batch.active = 1;
    pc5_batch.mask = 0;
    /* At full extent even a run straddling the 64-group index boundary
     * must win over earlier isolated slots. No stale longer run bits. */
    for (unsigned i = 0; i < 45; ++i) pc5_disk_put(&slots, 1 + 2 * i);
    for (unsigned n = 2; n <= 32; n *= 2) {
        unsigned start = 64 * 32 * (n / 2) - n / 2;
        for (unsigned i = 0; i < n; ++i) pc5_disk_put(&slots, start + i + 1);
    }
    for (unsigned n = 32; n >= 2; n /= 2) {
        unsigned start = 64 * 32 * (n / 2) - n / 2;
        pc5_batch.base = start;
        for (unsigned i = 0; i < n; ++i) {
            pc5_batch.mask = (UINT64_C(1) << i) - 1;
            assert(pc5_disk_take(&slots) == start + i + 1);
        }
    }
    pc5_batch.mask = 0;
    for (unsigned i = 0; i < 45; ++i) assert(pc5_disk_take(&slots) == 1 + 2 * i);
    assert(!pc5_disk_take(&slots));
    for (unsigned i = 0; i < 5; ++i) assert(!slots.runs[i].root);

    /* Reuse an unaligned batch before extension, even above the former
     * hole threshold. Limit the high-water mark across churn. */
    memset(&slots, 0, sizeof(slots));
    slots.high = slots.used = 16397;
    for (unsigned i = 0; i < 4128; ++i) pc5_disk_put(&slots, 1 + 2 * i);
    for (unsigned pass = 0; pass < 4096; ++pass) {
        pc5_batch.base = 16397;
        for (unsigned i = 0; i < 32; ++i) {
            pc5_batch.mask = (UINT64_C(1) << i) - 1;
            assert(pc5_disk_take(&slots) == 16398 + i);
        }
        pc5_batch.mask = 0;
        for (unsigned i = 0; i < 32; ++i) pc5_disk_put(&slots, 16398 + (i * 13 % 32));
        assert(slots.high == 16429 && slots.used == 16397 - 4128);
    }
    /* A mandatory single-page exchange must consume a hole, not extend
     * the file. A later non-batched write retains its usual hint. */
    pc5_disk_put(&slots, 12001);
    fault_recycling = 1;
    assert(pc5_disk_take(&slots) == 12001);
    fault_recycling = 0;
    pc5_batch.active = 0;
    pc5_disk_put(&slots, 14001);
    assert(pc5_disk_take(&slots) == 14001);
    puts("Fragmented reuse: 131072 pages in 4096 batches, index grew by 32 slots");
}

static void scattered_churn(void)
{
    static struct pc5_disk_list slots;
    static unsigned live[16384];
    static unsigned char occupied[PC5_STORE_DISK];
    slots.high = slots.used = 16384;
    for (unsigned i = 0; i < slots.high; ++i) {
        live[i] = i + 1;
        occupied[i] = 1;
    }
    pc5_batch.active = 1;
    unsigned runs = 0;
    for (unsigned pass = 0; pass < 8192; ++pass) {
        unsigned prev = 0;
        pc5_batch.mask = 0;
        for (unsigned i = 0; i < 32; ++i) {
            unsigned index = (pass * 521 + i * 239) & 16383;
            unsigned old = live[index];
            assert(occupied[old - 1]);
            occupied[old - 1] = 0;
            pc5_disk_put(&slots, old);
        }
        for (unsigned i = 0; i < 32; ++i) {
            unsigned index = (pass * 521 + i * 239) & 16383;
            unsigned id = pc5_disk_take(&slots);
            assert(id && id <= PC5_STORE_DISK && !occupied[id - 1]);
            occupied[id - 1] = 1;
            live[index] = id;
            if (!prev || id != prev + 1) {
                ++runs;
                pc5_batch.mask = 0;
                pc5_batch.base = id - 1;
            }
            pc5_batch.mask |= UINT64_C(1) << (id - 1 - pc5_batch.base);
            prev = id;
        }
        assert(slots.used == 16384 && slots.high <= 4 * slots.used + PC5_BATCH_PAGES);
    }
    pc5_batch.mask = pc5_batch.active = 0;
    assert(runs < 32768);
    printf("Scattered churn: 262144 captures, %u runs, %u slots of growth with %u live\n",
           runs, slots.high - slots.used, slots.used);
}

static void setup_window(void)
{
    fresh_batch();
    for (unsigned i = 3; i < 35; ++i) save_rw(i);
    assert(!__wine_ps5_batch_end());
    assert(!pc5_window.valid && !pc5_window.streak);
}
static void check_reads(void)
{
    assert(private_read_calls == read_calls && private_read_bytes == read_bytes);
}
static void read_window(void)
{
    for (int direction = -1; direction <= 1; direction += 2) {
        setup_window();
        unsigned calls = read_calls;
        uint64_t bytes = read_bytes, hits = private_read_hits;
        for (unsigned i = 0; i < 32; ++i) load_rw(direction < 0 ? 34-i : 3+i);
        assert(read_calls - calls == 6 && private_read_hits - hits == 26);
        assert(read_bytes - bytes == 32 * LEN);
        check_reads();
        empty();
    }

    setup_window();
    unsigned ranges = read_ranges;
    uint64_t before = read_bytes;
    for (unsigned i = 0; i < 32; ++i) load_rw(3 + 13*i % 32);
    assert(read_ranges == ranges && read_bytes - before == 32 * LEN);
    empty();

    /* A shortened read discards the whole window and fetches only the
     * required page. A failed retry keeps the original store record. */
    setup_window();
    load_rw(3);
    load_rw(4);
    unsigned calls = read_calls;
    partial_prefetch = 1;
    load_rw(5);
    assert(read_calls == calls + 2 && !pc5_window.valid);
    partial_prefetch = 0;
    load_rw(6);
    load_rw(7);
    calls = read_calls;
    deny_read = 1;
    assert(__wine_ps5_load_rw((void *)address[8]) == -1 && closed[8]);
    assert(read_calls == calls + 2 && !pc5_window.valid);
    deny_read = 0;
    for (unsigned i = 8; i < 35; ++i) load_rw(i);
    check_reads();
    empty();

    /* Discard a prefetched record and reuse the exact same physical
     * slot with new contents, both through a batch and a direct write. */
    for (unsigned batch = 0; batch <= 1; ++batch) {
        setup_window();
        load_rw(3);
        load_rw(4);
        load_rw(5);
        assert(pc5_window.valid & 2);
        if (batch) for (unsigned i = 37; i < 40; ++i) save_rw(i);
        assert(!__wine_ps5_drop_rw((void *)address[6]));
        closed[6] = 0;
        assert(!(pc5_window.valid & 2));
        if (batch) {
            /* Fill the preceding holes, then simulate a full extent.
             * The batch must be able to use the sole remaining hole. */
            pc5_store.disk.high = PC5_STORE_DISK;
            __wine_ps5_batch_begin();
        }
        save_rw(36);
        if (batch) assert(!__wine_ps5_batch_end());
        uint32_t *link = pc5_store_find(address[36]);
        assert(link && *link && pc5_store.records[*link-1].first == 4);
        load_rw(36);
        if (batch) for (unsigned i = 37; i < 40; ++i) load_rw(i);
        for (unsigned i = 7; i < 35; ++i) load_rw(i);
        empty();
    }

    /* Even a corrupted speculative page cannot escape checksum validation.
     * Subsequent access rereads the slot, never the corrupted copy. */
    setup_window();
    load_rw(3);
    load_rw(4);
    load_rw(5);
    pc5_read_pages[1][LEN-1] ^= 0xa5;
    calls = read_calls;
    assert(__wine_ps5_load_rw((void *)address[6]) == -1 && closed[6]);
    assert(read_calls == calls);
    load_rw(6);
    assert(read_calls == calls + 1);
    for (unsigned i = 7; i < 35; ++i) load_rw(i);
    check_reads();
    empty();
    puts("Private read window: 32 pages in 6 preads in both directions, 32 random reads without extra bytes");
}

/* Model a second VM owner while the first owner is between unlock and
 * relock. The file and both kinds of write still use the host filesystem. */
static struct {
    unsigned pages, cancel, mode, stage, closes, writes;
    int fd;
    uint64_t mask, live;
} gpu;

static void gpu_pinned(void)
{
    assert(!pc5_batch.active && !pc5_batch.failed);
    assert(pc5_batch.writing == gpu.mask && pc5_batch.mask == gpu.live);
    assert(pc5_swap_fd == gpu.fd && fcntl(gpu.fd, F_GETFD) >= 0 && closes == gpu.closes);
    assert(pc5_batch.base == 1);
    for (unsigned i = 0; i < gpu.pages; ++i) {
        assert(!pc5_disk_is_free(&pc5_store.disk, i + 1));
        assert(!memcmp(pc5_batch.pages[i], source[4 + i], LEN));
    }
}

static void gpu_unlock(void)
{
    assert(!gpu.stage && write_calls == gpu.writes);
    gpu.stage = 1;
    gpu_pinned();
    load_rw(3); /* The old page is on disk, below the staged interval. */
    unsigned calls = read_calls;
    load_rw(4);
    assert(read_calls == calls); /* A staged page is immediately readable. */
    gpu.live &= ~UINT64_C(1);
    for (unsigned i = 1; i < gpu.pages; ++i) {
        if (!gpu.cancel && i != gpu.pages - 1) continue;
        assert(!__wine_ps5_drop_rw((void *)address[4 + i]));
        closed[4 + i] = 0;
        gpu.live &= ~(UINT64_C(1) << i);
    }
    assert(pc5_store.disk.used == gpu.pages);
    if (gpu.cancel) assert(!pc5_store_active());
    gpu_pinned();

    /* Reuse the VA of the retired leading page, and force allocation
     * of a second slot while every original staging slot stays pinned.
     * The nested fault must not flush or overwrite the staging bank. */
    fault_recycling = 1;
    __wine_ps5_batch_begin();
    assert(!pc5_batch.active);
    source[4][79] ^= 0xab;
    save_rw(4);
    save_rw(100);
    assert(!__wine_ps5_batch_end() && write_calls == gpu.writes + 2);
    assert(pc5_store.records[*pc5_store_find(address[4]) - 1].first == 1);
    assert(pc5_store.records[*pc5_store_find(address[100]) - 1].first == gpu.pages + 2);
    load_rw(100);
    load_rw(4);
    source[4][79] ^= 0xab;
    fault_recycling = 0;
    assert(pc5_store.disk.used == gpu.pages);
    gpu_pinned();
    short_write = gpu.mode == 1;
    fail_write = gpu.mode == 2;
    errno = EAGAIN;
}

static void gpu_lock(void)
{
    assert(gpu.stage == 1 && write_calls == gpu.writes + 3 && last_write == gpu.pages * LEN);
    gpu.stage = 2;
    short_write = fail_write = 0;
    gpu_pinned();
    /* Simulate a speculative read completing while the write was in
     * progress. Its stale bytes must be invalidated on both outcomes. */
    pc5_window.base = 2;
    pc5_window.valid = 1;
    memset(pc5_read_pages[0], 0x93, LEN);
    errno = EBUSY;
}

static void gpu_writeback(unsigned pages, unsigned cancel, unsigned mode)
{
    fresh_batch();
    save_rw(3);
    /* A first write has no live fd to pin and must stay synchronous. */
    assert(!__wine_ps5_batch_gpu(gpu_unlock, gpu_lock));
    assert(pc5_swap_fd >= 0 && write_calls == 1 && !pc5_batch.writing);
    memset(&gpu, 0, sizeof(gpu));
    gpu.fd = pc5_swap_fd;
    gpu.pages = pages;
    gpu.cancel = cancel;
    gpu.mode = mode;
    gpu.mask = gpu.live = UINT64_MAX >> (64 - pages);
    gpu.closes = closes;
    gpu.writes = write_calls;
    uint64_t runs = pc5_unlocked_runs, output = pc5_unlocked_pages, retired = pc5_unlocked_reused;
    uint64_t calls = private_write_calls, errors = private_write_time.bad, bytes = private_write_bytes;
    memset(&pc5_batch_cost, 0, sizeof(pc5_batch_cost));
    __wine_ps5_batch_begin();
    for (unsigned i = 0; i < pages; ++i) save_rw(4 + i);
    assert(pc5_batch.active && !pc5_batch.writing && pc5_batch.mask == gpu.mask);
    errno = EDOM;
    assert(__wine_ps5_batch_gpu(gpu_unlock, gpu_lock) == (mode ? -1 : 0));
    assert(errno == EDOM && gpu.stage == 2 && !pc5_batch.writing && !pc5_batch.active);
    assert(!pc5_window.valid && !pc5_store.pending);
    assert(pc5_batch.mask == (mode ? gpu.live : 0) && pc5_batch.failed == (mode && !cancel));
    assert(pc5_unlocked_runs == runs + 1 && pc5_unlocked_pages == output + pages);
    assert(pc5_unlocked_reused == retired + (cancel ? pages : 2));
    assert(private_write_calls == calls + 3 && private_write_time.bad == errors + !!mode);
    assert(private_write_bytes == bytes + 2 * LEN + (mode == 2 ? 0 : mode == 1 ? LEN + 97 : pages * LEN));
    assert(pc5_batch_cost.count == 1 && pc5_batch_cost.max_calls == 1 && pc5_batch_cost.max_pages == pages);
    assert(pc5_store.disk.used == (cancel ? 0 : pages - 2));
    for (unsigned i = 0; i < pages; ++i)
        assert(pc5_disk_is_free(&pc5_store.disk, 1 + i) == (cancel || !i || i == pages - 1));
    if (!cancel) {
        assert(pc5_swap_fd == gpu.fd && closes == gpu.closes);
        unsigned before = read_calls;
        if (mode) {
            /* Even a fully written prefix of a short run remains staged. */
            pc5_batch.pages[1][LEN - 1] ^= 1;
            assert(__wine_ps5_load_rw((void *)address[5]) == -1 && closed[5]);
            pc5_batch.pages[1][LEN - 1] ^= 1;
            assert(__wine_ps5_save_rw((void *)address[101]) == -1 && !closed[101]);
        }
        for (unsigned i = 1; i + 1 < pages; ++i) load_rw(4 + i);
        assert(mode ? read_calls == before : read_calls > before);
    }
    assert(closes == gpu.closes + 1 && !pc5_batch.failed && !pc5_batch.mask);
    empty();
    /* Do not reset the index. Reuse the retired positions with different
     * payloads, then check every record against the newly written bytes. */
    unsigned high = pc5_store.disk.high;
    for (unsigned i = 0; i < high; ++i) save_rw(80 + i);
    assert(pc5_store.disk.high == high && pc5_store.disk.used == high);
    for (unsigned i = 0; i < high; ++i) load_rw(80 + i);
    empty();
}

static pthread_mutex_t owner = PTHREAD_MUTEX_INITIALIZER;
static void unlock_owner(void) { assert(!pthread_mutex_unlock(&owner)); }
static void lock_owner(void) { assert(!pthread_mutex_lock(&owner)); }
static void *read_during_write(void *unused)
{
    (void)unused;
    handoff();
    lock_owner();
    assert(pc5_batch.writing == 65535 && pc5_batch.mask == 65535);
    load_rw(6);
    assert(pc5_batch.mask == 65531 && !pc5_disk_is_free(&pc5_store.disk, 3));
    /* The fault writer cannot borrow the active bank. Its short write
     * must survive as HELD even after the original owner completes. */
    fault_recycling = 1;
    __wine_ps5_batch_begin();
    short_write = 1;
    save_rw(6);
    short_write = 0;
    assert(!__wine_ps5_batch_end() && pc5_store.pending);
    assert(pc5_store.records[pc5_store.pending - 1].length == PC5_STORE_HELD);
    fault_recycling = 0;
    unlock_owner();
    handoff();
    return NULL;
}
static void threaded_writeback(void)
{
    pthread_t reader;
    fresh_batch();
    save_rw(3);
    assert(!__wine_ps5_batch_end());
    assert(!pthread_barrier_init(&writer_join, NULL, 2));
    lock_owner();
    __wine_ps5_batch_begin();
    for (unsigned i = 4; i < 20; ++i) save_rw(i);
    interleave_io = 1;
    assert(!pthread_create(&reader, NULL, read_during_write, NULL));
    assert(!__wine_ps5_batch_gpu(unlock_owner, lock_owner));
    interleave_io = 0;
    assert(pc5_store.pending && !pc5_batch.writing && !pc5_batch.mask);
    assert(pc5_disk_is_free(&pc5_store.disk, 3));
    assert(__wine_ps5_save_rw((void *)address[24]) == -1 && !closed[24]);
    load_rw(6);
    assert(!pc5_store.pending);
    for (unsigned i = 3; i < 20; ++i) if (i != 6) load_rw(i);
    unlock_owner();
    assert(!pthread_join(reader, NULL));
    assert(!pthread_barrier_destroy(&writer_join));
    empty();
    puts("GPU writeback: concurrent read, address reuse and separate HELD write passed");
}

static void gpu_fallback(void)
{
    uint64_t runs = pc5_unlocked_runs;
    fresh_batch();
    save_rw(3);
    assert(!__wine_ps5_batch_end());
    for (unsigned scenario = 0; scenario < 3; ++scenario) {
        fault_recycling = scenario == 1;
        __wine_ps5_batch_begin();
        save_rw(4);
        save_rw(5);
        save_rw(6);
        if (scenario != 1) load_rw(scenario == 0 ? 5 : 4);
        /* Discontinuous mask, mandatory fault, or missing leading bit. */
        assert(!__wine_ps5_batch_gpu(gpu_unlock, gpu_lock));
        assert(pc5_unlocked_runs == runs && !pc5_batch.writing && !pc5_batch.mask);
        fault_recycling = 0;
        for (unsigned i = 4; i <= 6; ++i) if (closed[i]) load_rw(i);
    }
    load_rw(3);
    empty();
    puts("GPU writeback: pinned runs, nested faults, cancellation, retry, short and failed writes passed");
}

static void report_at(uint64_t us, unsigned expected)
{
    tick = 0;
    tick_count = 1;
    ticks[0] = us;
    errno = EDOM;
    pc5_swap_report();
    assert(errno == EDOM && reports == expected);
    tick_count = 0;
}

static void batch_cost(void)
{
    memset(&pc5_batch_cost, 0, sizeof(pc5_batch_cost));
    /* Two pwrite intervals in one deliberately slow batch, 72 ms out
     * of 84 ms. Include the intermediate flush before the last page. */
    const uint64_t slow[] = {1000, 3000, 73000, 80000, 82000, 85000};
    memcpy(ticks, slow, sizeof(slow));
    tick_count = 6;
    tick = 0;
    fresh_batch();
    assert(errno == EDOM);
    for (unsigned i = 3; i <= 67; ++i) save_rw(i);
    assert(!__wine_ps5_batch_end() && errno == EDOM && tick == tick_count);
    tick_count = 0;
    for (unsigned i = 3; i <= 67; ++i) load_rw(i);
    assert(pc5_batch_cost.count == 1 && pc5_batch_cost.max_ns == 84000000);
    assert(pc5_batch_cost.max_write_ns == 72000000 && pc5_batch_cost.max_calls == 2);
    assert(pc5_batch_cost.max_pages == 65);
    report_at(0, 0);
    ++private_io_seq;
    report_at(1000000, 0);
    assert(!tick);
    ++private_io_seq;
    report_at(1000000, 1);
    assert(strstr(summary, " batch_count=1 batch_us=84000 batch_pwrite_us=72000"));
    report_at(6000000, 1);
    assert(!tick); /* No change, no clock request. */

    /* A compressed page still costs CPU time but generates no I/O. */
    ticks[0] = 2050000;
    ticks[1] = 2052000;
    tick = 0;
    tick_count = 2;
    fresh_batch();
    save_rw(1);
    assert(!__wine_ps5_batch_end() && !write_calls && tick == tick_count);
    tick_count = 0;
    load_rw(1);
    report_at(5999999, 1);
    report_at(6000000, 2);
    assert(strstr(summary, " batch_count=2 batch_us=86000 batch_pwrite_us=72000"));
    assert(strstr(summary, " batch_max_us=84000 batch_max_write_us=72000 batch_max_pages=65 batch_max_calls=2"));
    assert(strstr(summary, " batch_last_us=2000 batch_last_write_us=0 unlocked_runs="));
    assert(strstr(summary, " unlocked_pages=") && strstr(summary, " unlocked_retired="));
    assert(strstr(summary, " batch_split=1 disk_high=1 disk_holes=1 spans=0 span_pages=0 span_declined=0\n"));

    /* Required faults retain the existing timestamps of the write
     * itself, with no new per-page or batch clocks. */
    fault_recycling = 1;
    ticks[0] = 7050000;
    ticks[1] = 7052000;
    tick = 0;
    tick_count = 2;
    fresh_batch();
    save_rw(3);
    assert(!__wine_ps5_batch_end() && write_calls == 1 && tick == tick_count);
    assert(pc5_batch_cost.count == 2);
    tick_count = 0;
    fault_recycling = 0;
    load_rw(3);
    empty();
    report_at(11000000, 3);
    assert(strstr(summary, " batch_count=2 "));
}

int main(void)
{
    report_at(1, 0);
    assert(!tick);
    char directory[] = "/tmp/pc5-store-XXXXXX";
    assert(mkdtemp(directory));
    int n = snprintf(name, sizeof(name), "%s/pages", directory);
    assert(n > 0 && (size_t)n < sizeof(name));
    for (unsigned i = 0; i < N; ++i) {
        address[i] = UINT64_C(0x230000000) + i * LEN + (i >= 6 ? UINT64_C(0x140000000) : 0);
        if (i >= 3) for (unsigned j = 0; j < LEN; ++j) source[i][j] = (unsigned char)(j * 29 + i);
    }
    ranges();
    raw_io();
    failed_write();
    large_range();
    assert(private_errors && private_saves == private_restores + 1 && unlinks + 1 == closes);
    read_write();
    direct_staging();
    batched_io();
    disk_index_pressure();
    fragmented_slots();
    indexed_runs();
    split_write_pressure();
    fragmented_run_index();
    scattered_churn();
    moving_batch();
    read_window();
    for (unsigned mode = 0; mode < 3; ++mode)
        for (unsigned cancel = 0; cancel < 2; ++cancel) {
            gpu_writeback(64, cancel, mode);
            gpu_writeback(17, cancel, mode);
        }
    gpu_fallback();
    threaded_writeback();
    assert(private_read_calls && private_write_calls && private_read_bytes && private_write_bytes);
    assert(private_read_time.bad && private_write_time.bad && !(private_io_seq & 1));
    assert(private_read_time.ns >= private_read_time.max_ns);
    assert(private_write_time.ns >= private_write_time.max_ns);
    uint64_t calls = private_write_calls, bytes = private_write_bytes;
    uint64_t ns = private_write_time.ns, errors = private_write_time.bad, clocks = private_clock_bad;
    pc5_io_complete(&private_write_time, 100, 300, 16, 16);
    pc5_io_complete(&private_write_time, 300, 200, 8, 16);
    pc5_io_complete(&private_write_time, 0, 400, -1, 16);
    assert(private_write_calls == calls + 3 && private_write_bytes == bytes + 24);
    assert(private_write_time.bad == errors + 2 && private_clock_bad == clocks + 2);
    assert(private_write_time.ns == ns + 200 && private_write_time.max_ns >= 200 && !(private_io_seq & 1));
    batch_cost();
    grouped_staging();
    compact_staging();
    assert(staged > 256 && !duplicate_copies);
    printf("Private staging: %u direct captures, no redundant page copy\n", staged);
    assert(!rmdir(directory));
    puts("Wine private store: real unlinked I/O, CRC, short reads/writes, range retry and reuse passed");
    return 0;
}
