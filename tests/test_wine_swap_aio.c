/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Use the existing VM fixture and a real unlinked file. The fake device
 * keeps the submitted pointers, doing its write only on completion. */
#define PC5_TEST_SWAP_AIO 1
#define main synchronous_store_suite
#include "test_wine_private_store.c"
#undef main

static struct pc5_aio_request *request;
static unsigned submits, deletes, polls, unlocked;
static int paused, refused, bad_id, failed_poll, failed_delete, failed_result;
static int aborted, partial, corrupt, terminal, restore_on_post;

int sceKernelAioSubmitWriteCommands(struct pc5_aio_request *q, int n, int prio, int *id)
{
    assert(n == 1 && prio == 2 && !request && q->result && *id == -1);
    assert(q->nbyte >= 2 * LEN && q->nbyte <= 64 * LEN && !(q->nbyte % LEN));
    assert(q->offset >= 0 && q->offset + q->nbyte <= (uint64_t)DISK_SLOTS * LEN);
    assert(!((uintptr_t)q->buf % LEN) && !(q->offset % LEN));
    if (refused) {
        if (bad_id) *id = 7;
        return -9;
    }
    assert(q->fd != pc5_swap_fd || unlocked);
    if (restore_on_post) {
        assert(pc5_batch.writing && pc5_batch.mask && q->buf == pc5_batch.pages[0]);
        load_rw(4);
        restore_on_post = 0;
    }
    request = q;
    ++submits;
    *id = 0;
    return 0;
}

int sceKernelAioPollRequest(int id, int *state)
{
    assert(id == 0 && request && !terminal);
    ++polls;
    if (failed_poll) return -1;
    if (paused) { *state = 2; return 0; }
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
    terminal = 1;
    return 0;
}

int sceKernelAioDeleteRequest(int id, int *result)
{
    assert(id == 0 && terminal && request);
    if (failed_delete == 1) return -1;
    *result = failed_delete == 2 ? -7 : 0;
    if (*result) return 0;
    ++deletes;
    terminal = 0;
    request = NULL;
    return 0;
}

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
    assert(!request && !pc5_flight.mask && !pc5_flight.writing && !pc5_batch.mask);
    memset(&pc5_aio, 0, sizeof(pc5_aio));
    memset(&pc5_store.disk, 0, sizeof(pc5_store.disk));
    pc5_aio_probe();
    assert(!pc5_aio.enabled);
    pc5_aio_probe();
    assert(!pc5_aio.pending && pc5_aio.enabled == (unsigned)ok && pc5_aio.disabled != (unsigned)ok);
    empty();
}

static void flight_lifetime(unsigned count)
{
    initialize(1);
    submit_run(3, 1);
    paused = restore_on_post = 1;
    unsigned stage = pc5_stage;
    submit_run(4, count);
    assert(pc5_stage != stage && pc5_aio.pending && request->buf == pc5_flight.pages[0]);
    assert(pc5_flight.writing == UINT64_MAX >> (64 - count));
    assert(!pc5_disk_is_free(&pc5_store.disk, 1));
    unsigned old_reads = read_calls;
    load_rw(5);
    assert(read_calls == old_reads && !pc5_disk_is_free(&pc5_store.disk, 2));
    /* The same VAs are now backed by different contents. A busy bank
     * cannot be recycled or released by this synchronous second write. */
    source[4][3] ^= 0x4d;
    source[5][LEN - 1] ^= 0xd2;
    submit_run(4, 2);
    assert(pc5_stage != stage && pc5_aio.fallbacks == 1 && pc5_aio.pending);
    failed_poll = 1;
    assert(__wine_ps5_swap_poll() && pc5_flight.writing);
    paused = failed_poll = 0;
    failed_delete = 1;
    assert(__wine_ps5_swap_poll() && pc5_flight.writing && !pc5_disk_is_free(&pc5_store.disk, 2));
    unsigned after_poll = polls;
    failed_delete = 2;
    assert(__wine_ps5_swap_poll() && polls == after_poll);
    failed_delete = 0;
    assert(!__wine_ps5_swap_poll() && polls == after_poll && !pc5_flight.writing);
    assert(pc5_aio.completed == 1 && pc5_aio.bytes == count * LEN && pc5_aio.retired == 2);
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
        assert(!pc5_aio.pending && pc5_aio.fallbacks == 1 && !pc5_flight.mask);
    } else {
        load_rw(6);
        assert(!__wine_ps5_swap_poll() && pc5_flight.failed && !pc5_flight.writing);
        deny_read = 1;
    }
    assert(pc5_aio.disabled && !pc5_aio.enabled && pc5_aio.errors == 1 && !pc5_aio.completed);
    for (unsigned i = 4; i < 12; ++i) if (closed[i]) load_rw(i);
    deny_read = partial = aborted = failed_result = refused = 0;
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
    assert(!pc5_flight.mask && pc5_flight.writing == 15);
    paused = 1;
    for (unsigned i = 0; i < 260; ++i) assert(__wine_ps5_swap_poll());
    assert(pc5_aio.disabled && pc5_aio.timeout && __wine_ps5_swap_stop());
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
    assert(request && request->offset == (int64_t)(DISK_SLOTS - 2) * LEN);
    assert(!__wine_ps5_swap_poll());
    load_rw(4); load_rw(5);
    pc5_store.disk.used = 1;
    load_rw(3);
    empty();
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
    flight_lifetime(17);
    flight_lifetime(64);
    for (unsigned i = 1; i <= 4; ++i) failure(i);
    reuse_after_drop();
    stale_window();
    high_offset();
    assert(submits == deletes && !duplicate_copies && pc5_from_bank);
    /* Ambiguous error with a nonnegative ID never authorizes reuse or
     * deletion. This last static request is intentionally quarantined. */
    initialize(1);
    submit_run(3, 1);
    refused = bad_id = 1;
    submit_run(4, 2);
    unsigned prior = polls;
    assert(pc5_aio.pending && pc5_aio.disabled && pc5_aio.id < 0 && !__wine_ps5_swap_stop());
    assert(pc5_flight.writing == 3 && polls == prior);
    load_rw(4); load_rw(5); load_rw(3);
    assert(pc5_store.disk.used == 2 && !pc5_store_active() && pc5_swap_fd >= 0);
    assert(!rmdir(directory));
    puts("Wine SSD AIO: probe, 32 GiB boundary, overlap, reuse, errors, quarantine and teardown passed");
    return 0;
}
