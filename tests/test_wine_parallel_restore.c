/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise the real private store with an unlinked host file. Delay the
 * read itself so a serialized VM, a second read, or early reuse is visible. */
#define _GNU_SOURCE
#define PC5_TEST_PARALLEL_READ 1
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "pw_page_codec.h"

enum { LEN = PC5_CODEC_BYTES, READERS = 16, PAGES = READERS * 2, WAVES = 6 };
enum { NORMAL, DELAY, SHORT_READ, BAD_CRC, FAILED_READ, SHORT_RANGE, HOLD_RANGE };
static unsigned char data[PAGES][LEN];
static unsigned commits;
static const void *first_source, *last_source;
static int fault_recycling, oom;
static char path[64];
static pthread_mutex_t vm, gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static struct {
    unsigned started, calls, active, peak, hold, ranges, copied;
    size_t requested;
    int mode;
} io;

static void *va(unsigned i) { return (void *)(UINT64_C(0x240000000) + i * LEN); }
static unsigned index_of(void *addr)
{
    unsigned i = ((uintptr_t)addr - (uintptr_t)va(0)) / LEN;
    assert(i < PAGES && addr == va(i));
    return i;
}

int __real_open(const char *name, int flags, ...)
{
    (void)name;
    assert(flags & O_EXCL);
    strcpy(path, "/tmp/pc5-parallel-restore-XXXXXX");
    return mkstemp(path);
}
int __real_close(int fd) { return close(fd); }
int __real_unlink(const char *name) { (void)name; return unlink(path); }
int __wine_ps5_spill_commit(void *addr, void *dst)
{
    memcpy(dst, data[index_of(addr)], LEN);
    return 0;
}
int __wine_ps5_restore_commit(void *addr, const void *buf, size_t n)
{
    assert(n == LEN && !memcmp(buf, data[index_of(addr)], LEN));
    if (!commits) first_source = buf;
    last_source = buf;
    ++commits;
    return oom ? -ENOMEM : 0;
}
int __wine_ps5_closed_spill(void *addr, void *dst) { return __wine_ps5_spill_commit(addr, dst); }
int __wine_ps5_closed_restore(void *addr, const void *buf) { return __wine_ps5_restore_commit(addr, buf, LEN); }

static ssize_t controlled_read(int fd, void *dst, size_t bytes, off_t offset)
{
    assert(bytes && bytes <= 8 * LEN && !(bytes % LEN) && offset >= 0 && !(offset % LEN));
    assert(!pthread_mutex_lock(&gate));
    unsigned call = ++io.calls;
    int mode = io.mode;
    io.ranges += bytes > LEN;
    io.requested += bytes;
    if (++io.active > io.peak) io.peak = io.active;
    assert(!pthread_cond_broadcast(&changed));
    while (call <= io.hold) assert(!pthread_cond_wait(&changed, &gate));
    assert(!pthread_mutex_unlock(&gate));

    if (mode == DELAY) usleep(3000);
    size_t wanted = bytes - (mode == SHORT_READ || (mode == SHORT_RANGE && bytes > LEN));
    ssize_t got = pread(fd, dst, wanted, offset);
    assert(got == (ssize_t)wanted);
    if (mode == BAD_CRC) ((unsigned char *)dst)[LEN - 1] ^= 0x80;
    assert(!pthread_mutex_lock(&gate));
    if (mode == HOLD_RANGE && bytes > LEN) {
        io.copied = 1;
        assert(!pthread_cond_broadcast(&changed));
        while (io.mode == HOLD_RANGE) assert(!pthread_cond_wait(&changed, &gate));
    }
    --io.active;
    assert(!pthread_mutex_unlock(&gate));
    if (mode == FAILED_READ) { errno = EIO; return -1; }
    return got;
}

#define pread controlled_read
#include "pw_wine_private_store.h"
#undef pread

static void reset_io(int mode, unsigned hold)
{
    assert(!io.active && !pc5_store_active() && !pc5_store.disk.used && pc5_swap_fd < 0);
    memset(&io, 0, sizeof(io));
    io.mode = mode;
    io.hold = hold;
    commits = 0;
}

static void wait_for_reads(unsigned started, unsigned calls)
{
    struct timespec until;
    assert(!clock_gettime(CLOCK_REALTIME, &until));
    until.tv_sec += 5;
    assert(!pthread_mutex_lock(&gate));
    while (io.started < started || io.calls < calls || (io.mode == HOLD_RANGE && !io.copied))
        assert(!pthread_cond_timedwait(&changed, &gate, &until));
    assert(!pthread_mutex_unlock(&gate));
}

static void release_reads(void)
{
    assert(!pthread_mutex_lock(&gate));
    io.hold = 0;
    io.mode = NORMAL;
    assert(!pthread_cond_broadcast(&changed));
    assert(!pthread_mutex_unlock(&gate));
}

static unsigned slot_of(unsigned i)
{
    uint32_t *link = pc5_store_find((uintptr_t)va(i));
    assert(link && *link && pc5_record(*link)->length == LEN);
    return pc5_record(*link)->first - 1;
}

struct fault {
    unsigned page;
    int rc;
};

static int restore(unsigned i)
{
    int rc = __wine_ps5_fault_read(va(i), &vm);
    if (rc) return rc;
    __wine_ps5_fault_scope(va(i));
    if (oom) {
        assert(__wine_ps5_load_rw(va(i)) == -ENOMEM);
        assert(__wine_ps5_load_rw(va(i)) == -ENOMEM);
        oom = 0;
    }
    rc = __wine_ps5_load_rw(va(i));
    __wine_ps5_fault_scope(NULL);
    return rc;
}

static void *worker(void *arg)
{
    struct fault *fault = arg;
    assert(!pthread_mutex_lock(&vm));
    assert(!pthread_mutex_lock(&gate));
    ++io.started;
    assert(!pthread_cond_broadcast(&changed));
    assert(!pthread_mutex_unlock(&gate));
    fault->rc = restore(fault->page);
    assert(!pthread_mutex_unlock(&vm));
    return NULL;
}

/* Keep nonadjacent raw slots so that neither test path benefits from
 * the existing sequential window. All writers finish before timing. */
static unsigned prepare(struct fault *faults)
{
    unsigned n = 0, extra = PAGES;
    for (unsigned i = 0; i < PAGES; ++i) assert(!__wine_ps5_save_rw(va(i)));
    for (unsigned i = 0; i < PAGES; ++i) {
        if (slot_of(i) & 1) {
            assert(!__wine_ps5_drop_rw(va(i)));
            extra = i;
        } else {
            assert(n < READERS);
            faults[n++] = (struct fault){i, -1};
        }
    }
    assert(n == READERS && extra < PAGES);
    return extra;
}

static void independent_reads(void)
{
    struct fault faults[READERS];
    pthread_t threads[READERS];
    uint64_t issued = pc5_reads.issued, busy = pc5_reads.busy, calls = private_read_calls;
    reset_io(NORMAL, READERS);
    unsigned extra = prepare(faults);
    for (unsigned i = 0; i < READERS; ++i)
        assert(!pthread_create(&threads[i], NULL, worker, &faults[i]));
    wait_for_reads(READERS, READERS);
    assert(!pthread_mutex_lock(&vm));
    assert(!commits && pc5_store_active() == READERS);
    /* With every lane occupied, another fault must still be serviceable
     * before any blocked reader returns. */
    assert(!__wine_ps5_save_rw(va(extra)));
    assert(!restore(extra) && commits == 1);
    assert(!pthread_mutex_unlock(&vm));
    release_reads();
    for (unsigned i = 0; i < READERS; ++i)
        assert(!pthread_join(threads[i], NULL) && !faults[i].rc);
    assert(io.peak == READERS + 1 && io.calls == READERS + 1 && commits == READERS + 1);
    assert(pc5_reads.peak == READERS && pc5_reads.issued == issued + READERS && pc5_reads.busy == busy + 1);
    assert(private_read_calls == calls + io.calls);
}

static void same_address(void)
{
    struct fault faults[2] = {{0, -1}, {0, -1}};
    pthread_t threads[2];
    uint64_t joined = pc5_reads.joined, stale = pc5_reads.stale;
    reset_io(NORMAL, 1);
    assert(!__wine_ps5_save_rw(va(0)));
    for (unsigned i = 0; i < 2; ++i) {
        assert(!pthread_create(&threads[i], NULL, worker, &faults[i]));
        wait_for_reads(i + 1, 1);
    }
    /* The second reader has now entered and relinquished the VM. */
    assert(!pthread_mutex_lock(&vm));
    assert(!pthread_mutex_lock(&gate));
    assert(!commits && io.calls == 1);
    assert(!pthread_mutex_unlock(&gate));
    assert(!pthread_mutex_unlock(&vm));
    release_reads();
    for (unsigned i = 0; i < 2; ++i) assert(!pthread_join(threads[i], NULL));
    assert((!faults[0].rc && faults[1].rc == -EAGAIN) || (!faults[1].rc && faults[0].rc == -EAGAIN));
    assert(io.calls == 1 && commits == 1);
    assert((uintptr_t)first_source - (uintptr_t)pc5_read_buffer < sizeof(pc5_read_buffer));
    assert(!pc5_handoff && !pc5_lane_active && !pc5_read_retired);
    assert(pc5_reads.joined == joined + 1 && pc5_reads.stale == stale + 1);
}

enum { DISCARD, REPLACE, HOST_RESTORE };

static void replaced_address(int action)
{
    struct fault fault = {0, -1};
    pthread_t thread;
    reset_io(NORMAL, 1);
    assert(!__wine_ps5_save_rw(va(0)));
    int fd = pc5_swap_fd;
    unsigned slot = slot_of(0);
    assert(!pthread_create(&thread, NULL, worker, &fault));
    wait_for_reads(1, 1);
    assert(!pthread_mutex_lock(&vm));
    /* A caller already inside the VM can restore through the ordinary
     * synchronous path while the faulting thread still owns a read. */
    if (action == HOST_RESTORE) assert(!__wine_ps5_load_rw(va(0)) && commits == 1);
    else assert(!__wine_ps5_drop_rw(va(0)));
    assert(!pc5_store_active() && pc5_store.disk.used == 1 && !pc5_disk_is_free(&pc5_store.disk, slot));
    assert(pc5_swap_fd == fd && fcntl(fd, F_GETFD) >= 0);
    if (action == REPLACE) {
        data[0][37] ^= 0xa9;
        assert(!__wine_ps5_save_rw(va(0)) && slot_of(0) != slot);
    }
    assert(!pthread_mutex_unlock(&vm));
    release_reads();
    assert(!pthread_join(thread, NULL) && fault.rc == -EAGAIN);
    assert(commits == (action == HOST_RESTORE));
    if (action == REPLACE) {
        assert(pc5_store.disk.used == 1 && pc5_disk_is_free(&pc5_store.disk, slot));
        assert(!pthread_mutex_lock(&vm));
        assert(!restore(0) && commits == 1);
        assert(!pthread_mutex_unlock(&vm));
    }
    assert(pc5_swap_fd < 0 && !pc5_store.disk.used);
}

static void failures(void)
{
    for (int mode = SHORT_READ; mode <= FAILED_READ; ++mode) {
        reset_io(mode, 0);
        assert(!pthread_mutex_lock(&vm));
        assert(!__wine_ps5_save_rw(va(0)));
        assert(__wine_ps5_fault_read(va(0), &vm) == -EIO);
        assert(!commits && io.calls == 1 && pc5_store_active() == 1);
        io.mode = NORMAL;
        oom = 1;
        assert(!restore(0) && commits == 3 && io.calls == 2);
        assert((uintptr_t)first_source - (uintptr_t)pc5_read_buffer < sizeof(pc5_read_buffer));
        assert(last_source == pc5_store.decoded && !pc5_handoff);
        assert(!pthread_mutex_unlock(&vm));
    }
}

static void shutdown_reader(void)
{
    pthread_t thread;
    struct fault fault = {0, -1};
    reset_io(NORMAL, 1);
    assert(!__wine_ps5_save_rw(va(0)));
    assert(!pthread_create(&thread, NULL, worker, &fault));
    wait_for_reads(1, 1);
    assert(!pthread_mutex_lock(&vm));
    pc5_lane_stop = 1;
    assert(pc5_lane_active == 1 && pc5_store_active() == 1 && !pc5_handoff);
    assert(!pthread_mutex_unlock(&vm));
    release_reads();
    assert(!pthread_join(thread, NULL) && fault.rc == -EAGAIN);
    assert(!commits && !pc5_lane_active && pc5_store_active() == 1 && !pc5_handoff);
    assert(!pthread_mutex_lock(&vm));
    uint64_t issued = pc5_reads.issued;
    assert(!restore(0) && pc5_reads.issued == issued && commits == 1);
    assert(!pthread_mutex_unlock(&vm));
}

static void start_stream(int mode)
{
    reset_io(mode, 0);
    assert(!pthread_mutex_lock(&vm));
    memset(&pc5_store.disk, 0, sizeof(pc5_store.disk));
    for (unsigned i = 0; i < 8; ++i) {
        assert(!__wine_ps5_save_rw(va(i)));
        assert(slot_of(i) == i);
    }
}

static void sequential_reads(int reverse, int mode)
{
    start_stream(mode);
    uint64_t hits = private_read_hits;
    for (unsigned i = 0; i < 8; ++i) {
        assert(!restore(reverse ? 7 - i : i));
        if (i == 2) {
            assert(io.ranges == 1);
            if (mode == SHORT_RANGE) {
                assert(io.calls == 4 && !pc5_window.valid);
                io.mode = NORMAL;
            } else assert(io.calls == 3 && io.requested == 8 * LEN);
        }
    }
    if (mode == NORMAL) assert(io.calls == 3 && private_read_hits == hits + 5);
    assert(commits == 8 && !pc5_window.valid);
    assert(!pthread_mutex_unlock(&vm));
}

static void replace_neighbor(void)
{
    struct fault fault = {2, -1};
    pthread_t thread;
    uint64_t prefetched = pc5_reads.prefetched;
    start_stream(HOLD_RANGE);
    assert(!restore(0) && !restore(1));
    assert(!pthread_mutex_unlock(&vm));
    assert(!pthread_create(&thread, NULL, worker, &fault));
    wait_for_reads(1, 3);
    /* The range already contains old bytes for both neighbors. Drop one
     * and overwrite the other at the same file offset before publication. */
    assert(!pthread_mutex_lock(&vm));
    assert(!__wine_ps5_drop_rw(va(4)));
    assert(!__wine_ps5_drop_rw(va(3)));
    data[3][11] ^= 0x41;
    assert(!__wine_ps5_save_rw(va(3)) && slot_of(3) == 3);
    assert(!pthread_mutex_unlock(&vm));
    release_reads();
    assert(!pthread_join(thread, NULL) && !fault.rc);
    assert(!pthread_mutex_lock(&vm));
    assert(pc5_window.base == 2 && pc5_window.valid == 0x38);
    assert(pc5_reads.prefetched == prefetched + 3);
    assert(!restore(3) && io.calls == 4);
    for (unsigned i = 5; i < 8; ++i) assert(!restore(i));
    assert(io.calls == 4 && commits == 7);
    assert(!pthread_mutex_unlock(&vm));
}

/* Two streams with opposite scheduling can each be sequential without
 * producing a single adjacent pair in the global history. Neither
 * stream is allowed to fetch the other's current or already used data. */
static void alternating(int reverse, int stale)
{
    uint64_t groups = pc5_reads.interleaved, hits = pc5_reads.second_hits;
    uint64_t borrowed = private_read_hits;
    start_stream(NORMAL);
    for (unsigned i = 8; i < 16; ++i)
        assert(!__wine_ps5_save_rw(va(i)) && slot_of(i) == i);
    for (unsigned i = 0; i < 8; ++i) {
        unsigned page = reverse ? 7 - i : i;
        assert(!restore(page));
        assert(!restore(page + 8));
        if (i == 3 && stale) {
            /* Evict one page from the second bank and replace its bytes.
             * Its previous loan must not survive the slot reuse. */
            unsigned n = reverse ? 3 : 4;
            assert(pc5_read_bit(n, pc5_second.base, pc5_second.valid));
            assert(!__wine_ps5_drop_rw(va(n)));
            assert(!pc5_read_bit(n, pc5_second.base, pc5_second.valid));
            data[n][19] ^= 0x10;
            assert(!__wine_ps5_save_rw(va(n)));
        }
    }
    assert(commits == 16 && !pc5_window.valid && !pc5_second.valid);
    assert(pc5_reads.interleaved >= groups + 4 && pc5_reads.second_hits > hits);
    if (!stale) {
        assert(io.calls == 6 && io.requested == 16 * LEN);
        assert(private_read_hits == borrowed + 10);
    }
    assert(!pthread_mutex_unlock(&vm));
}

/* Physically adjacent pages can still be demanded in a random order.
 * One unrelated near match must not trigger long speculative reads. */
static void shuffled_restore(void)
{
    static const unsigned order[] = {1, 14, 5, 11, 2, 6, 12, 8, 3, 15, 9, 0, 4, 10, 7, 13};
    start_stream(NORMAL);
    for (unsigned i = 8; i < 16; ++i)
        assert(!__wine_ps5_save_rw(va(i)) && slot_of(i) == i);
    for (unsigned i = 0; i < 16; ++i) assert(!restore(order[i]));
    assert(commits == 16 && io.calls <= 16 && io.requested == 16 * LEN);
    assert(!pthread_mutex_unlock(&vm));
}

/* The backing file and graph are real. Only the visit order changes.
 * Interleaving more streams than available windows must not turn every
 * fault into another re-read of all its neighbors. */
static void stream_pressure(unsigned streams, unsigned reverse)
{
    start_stream(NORMAL);
    unsigned n=streams*8;
    for (unsigned i=8;i<n;i++)
        assert(!__wine_ps5_save_rw(va(i)) && slot_of(i)==i);
    for (unsigned j=0;j<8;j++) {
        for (unsigned i=0;i<streams;i++) {
            unsigned at=i*8+(reverse ? 7-j : j);
            assert(!restore(at));
        }
    }
    printf("%u streams %s: %u pages in %u preads, %zu pages transferred\n",streams,
           reverse ? "reverse" : "forward",n,io.calls,io.requested/LEN);
    assert(io.calls<=n-10 && io.requested==n*LEN);
    assert(commits==n && !pc5_window.valid && !pc5_second.valid);
    assert(!pthread_mutex_unlock(&vm));
}

/* SSD runs of three slots that came from disjoint VAs. There are no
 * adjacent virtual addresses in the order the faults arrive. */
static void sparse_runs(unsigned reverse)
{
    reset_io(NORMAL,0);
    assert(!pthread_mutex_lock(&vm));
    memset(&pc5_store.disk,0,sizeof(pc5_store.disk));
    for (unsigned i=0;i<PAGES;i++) {
        unsigned p=(i*7u)%PAGES;
        assert(!__wine_ps5_save_rw(va(p)) && slot_of(p)==i);
    }
    for (unsigned run=0;run<4;run++)
        for (unsigned i=0;i<3;i++)
            assert(!restore(((reverse ? PAGES-1-(run*8+i) : run*8+i)*7u)%PAGES));
    printf("Unrelated VAs %s: 12 pages in %u preads, %zu pages transferred\n",
           reverse ? "reverse" : "forward",io.calls,io.requested/LEN);
    assert(commits==12 && io.calls<=6 && io.requested<=17*LEN);
    for (unsigned run=0;run<4;run++)
        for (unsigned i=3;i<8;i++)
            assert(!__wine_ps5_drop_rw(va(((reverse ? PAGES-1-(run*8+i) : run*8+i)*7u)%PAGES)));
    assert(!pthread_mutex_unlock(&vm));
}

enum sibling_mode { JOIN_OK, JOIN_SHORT, JOIN_REUSE, JOIN_CRC, JOIN_DROP_OWNER };

static void adjacent_fault(enum sibling_mode mode)
{
    pthread_t jobs[2];
    struct fault fault[2] = {{2, -1}, {3, -1}};
    uint64_t joined = pc5_reads.sibling, retried = pc5_reads.sibling_retry;
    start_stream(NORMAL);
    assert(!restore(0) && !restore(1));
    if (mode == JOIN_SHORT) {
        io.mode = SHORT_RANGE;
        io.hold = 3;
    } else io.mode = HOLD_RANGE;
    assert(!pthread_mutex_unlock(&vm));
    for (unsigned i = 0; i < 2; ++i) {
        assert(!pthread_create(jobs + i, NULL, worker, fault + i));
        wait_for_reads(i + 1, 3);
    }
    assert(!pthread_mutex_lock(&vm));
    assert(pc5_lane[0].refs == 2 && io.calls == 3 && pc5_lane_active == 1);
    if (mode == JOIN_REUSE) {
        unsigned old = *pc5_store_find((uintptr_t)va(3));
        assert(!__wine_ps5_drop_rw(va(3)));
        assert(!__wine_ps5_save_rw(va(3)));
        /* Force the ABA case: same VA, disk slot, record ID and CRC. */
        assert(slot_of(3) == 3 && *pc5_store_find((uintptr_t)va(3)) == old);
    } else if (mode == JOIN_DROP_OWNER) {
        assert(!__wine_ps5_drop_rw(va(2)));
    } else if (mode == JOIN_CRC) {
        assert(!pthread_mutex_lock(&gate));
        pc5_fill_pages[1][9] ^= 0x80;
        assert(!pthread_mutex_unlock(&gate));
    }
    assert(!pthread_mutex_unlock(&vm));
    release_reads();
    for (unsigned i = 0; i < 2; ++i) assert(!pthread_join(jobs[i], NULL));
    assert(!pthread_mutex_lock(&vm));
    int retry = mode == JOIN_SHORT || mode == JOIN_REUSE || mode == JOIN_CRC;
    assert(fault[0].rc == (mode == JOIN_DROP_OWNER ? -EAGAIN : 0));
    assert(fault[1].rc == (retry ? -EAGAIN : 0));
    assert(io.calls == (mode == JOIN_SHORT ? 4u : 3u));
    assert(pc5_reads.sibling == joined + !retry && pc5_reads.sibling_retry == retried + retry);
    assert(!pc5_lane_active && !pc5_read_retired && !pc5_handoff);
    if (retry) assert(!restore(3));
    for (unsigned i = 4; i < 8; ++i) assert(!restore(i));
    assert(commits == (mode == JOIN_DROP_OWNER ? 7u : 8u) && !pc5_store_active());
    assert(!pthread_mutex_unlock(&vm));
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    assert(!clock_gettime(CLOCK_MONOTONIC, &ts));
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

/* Optional host measurement. Use -O2 -msse4.2 for the native scalar CRC.
 * Report the time of restore and validation only. The producer and file
 * setup are outside the timer. No synthetic delay or throughput claims. */
static void measure_reads(void)
{
    static const char *const names[]={"isolated","sequential","interleaved"};
    for (unsigned mode=0;mode<3;mode++) {
        uint64_t elapsed=0;
        unsigned pages=0,calls=0,read_pages=0;
        for (unsigned wave=0;wave<256;wave++) {
            struct fault f[READERS];
            if (!mode) {
                reset_io(NORMAL,0);
                assert(!pthread_mutex_lock(&vm));
                prepare(f);
            } else {
                start_stream(NORMAL);
                for (unsigned i=8;i<PAGES;i++)
                    assert(!__wine_ps5_save_rw(va(i)) && slot_of(i)==i);
            }
            uint64_t start=now_ns();
            if (!mode) {
                for (unsigned i=0;i<READERS;i++) assert(!restore(f[i].page));
            } else {
                for (unsigned i=0;i<PAGES;i++) assert(!restore(mode==1 ? i : i/4+8*(i%4)));
            }
            elapsed+=now_ns()-start;
            assert(!pthread_mutex_unlock(&vm));
            calls+=io.calls;
            pages+=commits;
            read_pages+=io.requested/LEN;
        }
        printf("Host cached swap %s: %u restores, %u preads, %u pages read, %llu ns/page\n",
               names[mode],pages,calls,read_pages,(unsigned long long)(elapsed/pages));
    }
}

static void *serial_worker(void *arg)
{
    struct fault *fault = arg;
    assert(!pthread_mutex_lock(&vm));
    fault->rc = __wine_ps5_load_rw(va(fault->page));
    assert(!pthread_mutex_unlock(&vm));
    return NULL;
}

static uint64_t benchmark(int parallel)
{
    uint64_t elapsed = 0;
    for (unsigned wave = 0; wave < WAVES; ++wave) {
        struct fault faults[READERS];
        pthread_t threads[READERS];
        reset_io(DELAY, 0);
        prepare(faults);
        uint64_t start = now_ns();
        for (unsigned i = 0; i < READERS; ++i)
            assert(!pthread_create(&threads[i], NULL, parallel ? worker : serial_worker, &faults[i]));
        for (unsigned i = 0; i < READERS; ++i) {
            assert(!pthread_join(threads[i], NULL));
            assert(!faults[i].rc);
        }
        elapsed += now_ns() - start;
        assert(io.calls == READERS && commits == READERS);
    }
    return elapsed;
}

int main(void)
{
    (void)pc5_swap_report;
    alarm(20);
    pthread_mutexattr_t attr;
    assert(!pthread_mutexattr_init(&attr));
    assert(!pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK));
    assert(!pthread_mutex_init(&vm, &attr));
    assert(!pthread_mutexattr_destroy(&attr));
    for (unsigned i = 0; i < PAGES; ++i)
        for (unsigned j = 0; j < LEN; ++j) data[i][j] = (unsigned char)(i + j * 17 + j / 101);
    if (getenv("PC5_SWAP_READ_BENCH")) {
        measure_reads();
        assert(!pthread_mutex_destroy(&vm));
        return 0;
    }
    independent_reads();
    same_address();
    replaced_address(DISCARD);
    replaced_address(REPLACE);
    replaced_address(HOST_RESTORE);
    failures();
    sequential_reads(0, NORMAL);
    sequential_reads(1, NORMAL);
    sequential_reads(1, SHORT_RANGE);
    replace_neighbor();
    alternating(0, 0);
    alternating(1, 0);
    alternating(0, 1);
    alternating(1, 1);
    shuffled_restore();
    for(unsigned i=3;i<=4;i++) {
        stream_pressure(i,0);
        stream_pressure(i,1);
    }
    sparse_runs(0);
    sparse_runs(1);
    for (int i = JOIN_OK; i <= JOIN_DROP_OWNER; ++i) adjacent_fault(i);
    puts("Interleaved restore: 16 pages in 6 preads, 10 hits, adjacent joins, ABA, short range and CRC passed");
    uint64_t serial = benchmark(0), parallel = benchmark(1);
    shutdown_reader();
    reset_io(NORMAL, 0);
    assert(!pthread_mutex_destroy(&vm));
    alarm(0);
    printf("Wine private restore: %u readers, saturation, joining, stale VA, prefetch, I/O, CRC and ENOMEM passed\n",
           READERS);
    printf("Host pread with 3 ms injected delay: %u pages, serial %.2f ms, parallel %.2f ms (%.2fx)\n",
           READERS * WAVES, serial / 1e6, parallel / 1e6, (double)serial / parallel);
    return 0;
}
