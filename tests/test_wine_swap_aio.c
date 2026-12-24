/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Use the existing VM fixture and a real unlinked file. The fake device
 * keeps the submitted pointers, doing its write only on completion. */
#ifndef PC5_DEFERRED_SUITE
#define PC5_TEST_AIO_PAIRS 1
#endif
#define PC5_TEST_SWAP_AIO 1
#define PC5_TEST_PARALLEL_READ 1
#define main synchronous_store_suite
#include "test_wine_private_store.c"
#undef main
#include <sys/wait.h>

static struct pc5_aio_request *requests[2];
static unsigned submits, deletes, polls, unlocked;
static int paused, refused, bad_id, failed_poll, failed_delete, failed_result;
static int aborted, partial, corrupt, terminal[2], restore_on_post;
#ifdef PC5_TEST_AIO_PAIRS
static unsigned pair_polls, pair_deletes;
static int pair_poll_error, pair_delete_error;
#endif

static struct pc5_stage_bank *flight(unsigned i)
{
    assert(i < PC5_AIO_DEPTH);
    return &pc5_banks[pc5_aio.jobs[i].bank];
}

static void check_fault_isolated(void)
{
    assert(pc5_aio.enabled && !pc5_aio.disabled && pc5_aio.errors && pc5_aio.faults);
#ifdef PC5_DEFERRED_WRITE
    assert(pc5_defer_ready);
#endif
}

static void check_counts(unsigned live, unsigned retired)
{
    unsigned staged_pages, pinned;
    pc5_stage_counts(&staged_pages, &pinned);
    assert(staged_pages == live && pinned == retired);
    assert(pc5_store.disk.used == pc5_store_active() + pinned);
    assert(pc5_aio.pending == pc5_aio.jobs[0].pending + pc5_aio.jobs[1].pending);
}

int sceKernelAioSubmitWriteCommands(struct pc5_aio_request *q, int n, int prio, int *id)
{
    unsigned i = !!requests[0];
    assert(n == 1 && prio == 2 && !requests[i] && q->result && *id == -1);
    size_t minimum = 2 * LEN;
#ifdef PC5_TEST_AIO_PAIRS
    if (q == &pc5_pairs.scratch[0].request || q == &pc5_pairs.scratch[1].request) {
        assert(q->fd != pc5_swap_fd && q->fd == pc5_pairs.fd);
        assert(q->offset == (int64_t)i * LEN && q->buf == pc5_pairs.data + i * LEN);
        minimum = LEN;
    }
#endif
#ifdef PC5_DEFERRED_WRITE
    if (q->buf == pc5_banks[3].pages[0] || q->buf == pc5_banks[4].pages[0]) minimum = LEN;
#endif
    assert(q->nbyte >= minimum && q->nbyte <= 64 * LEN && !(q->nbyte % LEN));
    assert(q->offset >= 0 && q->offset + q->nbyte <= (uint64_t)DISK_SLOTS * LEN);
    assert(!((uintptr_t)q->buf % LEN) && !(q->offset % LEN));
    if (refused) {
        if (bad_id) *id = 7;
        return -9;
    }
    if (q->fd == pc5_swap_fd) {
        int valid = q->buf == pc5_batch.pages[0];
#ifdef PC5_DEFERRED_WRITE
        for (unsigned n = 3; n < 5; ++n)
            if (q->buf == pc5_banks[n].pages[0] && pc5_banks[n].writing) valid = 1;
#endif
        assert(unlocked && valid);
    }
    if (requests[i ^ 1]) {
        struct pc5_aio_request *other = requests[i ^ 1];
        assert(q != other && q->result != other->result && q->buf != other->buf && q->fd == other->fd);
        assert(q->offset + (int64_t)q->nbyte <= other->offset ||
               other->offset + (int64_t)other->nbyte <= q->offset);
    }
    if (restore_on_post) {
        assert(pc5_batch.writing && pc5_batch.mask && q->buf == pc5_batch.pages[0]);
        load_rw(4);
        restore_on_post = 0;
    }
    requests[i] = q;
    ++submits;
    *id = i ? 27 : 0;
    return 0;
}

int sceKernelAioPollRequest(int id, int *state)
{
    unsigned i = id == 27;
    struct pc5_aio_request *request = requests[i];
    assert((!id || i) && request && !terminal[i]);
    ++polls;
    if (failed_poll) return -1;
    if (paused & (1 << i)) { *state = 2; return 0; }
    struct stat st;
    assert(!fstat(request->fd, &st) && !st.st_nlink);
    ssize_t written = -1;
    if (!aborted) {
        size_t n = request->nbyte - (partial ? 37 : 0);
        written = pwrite(request->fd, request->buf, n, request->offset);
        assert(written == (ssize_t)n);
        if (corrupt) {
            unsigned char b = ((unsigned char *)request->buf)[n - 1] ^ 1;
            assert(pwrite(request->fd, &b, 1, request->offset + n - 1) == 1);
        }
    }
    request->result->value = written;
    request->result->state = aborted || failed_result ? 4 : 3;
    *state = (aborted ? 4 : 3) | 0x10000;
    terminal[i] = 1;
    return 0;
}

int sceKernelAioDeleteRequest(int id, int *result)
{
    unsigned i = id == 27;
    assert((!id || i) && terminal[i] && requests[i]);
    /* Commit first. Even a failed return may leave the numeric ID
     * available to an unrelated operation in another thread. */
    ++deletes;
    terminal[i] = 0;
    requests[i] = NULL;
    if (failed_delete == 1) return -1;
    *result = failed_delete == 2 ? -7 : 0;
    return 0;
}

#ifdef PC5_TEST_AIO_PAIRS
int sceKernelAioPollRequests(int *ids, int count, int *states)
{
    assert(count == 2 && ids[0] == 0 && ids[1] == 27);
    ++pair_polls;
    if (pair_poll_error == 1) return -100;
    if (pair_poll_error == 2) { states[0] = 3; return 0; }
    for (int i = 0; i < count; ++i) {
        if (terminal[i]) states[i] = 3 | 0x10000;
        else assert(!sceKernelAioPollRequest(ids[i], &states[i]));
    }
    return 0;
}

int sceKernelAioDeleteRequests(int *ids, int count, int *results)
{
    assert(count == 2 && ids[0] == 0 && ids[1] == 27);
    ++pair_deletes;
    for (int i = 0; i < count; ++i)
        assert(!sceKernelAioDeleteRequest(ids[i], &results[i]));
    if (pair_delete_error == 1) return -101;
    if (pair_delete_error == 2) results[1] = -102;
    if (pair_delete_error == 3) ids[0] = 27;
    return 0;
}
#endif

static void leave_vm(void) { assert(!unlocked && pc5_batch.writing); unlocked = 1; }
static void enter_vm(void) { assert(unlocked && pc5_batch.writing); unlocked = 0; }
static void submit_run(unsigned first, unsigned count)
{
    __wine_ps5_batch_begin();
    for (unsigned i = 0; i < count; ++i) save_rw(first + i);
    errno = EDOM;
    assert(!__wine_ps5_batch_gpu(leave_vm, enter_vm) && !unlocked && errno == EDOM);
}
static void initialize(int ok)
{
    empty();
    assert(!requests[0] && !requests[1] && !pc5_aio.pending);
    for (unsigned i = 0; i < PC5_STAGE_BANKS; ++i)
        assert(!pc5_banks[i].mask && !pc5_banks[i].writing && !pc5_banks[i].failed);
    pc5_stage = 0;
    memset(&pc5_aio, 0, sizeof(pc5_aio));
#ifdef PC5_TEST_AIO_PAIRS
    memset(&pc5_pairs, 0, sizeof(pc5_pairs));
#endif
    memset(&pc5_store.disk, 0, sizeof(pc5_store.disk));
    pc5_aio_probe();
    assert(!pc5_aio.enabled);
    pc5_aio_probe();
    assert(!pc5_aio.pending && pc5_aio.enabled == (unsigned)ok && pc5_aio.disabled != (unsigned)ok);
    empty();
}

#ifndef PC5_DEFERRED_SUITE
static void restore_with_writers(void)
{
    pthread_mutex_t vm = PTHREAD_MUTEX_INITIALIZER;
    initialize(1);
    submit_run(3, 3);
    paused = 3;
    submit_run(6, 4);
    submit_run(10, 4);
    assert(pc5_aio.pending == 2);
    unsigned calls = read_calls;
    uint64_t issued = pc5_reads.issued;
    assert(!pthread_mutex_lock(&vm));
    /* A queued page is authoritative in either bank. Never start
     * an SSD read against the partially written range. */
    for (unsigned i = 6; i < 14; ++i) {
        assert(!__wine_ps5_fault_read((void *)address[i], &vm));
        assert(pc5_reads.issued == issued);
        load_rw(i);
    }
    assert(read_calls == calls);
    check_counts(0, 8);
    pc5_window.high = 11;
    for (unsigned i = 3; i < 6; ++i) {
        assert(!__wine_ps5_fault_read((void *)address[i], &vm));
        __wine_ps5_fault_scope((void *)address[i]);
        load_rw(i);
        __wine_ps5_fault_scope(NULL);
    }
    assert(read_calls == calls + 3 && pc5_reads.issued == issued + 3);
    assert(pc5_reads.overlap_write == 3 && !pc5_window.valid);
    assert(pc5_store.disk.used == 8 && pc5_swap_fd >= 0);
    paused = 0;
    assert(!__wine_ps5_swap_poll());
    assert(!pthread_mutex_unlock(&vm));
    assert(!pthread_mutex_destroy(&vm));
    empty();
}

static void flight_lifetime(unsigned count)
{
    initialize(1);
    submit_run(3, 1);
    paused = restore_on_post = 1;
    unsigned stage = pc5_stage;
    submit_run(4, count);
    assert(pc5_stage != stage && pc5_aio.pending == 1 && requests[0]->buf == flight(0)->pages[0]);
    assert(__wine_ps5_swap_room());
    assert(flight(0)->writing == UINT64_MAX >> (64 - count));
    assert(!pc5_disk_is_free(&pc5_store.disk, 1));
    unsigned old_reads = read_calls;
    load_rw(5);
    assert(read_calls == old_reads && !pc5_disk_is_free(&pc5_store.disk, 2));
    /* Reuse the same VAs twice while both older generations are pinned. */
    source[4][3] ^= 0x4d;
    source[5][LEN - 1] ^= 0xd2;
    submit_run(4, 2);
    assert(pc5_aio.pending == 2 && !pc5_aio.fallbacks && requests[1]->buf == flight(1)->pages[0]);
    assert(&pc5_batch != flight(0) && &pc5_batch != flight(1));
    check_counts(count, 2);
    load_rw(4); load_rw(5);
    assert(read_calls == old_reads && !flight(1)->mask && flight(1)->writing == 3);
    check_counts(count - 2, 4);
    source[4][41] ^= 0xf9;
    source[5][63] ^= 0xee;
    paused = 3;
    unsigned before = write_calls, before_polls = polls;
    submit_run(4, 2);
    assert(write_calls == before + 1 && polls == before_polls + 2 && last_write == 2 * LEN);
    assert(pc5_stage != stage && pc5_aio.fallbacks == 1 && pc5_aio.pending == 2);
    check_counts(count - 2, 4);
    failed_poll = 1;
    assert(__wine_ps5_swap_poll() == 2 && flight(0)->writing && flight(1)->writing);
    assert(!__wine_ps5_swap_room());
    failed_poll = 0;
    paused = 1;
    assert(__wine_ps5_swap_poll() == 1 && !flight(1)->writing && flight(0)->writing);
    assert(pc5_aio.retired == 2 && pc5_aio.completed == 1 && pc5_aio.bytes == 2 * LEN);
    check_counts(count - 2, 2);
    paused = failed_poll = 0;
    failed_poll = 1;
    assert(__wine_ps5_swap_poll() && flight(0)->writing && !pc5_disk_is_free(&pc5_store.disk, 2));
    failed_poll = 0;
    assert(!__wine_ps5_swap_poll() && !flight(0)->writing);
    assert(pc5_aio.completed == 2 && pc5_aio.bytes == (count + 2) * LEN && pc5_aio.retired == 4);
    check_counts(0, 0);
    for (unsigned i = 3; i < 4 + count; ++i) load_rw(i);
    empty();
}

static void failure(unsigned mode)
{
    initialize(1);
    submit_run(3, 1);
    partial = mode == 1;
    aborted = mode == 2;
    failed_result = mode == 3;
    refused = mode == 4;
    submit_run(4, 8);
    if (refused) {
        assert(!pc5_aio.pending && pc5_aio.fallbacks == 1 && !flight(0)->mask);
    } else {
        load_rw(6);
        assert(!__wine_ps5_swap_poll() && flight(0)->failed && !flight(0)->writing);
        deny_read = 1;
    }
    check_fault_isolated();
    assert(pc5_aio.errors == 1 && !pc5_aio.completed);
    struct pc5_stage_bank *old = flight(0);
    unsigned before = write_calls;
    partial = aborted = failed_result = refused = 0;
    submit_run(12, 3);
    assert(pc5_aio.pending == 1 && requests[0] && write_calls == before);
    if (mode != 4) assert(flight(0) != old && old->failed && old->mask);
    assert(!__wine_ps5_swap_poll() && pc5_aio.completed == 1 && pc5_aio.bytes == 3 * LEN);
    for (unsigned i = 4; i < 12; ++i) if (closed[i]) load_rw(i);
    deny_read = 0;
    for (unsigned i = 12; i < 15; ++i) load_rw(i);
    load_rw(3);
    empty();
}

static void reuse_after_drop(void)
{
    initialize(1);
    submit_run(3, 1);
    submit_run(4, 4);
    for (unsigned i = 4; i < 8; ++i) {
        assert(!__wine_ps5_drop_rw((void *)address[i]));
        closed[i] = 0;
    }
    load_rw(3);
    assert(!pc5_store_active() && pc5_store.disk.used == 4 && pc5_swap_fd >= 0);
    assert(!flight(0)->mask && flight(0)->writing == 15);
    paused = 1;
    for (unsigned i = 0; i < 260; ++i) assert(__wine_ps5_swap_poll());
    assert(pc5_aio.pending == 1 && __wine_ps5_swap_room());
    assert(pc5_aio.enabled && !pc5_aio.disabled && pc5_aio.jobs[0].timeout);
    assert(__wine_ps5_swap_stop() && pc5_aio.disabled && !pc5_aio.enabled);
    assert(pc5_swap_fd >= 0 && pc5_store.disk.used == 4);
    paused = 0;
    assert(!__wine_ps5_swap_stop() && !pc5_store.disk.used && pc5_aio.retired == 4);
    empty();
}

static void stale_window(void)
{
    initialize(1);
    /* Force a real prefetch of the previous contents of slots 3..7.
     * Keep the first three slots and the last slot alive on disk. */
    fresh_batch();
    for (unsigned i = 3; i < 13; ++i) save_rw(i);
    assert(!__wine_ps5_batch_end());
    for (unsigned i = 6; i < 12; ++i) {
        load_rw(i);
        source[i][17] ^= 0x8d;
    }
    pc5_window.valid = pc5_window.streak = 0;
    pc5_store.disk.hint = 4;
    fault_recycling = 1;
    __wine_ps5_batch_begin();
    save_rw(6);
    fault_recycling = 0;
    for (unsigned i = 7; i < 12; ++i) save_rw(i);
    assert(pc5_batch.base == 3 && pc5_batch.mask == 63);
    assert(!__wine_ps5_batch_gpu(leave_vm, enter_vm));
    load_rw(3); load_rw(4); load_rw(5);
    assert(pc5_window.valid && pc5_window.base == 2);
    load_rw(6);
    assert(!__wine_ps5_swap_poll());
    deny_read = 1;
    assert(__wine_ps5_load_rw((void *)address[7]) == -1 && closed[7]);
    deny_read = 0;
    for (unsigned i = 7; i < 13; ++i) load_rw(i);
    empty();
}

static void high_offset(void)
{
    initialize(1);
    submit_run(3, 1);
    pc5_store.disk.high = pc5_store.disk.used = DISK_SLOTS - 2;
    submit_run(4, 2);
    assert(requests[0] && requests[0]->offset == (int64_t)(DISK_SLOTS - 2) * LEN);
    assert(!__wine_ps5_swap_poll());
    load_rw(4); load_rw(5);
    pc5_store.disk.used = 1;
    load_rw(3);
    empty();
}

static void replace_completed(unsigned keep)
{
    initialize(1);
    submit_run(3, 1);
    paused = 3;
    submit_run(4, 64);
    submit_run(68, 64);
    check_counts(128, 0);
    struct pc5_aio_request *old = requests[keep];
    void *buf = old->buf;
    paused = 1 << keep;
    submit_run(132, 4);
    assert(pc5_aio.pending == 2 && pc5_aio.submitted == 3 && pc5_aio.completed == 1);
    assert(pc5_aio.bytes == 64 * LEN && !pc5_aio.fallbacks && requests[keep] == old && old->buf == buf);
    check_counts(68, 0);
    paused = 3;
    errno = EDOM;
    assert(__wine_ps5_swap_stop() && errno == EDOM && !pc5_aio.enabled);
    for (unsigned i = 3; i < 136; ++i) load_rw(i);
    check_counts(0, 68);
    assert(!pc5_store_active() && pc5_swap_fd >= 0);
    paused = 1 << keep;
    assert(__wine_ps5_swap_stop() && pc5_aio.pending == 1 && pc5_swap_fd >= 0);
    check_counts(0, 64);
    paused = 0;
    assert(!__wine_ps5_swap_stop() && !pc5_aio.pending && pc5_aio.retired == 68);
    assert(pc5_aio.completed == 3 && pc5_aio.bytes == 132 * LEN);
    empty();
}

static void independent_failure(void)
{
    initialize(1);
    submit_run(3, 1);
    paused = 1;
    submit_run(4, 8);
    submit_run(12, 8);
    partial = 1;
    assert(__wine_ps5_swap_poll() == 1 && pc5_aio.errors == 1);
    check_fault_isolated();
    assert(flight(1)->failed && !flight(1)->writing && flight(0)->writing);
    check_counts(16, 0);
    paused = partial = 0;
    assert(!__wine_ps5_swap_poll() && pc5_aio.completed == 1 && pc5_aio.bytes == 8 * LEN);
    check_counts(8, 0);
    deny_read = 1;
    for (unsigned i = 12; i < 20; ++i) load_rw(i);
    deny_read = 0;
    for (unsigned i = 3; i < 12; ++i) load_rw(i);
    empty();
}

/* Both asynchronous slots are busy. A short synchronous write of
 * recycled cold pages must leave the sole copies recoverable in the
 * third bank even if the same virtual address is immediately reused. */
static void exchange_during_saturation(void)
{
    initialize(1);
    submit_run(3, 1);
    paused = 3;
    submit_run(4, 8);
    submit_run(12, 8);
    assert(pc5_aio.pending == 2);
    load_rw(7);
    source[7][23] ^= 0x85;
    unsigned before = write_calls;
    fault_recycling = 2;
    __wine_ps5_batch_begin();
    save_rw(7);
    for (unsigned i = 20; i < 27; ++i) save_rw(i);
    short_write = 1;
    assert(__wine_ps5_batch_end() == -1 && write_calls == before + 1);
    short_write = fault_recycling = 0;
    assert(pc5_batch.failed && pc5_batch.mask == 255 && last_write == 8 * LEN);
    check_counts(23, 1);
    paused = 1;
    assert(__wine_ps5_swap_poll() == 1 && pc5_batch.failed && pc5_batch.mask == 255);
    deny_read = 1;
    fail_restore = 7;
    assert(__wine_ps5_load_rw((void *)address[7]) < 0 && closed[7] && pc5_batch.mask == 255);
    fail_restore = -1;
    load_rw(7);
    for (unsigned i = 20; i < 27; ++i) load_rw(i);
    assert(!pc5_batch.mask && !pc5_batch.failed);
    deny_read = paused = 0;
    assert(!__wine_ps5_swap_poll() && pc5_aio.retired == 1);
    for (unsigned i = 3; i < 20; ++i) if (i != 7) load_rw(i);
    empty();
}

/* Saturation forces a real synchronous GPU write. On a short transfer
 * or an error its immutable bank must stay readable across the next
 * batch, even after a late restore and reuse of a guest address. */
static void failed_gpu_bank(int hard_error)
{
    initialize(1);
    submit_run(3, 1);
    paused = 3;
    submit_run(4, 8);
    submit_run(12, 8);
    unsigned before = write_calls;
    __wine_ps5_batch_begin();
    for (unsigned i = 20; i < 28; ++i) save_rw(i);
    struct pc5_stage_bank *old = &pc5_batch;
    fail_write = hard_error;
    short_write = !hard_error;
    errno = EDOM;
    assert(__wine_ps5_batch_gpu(leave_vm, enter_vm) == -1 && !unlocked && errno == EDOM);
    fail_write = short_write = 0;
    assert(write_calls == before + 1 && old->mask == 255 && old->failed && !old->writing);
    assert(pc5_aio.enabled && !pc5_aio.disabled && pc5_aio.pending == 2);
    unsigned base = old->base;
    paused = 0;
    assert(!__wine_ps5_swap_poll() && pc5_aio.completed == 2);
    deny_read = 1;
    load_rw(20);
    source[20][100] ^= 0x27;
    assert(old->mask == 254 && old->failed);
    __wine_ps5_batch_begin();
    assert(pc5_batch.active && &pc5_batch != old && !pc5_batch.failed && !pc5_batch.mask);
    save_rw(20);
    for (unsigned i = 28; i < 35; ++i) save_rw(i);
    assert(!__wine_ps5_batch_gpu(leave_vm, enter_vm) && !unlocked);
    assert(pc5_aio.pending == 1 && flight(0) != old && old->failed && old->mask == 254);
    assert(!pc5_disk_is_free(&pc5_store.disk, base + 7));
    assert(!__wine_ps5_swap_poll() && pc5_aio.completed == 3 && !old->writing);
    for (unsigned i = 21; i < 28; ++i) load_rw(i);
    assert(!old->failed && !old->mask && pc5_disk_is_free(&pc5_store.disk, base + 7));
    deny_read = 0;
    for (unsigned i = 3; i < 35; ++i) if (closed[i]) load_rw(i);
    empty();
}

static void duplicate_id(void)
{
    /* Model two uncertain leases using only fake descriptors. Neither
     * request may be polled, deleted or retried synchronously. */
    initialize(1);
    unsigned before = polls;
    pc5_aio.jobs[0].id = 7;
    pc5_aio.pending = pc5_aio.jobs[0].pending = 1;
    refused = bad_id = 1;
    assert(pc5_aio_post(&pc5_aio.jobs[1], 1, -1, 0, 2 * LEN));
    check_fault_isolated();
    assert(pc5_aio.pending == 2 && !__wine_ps5_swap_stop());
    assert(pc5_aio.jobs[0].id < 0 && pc5_aio.jobs[1].id < 0 && polls == before);
    refused = bad_id = 0;
    memset(&pc5_aio, 0, sizeof(pc5_aio));
}

static void probe_pairs(void)
{
    initialize(1);
    pc5_pair_probe(0);
    assert(pc5_pairs.checking && requests[0] && requests[1]);
    assert(!pc5_aio.pending && pc5_aio.enabled && !pc5_aio.submitted);
    paused = 1;
    pc5_pair_probe(0);
    assert(pc5_pairs.checking && !pc5_pairs.enabled && requests[0] && requests[1]);
    paused = 0;
    pc5_pair_probe(0);
    assert(pc5_pairs.done && pc5_pairs.enabled && !pc5_pairs.rc && pc5_pairs.fd == -1);
    assert(!pc5_pairs.polls && !pc5_pairs.deletes && !pc5_aio.pending);
    empty();
}

static void bad_probe(unsigned mode)
{
    initialize(1);
    pc5_pair_probe(0);
    corrupt = mode == 1;
    pair_poll_error = mode == 2;
    partial = mode == 3;
    deny_read = mode == 4;
    if (mode == 5) assert(!__wine_ps5_swap_stop());
    else pc5_pair_probe(0);
    assert(pc5_pairs.done && !pc5_pairs.enabled && pc5_pairs.rc && pc5_pairs.fd == -1);
    assert(!pc5_aio.pending && !pc5_aio.errors && pc5_aio.enabled == (mode != 5));
    corrupt = pair_poll_error = partial = deny_read = 0;
    if (mode != 5) {
        submit_run(3, 1);
        submit_run(4, 2);
        assert(pc5_aio.pending == 1 && !__wine_ps5_swap_poll() && pc5_aio.completed == 1);
        for (unsigned i = 3; i < 6; ++i) load_rw(i);
    }
    empty();
}

static void pair_writes(unsigned keep, int poll_error)
{
    probe_pairs();
    submit_run(3, 1);
    paused = 3;
    submit_run(4, 2);
    submit_run(6, 2);
    unsigned before_polls = pair_polls, before_deletes = pair_deletes;
    assert(pc5_aio.pending == 2 && __wine_ps5_swap_poll() == 2);
    assert(pair_polls == before_polls + 1 && pair_deletes == before_deletes);
    load_rw(4);
    check_counts(3, 1);
    paused = keep;
    pair_poll_error = poll_error;
    errno = EDOM;
    assert(__wine_ps5_swap_poll() == !!keep && errno == EDOM);
    assert(pc5_pairs.polls == 2 && pair_polls == before_polls + 2);
    assert(pair_deletes == before_deletes + (!keep && !poll_error));
    assert(pc5_pairs.deletes == (!keep && !poll_error));
    assert(pc5_pairs.fallbacks == !!poll_error && pc5_pairs.enabled == !poll_error);
    assert(!pc5_pairs.held && pc5_aio.enabled);
    if (keep) {
        assert(pc5_aio.completed == 1 && requests[keep == 2] && !requests[keep == 1]);
        paused = 0;
        assert(!__wine_ps5_swap_poll() && pair_polls == before_polls + 2);
    }
    pair_poll_error = 0;
    assert(pc5_aio.completed == 2 && pc5_aio.bytes == 4 * LEN && pc5_aio.retired == 1);
    load_rw(3);
    for (unsigned i = 5; i < 8; ++i) load_rw(i);
    empty();
}

/* Process exit is the only permitted cleanup for an ambiguous lease.
 * Do not reset the fixture or release its buffers inside the process. */
static int isolated_lease(void)
{
    pid_t child = fork();
    assert(child >= 0);
    if (child) {
        int status;
        assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
        return 0;
    }
    return 1;
}

static void uncertain_probe(int problem)
{
    if (!isolated_lease()) return;
    initialize(1);
    pc5_pair_probe(0);
    assert(pc5_pairs.checking && pc5_pairs.fd >= 0);
    int scratch_fd = pc5_pairs.fd;
    if (!problem) {
        paused = 3;
        for (unsigned i = 0; i < 17; ++i) pc5_pair_probe(0);
        assert(pc5_pairs.rc == -16 && requests[0] && requests[1]);
        assert(pc5_pairs.scratch[0].pending && pc5_pairs.scratch[1].pending);
    } else {
        pair_delete_error = problem;
        pc5_pair_probe(0);
        assert(!requests[0] && !requests[1] && pc5_pairs.rc);
        assert(pc5_pairs.scratch[0].pending == (problem != 2));
        assert(pc5_pairs.scratch[1].pending);
    }
    assert(pc5_pairs.done && !pc5_pairs.enabled && !pc5_pairs.checking);
    assert(pc5_aio.enabled && !pc5_aio.pending && !pc5_aio.errors && !pc5_aio.submitted);
    unsigned old_polls = polls, old_deletes = deletes;
    pc5_pair_probe(0);
    assert(!__wine_ps5_swap_stop());
    assert(old_polls == polls && old_deletes == deletes);
    assert(pc5_pairs.fd == scratch_fd && fcntl(scratch_fd, F_GETFD) >= 0);
    _exit(0);
}

static void uncertain_delete(int single_error, int array_error, int one_ready)
{
    if (!isolated_lease()) return;
    probe_pairs();
    submit_run(3, 1);
    paused = 3;
    submit_run(4, 2);
    if (array_error || one_ready) submit_run(6, 2);
    paused = one_ready ? 2 : 0;
    failed_delete = single_error;
    pair_delete_error = array_error;
    unsigned held = array_error && array_error != 2 ? 2 : 1;
    assert(__wine_ps5_swap_poll() == (int)held + one_ready);
    check_fault_isolated();
    assert(pc5_pairs.held == held);
    assert(!pc5_pairs.enabled && pc5_pairs.rc && pc5_aio.rc);
    failed_delete = pair_delete_error = paused = 0;
    unsigned slot = array_error == 2;
    assert(!requests[slot] && pc5_aio.jobs[slot].id < 0 && flight(slot)->writing);
    struct pc5_aio_request stranger = {0};
    requests[slot] = &stranger;
    terminal[slot] = 1;
    unsigned before = deletes;
    assert(__wine_ps5_swap_poll() == (int)held && !__wine_ps5_swap_stop());
    assert(requests[slot] == &stranger && deletes == before + one_ready);
    deny_read = 1;
    for (unsigned i = 0; i < held; ++i) {
        load_rw(4 + (slot + i) * 2);
        load_rw(5 + (slot + i) * 2);
    }
    assert(pc5_swap_fd >= 0 && pc5_store.disk.used >= 2 * held);
    _exit(0);
}

int main(void)
{
    char directory[] = "/tmp/pc5-aio-XXXXXX";
    assert(mkdtemp(directory));
    assert(snprintf(name, sizeof(name), "%s/pages", directory) > 0);
    for (unsigned i = 0; i < N; ++i) {
        address[i] = UINT64_C(0x230000000) + i * LEN;
        for (unsigned j = 0; j < LEN; ++j) source[i][j] = (unsigned char)(j * 29 + i);
    }
    corrupt = 1; initialize(0); corrupt = 0;
    refused = 1; initialize(0); refused = 0;
    restore_with_writers();
    flight_lifetime(17);
    flight_lifetime(64);
    for (unsigned i = 1; i <= 4; ++i) failure(i);
    reuse_after_drop();
    stale_window();
    high_offset();
    replace_completed(0);
    replace_completed(1);
    independent_failure();
    exchange_during_saturation();
    failed_gpu_bank(0);
    failed_gpu_bank(1);
    duplicate_id();
    for (unsigned i = 1; i <= 5; ++i) bad_probe(i);
    for (int i = 0; i <= 3; ++i) uncertain_probe(i);
    for (unsigned i = 0; i <= 2; ++i) pair_writes(i, 0);
    pair_writes(0, 1);
    pair_writes(0, 2);
    for (int i = 1; i <= 2; ++i) {
        uncertain_delete(i, 0, 0);
        uncertain_delete(i, 0, 1);
    }
    for (int i = 1; i <= 3; ++i) uncertain_delete(0, i, 0);
    puts("AIO pairs: independent probe, partial poll, paired retirement, ID reuse and quarantine passed");
    assert(submits == deletes && !duplicate_copies && pc5_from_bank);
    /* Ambiguous error with a nonnegative ID never authorizes reuse or
     * deletion. This last static request is intentionally quarantined. */
    initialize(1);
    submit_run(3, 1);
    paused = 1;
    submit_run(6, 2);
    refused = bad_id = 1;
    submit_run(4, 2);
    unsigned prior = polls;
    check_fault_isolated();
    assert(pc5_aio.pending == 2 && pc5_aio.jobs[1].id < 0);
    assert(__wine_ps5_swap_stop() && polls == prior + 1 && pc5_aio.pending == 2);
    load_rw(4); load_rw(5); load_rw(3); load_rw(6); load_rw(7);
    check_counts(0, 4);
    paused = 0;
    assert(!__wine_ps5_swap_stop() && pc5_aio.pending == 1 && polls == prior + 2);
    assert(flight(1)->writing == 3 && !flight(0)->writing && !__wine_ps5_swap_stop());
    assert(polls == prior + 2 && submits == deletes);
    assert(pc5_store.disk.used == 2 && !pc5_store_active() && pc5_swap_fd >= 0);
    assert(!rmdir(directory));
    puts("Wine SSD AIO: probe, 32 GiB boundary, dual writes, reuse, errors, quarantine and teardown passed");
    return 0;
}
#endif
