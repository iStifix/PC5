/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Real unlinked swap file. The AIO fixture borrows the actual submitted
 * buffer and performs the write only after the test unpauses completion. */
#define PC5_TEST_DEFERRED_WRITE 1
#define PC5_DEFERRED_SUITE 1
#include "test_wine_swap_aio.c"

static void deferred_unlock(void) { assert(!unlocked); unlocked = 1; }
static void deferred_lock(void) { assert(unlocked); unlocked = 0; }

static int pump(void)
{
    int rc = __wine_ps5_deferred_pump(deferred_unlock, deferred_lock);
    assert(!unlocked);
    return rc;
}

static void begin_test(void)
{
    initialize(1);
    submit_run(3, 1); /* First raw write opens the private file. */
    assert(pc5_swap_fd >= 0 && !pc5_aio.pending);
    pc5_defer_ready = 1;
}

static void exchange_pages(unsigned first, unsigned count, int mode)
{
    assert(!fault_recycling && (mode == 1 || mode == 2));
    fault_recycling = mode;
    __wine_ps5_batch_begin();
    for (unsigned i = first; i < first + count; ++i) save_rw(i);
    assert(!__wine_ps5_batch_end());
    fault_recycling = 0;
    assert(!pc5_defer_capture && !pc5_store.pending);
}

static unsigned slot_of(unsigned i)
{
    uint32_t *link = pc5_store_find(address[i]);
    assert(link && *link && pc5_record(*link)->length == LEN);
    return pc5_record(*link)->first - 1;
}

static void discard(unsigned i)
{
    assert(closed[i] && !__wine_ps5_drop_rw((void *)address[i]));
    closed[i] = 0;
}

static void finish_test(void)
{
    for (unsigned i = 0; i < N; ++i) if (closed[i]) load_rw(i);
    assert(!pc5_aio.pending && !pc5_store.pending && !pc5_store.disk.used);
    assert(!pc5_store.disk.reserved);
    check_counts(0, 0);
    empty();
}

static void no_pulse(void)
{
    enum { TOTAL = 3000, LIVE = 144 };
    begin_test();
    paused = 3;
    submit_run(4, 2);
    submit_run(6, 2);
    assert(pc5_aio.pending == 2);
    unsigned before = write_calls, before_polls = polls, captures = staged;
    uint64_t bytes = private_write_bytes;
    uint64_t flushed = pc5_defer_stats.flushed, singles = pc5_defer_stats.singles;
    /* More live pages than fit in the two banks. Restore every earlier
     * generation before reusing its address and changing the pattern. */
    for (unsigned n = 0; n < TOTAL; ++n) {
        unsigned i = 8 + n % LIVE;
        if (n >= LIVE) load_rw(i);
        source[i][21] ^= 0x65;
        source[i][LEN - 1] = (unsigned char)(n / LIVE);
        exchange_pages(i, 1, 1);
        assert(pc5_aio.pending == 2 && polls == before_polls);
    }
    unsigned calls = write_calls - before;
    uint64_t pages = (private_write_bytes - bytes) / LEN;
    assert(staged - captures == TOTAL);
    assert(pages >= TOTAL - 2 * 64 && pages <= TOTAL && calls && calls <= TOTAL / 32);
    assert(pages <= (uint64_t)calls * 64);
    assert(pc5_defer_stats.flushed == flushed + pages && pc5_defer_stats.singles == singles);
    assert(!pc5_aio.completed && !pc5_aio.fallbacks);
    paused = 0;
    assert(!__wine_ps5_swap_poll() && pc5_aio.completed == 2);
    finish_test();
    printf("Deferred write: %u x 16 KiB, two busy AIO IDs, no pulse, %u synchronous writes for %llu pages\n",
           TOTAL, calls, (unsigned long long)pages);
}

static void visibility_and_reuse(void)
{
    begin_test();
    unsigned before = write_calls, reads = read_calls;
    for (unsigned i = 4; i < 68; i += 8) exchange_pages(i, 8, 2);
    assert(write_calls == before && !pc5_aio.pending);
    check_counts(64, 0);
    unsigned old = slot_of(9);
    deny_read = 1;
    load_rw(6);
    discard(9);
    assert(!pc5_disk_is_free(&pc5_store.disk, old));
    check_counts(62, 2);
    source[9][17] ^= 0x3d;
    save_rw(9); /* An ordinary direct save must not consume the old slot. */
    assert(slot_of(9) != old && !pc5_disk_is_free(&pc5_store.disk, old));
    assert(write_calls == before + 1);
    paused = 1;
    assert(pump() == 1 && pc5_aio.pending == 1 && requests[0]->nbyte == 64 * LEN);
    assert(flight(0) == &pc5_banks[3] || flight(0) == &pc5_banks[4]);
    assert(flight(0)->writing == UINT64_MAX);
    pthread_mutex_t vm = PTHREAD_MUTEX_INITIALIZER;
    assert(!pthread_mutex_lock(&vm));
    assert(!__wine_ps5_fault_read((void *)address[5], &vm));
    load_rw(5);
    assert(!pthread_mutex_unlock(&vm));
    assert(!pthread_mutex_destroy(&vm));
    assert(read_calls == reads && write_calls == before + 1);
    check_counts(61, 3);
    deny_read = 0;
    paused = 0;
    failed_poll = 1;
    assert(__wine_ps5_swap_poll() == 1 && !pc5_disk_is_free(&pc5_store.disk, old));
    failed_poll = 0;
    assert(!__wine_ps5_swap_poll() && pc5_disk_is_free(&pc5_store.disk, old));
    assert(pc5_aio.completed == 1 && pc5_aio.retired == 3);
    check_counts(0, 0);
    finish_test();
}

static void failed_completion(int abort_request)
{
    begin_test();
    for (unsigned i = 4; i < 68; ++i) exchange_pages(i, 1, 1);
    assert(pump() == 1);
    discard(10);
    aborted = abort_request;
    partial = !abort_request;
    assert(!__wine_ps5_swap_poll() && !pc5_aio.completed);
    check_fault_isolated();
    assert(flight(0)->failed && !flight(0)->writing && pc5_aio.retired == 1);
    check_counts(63, 0);
    partial = aborted = 0;
    struct pc5_stage_bank *old = flight(0);
    unsigned before = write_calls;
    exchange_pages(68, 8, 2);
    assert(pump() && pc5_aio.pending == 1 && requests[0]->nbyte == 8 * LEN);
    assert(flight(0) != old && old->failed && old->mask && !old->writing);
    assert(!__wine_ps5_swap_poll() && pc5_aio.completed == 1 && write_calls == before);
    /* Even the successfully written prefix still belongs to this bank. */
    deny_read = 1;
    for (unsigned i = 4; i < 68; ++i) if (closed[i]) load_rw(i);
    deny_read = 0;
    finish_test();
}

static void small_batches(void)
{
    begin_test();
    unsigned before = write_calls;
    /* An aborted capture retains the original mapping and cannot add a
     * bit to the published prefix. The next capture can use its slot. */
    fail_spill = 4;
    fault_recycling = 1;
    __wine_ps5_batch_begin();
    assert(__wine_ps5_save_rw((void *)address[4]) == -1 && !closed[4]);
    assert(!__wine_ps5_batch_end());
    fault_recycling = 0;
    fail_spill = -1;
    check_counts(0, 0);
    exchange_pages(4, 8, 2);
    assert(pump() == 1 && requests[0]->nbyte == 8 * LEN);
    assert(!__wine_ps5_swap_poll());
    exchange_pages(12, 1, 1);
    usleep(25000);
    assert(pump() == 1 && requests[0]->nbyte == LEN);
    assert(!__wine_ps5_swap_poll());
    assert(write_calls == before && pc5_aio.completed == 2 && pc5_aio.bytes == 9 * LEN);
    finish_test();
}

static void failed_flush(int hard_error)
{
    begin_test();
    for (unsigned i = 4; i < 132; ++i) exchange_pages(i, 1, 1);
    check_counts(128, 0);
    unsigned before = write_calls;
    fail_write = hard_error;
    if (!hard_error) short_call = write_calls + 1;
    fault_recycling = 1;
    __wine_ps5_batch_begin();
    int saved = __wine_ps5_save_rw((void *)address[132]);
    int status = __wine_ps5_batch_end();
    fault_recycling = fail_write = short_call = 0;
    assert(!saved && !status && closed[132] && write_calls == before + 2);
    assert(!!pc5_store.pending == hard_error);
    assert(pc5_banks[3].failed || pc5_banks[4].failed);
    deny_read = 1;
    for (unsigned i = 4; i < 132; ++i) load_rw(i);
    deny_read = 0;
    finish_test();
}

static void failed_submit(void)
{
    begin_test();
    unsigned before = write_calls;
    exchange_pages(4, 8, 2);
    discard(6);
    check_counts(7, 1);
    refused = 1;
    assert(!pump());
    refused = 0;
    check_fault_isolated();
    assert(!pc5_aio.pending && !pc5_aio.submitted && write_calls == before);
    assert(pc5_banks[3].failed && !pc5_banks[3].writing);
    check_counts(7, 0);
    exchange_pages(12, 8, 2);
    assert(pump() && pc5_aio.pending == 1 && flight(0) == &pc5_banks[4]);
    assert(!__wine_ps5_swap_poll() && pc5_aio.completed == 1 && write_calls == before);
    assert(pc5_banks[3].failed && pc5_banks[3].mask && !pc5_banks[3].writing);
    deny_read = 1;
    for (unsigned i = 4; i < 12; ++i) if (closed[i]) load_rw(i);
    deny_read = 0;
    finish_test();
}

static void discard_during_submit(void)
{
    deferred_unlock();
    for (unsigned i = 4; i < 12; ++i) discard(i);
    load_rw(3);
    /* All original addresses have gone away. The kernel can still use
     * the descriptor and the entire submitted range until deletion. */
    assert(!pc5_store_active() && pc5_swap_fd >= 0 && pc5_store.disk.used == 8);
    check_counts(0, 8);
    assert(!pc5_banks[3].active && !pc5_banks[3].mask && pc5_banks[3].writing == 255);
}

static void retire_empty_bank(int fail)
{
    begin_test();
    exchange_pages(4, 8, 2);
    refused = fail;
    int posted = __wine_ps5_deferred_pump(discard_during_submit, deferred_lock);
    refused = 0;
    assert(!unlocked && posted == !fail);
    if (!fail) {
        assert(pc5_aio.pending == 1 && pc5_swap_fd >= 0);
        failed_poll = 1;
        assert(__wine_ps5_swap_poll() == 1 && pc5_swap_fd >= 0 && pc5_store.disk.used == 8);
        failed_poll = 0;
        assert(!__wine_ps5_swap_poll() && pc5_aio.retired == 8 && pc5_aio.completed == 1);
    } else {
        check_fault_isolated();
        assert(!pc5_aio.pending && !pc5_banks[3].failed && !pc5_banks[3].writing);
    }
    finish_test();
}

static void gpu_pumps_deferred(void)
{
    begin_test();
    unsigned stage = pc5_stage, before = write_calls;
    exchange_pages(4, 8, 2);
    paused = 3;
    submit_run(12, 8);
    assert(pc5_aio.pending == 2 && pc5_aio.jobs[0].bank == 3 && pc5_aio.jobs[1].bank == stage);
    assert(!pump() && write_calls == before);
    check_counts(16, 0);
    paused = 1;
    assert(__wine_ps5_swap_poll() == 1 && !flight(1)->writing && flight(0)->writing);
    deny_read = 1;
    load_rw(4);
    deny_read = paused = 0;
    assert(!__wine_ps5_swap_poll() && pc5_aio.retired == 1 && pc5_aio.bytes == 16 * LEN);
    finish_test();
}

static void nested_exchange_unlock(void)
{
    assert(pc5_batch.writing == 0xff && !unlocked);
    unlocked = 1;
    /* A mandatory exchange arriving during the regular submit must use
     * independent storage. The GPU writer still owns all eight slots. */
    void *original = pc5_batch.pages[0];
    exchange_pages(20, 1, 1);
    assert(original == pc5_batch.pages[0] && pc5_batch.writing == 0xff);
}

static void gpu_lending(void)
{
    begin_test();
    unsigned before = write_calls, stage = pc5_stage;
    __wine_ps5_batch_begin();
    save_rw(4);
    /* Lending physical offsets in the middle of a GPU batch changes
     * recycling, but must never change the batch's destination. */
    fault_recycling = 1;
    for (unsigned i = 5; i < 10; ++i) save_rw(i);
    fault_recycling = 0;
    save_rw(10); save_rw(11);
    assert(!pc5_defer_capture && pc5_batch.mask == 0xff);
    assert(!__wine_ps5_batch_gpu(nested_exchange_unlock, enter_vm));
    assert(!unlocked && pc5_aio.pending == 1 && pc5_aio.jobs[0].bank == stage);
    assert(requests[0]->nbyte == 8 * LEN && write_calls == before);
    check_counts(9, 0);
    assert(!__wine_ps5_swap_poll());
    deny_read = 1;
    load_rw(20);
    deny_read = 0;
    finish_test();
}

static void interleaved_writers(void)
{
    begin_test();
    paused = 3;
    submit_run(4, 2);
    submit_run(6, 2);
    assert(pc5_aio.pending == 2);
    unsigned before = write_calls;
    uint64_t flushes = pc5_defer_stats.flushes, breaks = pc5_defer_stats.breaks;
    unsigned adjacent = 0;
    for (unsigned i = 0; i < 64; ++i) {
        exchange_pages(8 + i, 1, 1);
        submit_run(72 + i, 1);
        if (slot_of(8 + i) == slot_of(8) + i) ++adjacent;
    }
    printf("Mixed CPU/GPU: 64 exchanges, contiguous=%u, locked flushes=%llu, breaks=%llu, writes=%u\n",
           adjacent, (unsigned long long)(pc5_defer_stats.flushes - flushes),
           (unsigned long long)(pc5_defer_stats.breaks - breaks), write_calls - before);
    assert(adjacent == 64 && write_calls == before + 64);
    assert(pc5_defer_stats.flushes == flushes && pc5_defer_stats.breaks == breaks);
    assert(!pc5_store.disk.reserved && pc5_aio.pending == 2);
    paused = 0;
    assert(!__wine_ps5_swap_poll());
    assert(pump() && requests[0]->nbyte == 64 * LEN);
    assert(!__wine_ps5_swap_poll());
    finish_test();
}

/* Exercise every start alignment with a real occupied neighbour.
 * Releasing the range must restore all 2-64 slot indices exactly. */
static void reserve_boundaries(void)
{
    static struct pc5_disk_list d, before;
    static struct pc5_stage_bank b;
    for (unsigned offset = 0; offset < 32; ++offset) {
        for (unsigned available = 1; available < 64; ++available) {
            memset(&d, 0, sizeof(d));
            d.high = d.used = 256;
            b.base = 31 + offset;
            b.writing = b.mask = 1;
            for (unsigned i = 0; i < available; ++i) pc5_disk_put(&d, b.base + 2 + i);
            /* Exercise pair and run indices on both sides of the lease. */
            for (unsigned i = 160; i < 256; ++i) pc5_disk_put(&d, i + 1);
            before = d;
            pc5_disk_reserve(&d, &b);
            assert(d.reserved == available && b.reserve_first == b.base + 1);
            assert(b.reserve_end == b.reserve_first + available && d.used == before.used);
            assert(pc5_disk_holes(&d) == 96 && d.hint == before.hint);
            for (unsigned i = 0; i < available; ++i)
                assert(!pc5_disk_is_free(&d, b.base + 1 + i));
            pc5_disk_unreserve(&d, &b);
            assert(!b.reserve_end && !b.reserve_first && !memcmp(&d, &before, sizeof(d)));
        }
    }
}

static void reserve_holes(void)
{
    begin_test();
    struct pc5_disk_list *d = &pc5_store.disk;
    /* Slots 1..31 and 96 are modelled live. Slots 32..95 are free. */
    d->high = d->used = 97;
    for (unsigned i = 32; i < 96; ++i) pc5_disk_put(d, i + 1);
    pc5_window.base = 32;
    pc5_window.valid = 255;
    pc5_lane[0].base = 91;
    pc5_lane[0].valid = 255;
    pc5_lane_active = 1;
    exchange_pages(4, 1, 1);
    assert(slot_of(4) == 32 && d->reserved == 63 && !d->hint && !d->any.root && !d->pair.root);
    assert(!pc5_window.valid && pc5_lane[0].valid == 224);
    pc5_lane[0].valid = pc5_lane_active = 0;
    assert(pc5_slot_busy(95) && !pc5_slot_busy(96));
    unsigned reads = read_calls;
    assert(pc5_disk_read(95, restored[0]) && read_calls == reads);
    /* A real adjacent write is allowed beyond the reserved suffix. */
    save_rw(5);
    assert(slot_of(5) == 97 && d->reserved == 63);
    pc5_window.last = 97;
    pc5_window.direction = -1;
    pc5_window.streak = 2;
    assert(pc5_read_span(96) == 1);
    pc5_window.last = 97;
    assert(!pc5_disk_read(96, restored[0]) && read_calls == reads + 1);
    assert(!pc5_window.valid);
    discard(4);
    assert(!d->reserved && pc5_disk_pick(&d->pair) == 1 && !pc5_slot_busy(95));
    d->used -= 32; /* Remove the synthetic live positions. */
    finish_test();
}

static void last_position(void)
{
    begin_test();
    struct pc5_disk_list *d = &pc5_store.disk;
    d->high = d->used = PC5_STORE_DISK - 2;
    exchange_pages(4, 1, 1);
    assert(d->high == PC5_STORE_DISK && d->reserved == 1 && d->used == PC5_STORE_DISK - 1);
    assert(slot_of(4) == PC5_STORE_DISK - 2 && pc5_slot_busy(PC5_STORE_DISK - 1));
    /* A different writer has priority over the speculative final slot.
     * It cannot take the live one even when the file is completely full. */
    assert(pc5_disk_take(d) == PC5_STORE_DISK && !d->reserved);
    assert(!pc5_disk_take(d) && d->used == PC5_STORE_DISK);
    assert(!pc5_defer_room(&pc5_banks[3]));
    pc5_disk_put(d, PC5_STORE_DISK);
    assert(pc5_defer_room(&pc5_banks[3]));
    exchange_pages(5, 1, 1);
    assert(slot_of(5) == PC5_STORE_DISK - 1 && !pc5_disk_take(d));
    d->used -= PC5_STORE_DISK - 3;
    finish_test();
}

static void nonraw_lease(void)
{
    begin_test();
    struct pc5_disk_list *d = &pc5_store.disk;
    exchange_pages(4, 1, 1);
    assert(d->reserved == 63 && d->used == 2);
    /* Packed pages and zero pages leave the contiguous prefix intact. */
    for (unsigned i = 5; i < 7; ++i) {
        memset(source[i], i == 5 ? 0 : 0x37, LEN);
        exchange_pages(i, 1, 1);
        assert(d->reserved == 63 && d->used == 2);
        load_rw(i);
        for (unsigned j = 0; j < LEN; ++j) source[i][j] = (unsigned char)(j * 29 + i);
    }
    save_rw(7);
    exchange_pages(5, 1, 1);
    assert(slot_of(5) == slot_of(4) + 1 && slot_of(7) == slot_of(4) + 64);
    assert(d->reserved == 62 && d->used == 4);
    fail_spill = 6;
    fault_recycling = 1;
    __wine_ps5_batch_begin();
    assert(__wine_ps5_save_rw((void *)address[6]) == -1 && !closed[6]);
    assert(!__wine_ps5_batch_end());
    fault_recycling = 0;
    fail_spill = -1;
    assert(!d->reserved && d->used == 4 && pc5_disk_holes(d) == 62);
    assert(pc5_disk_is_free(d, slot_of(5) + 1));
    finish_test();
}

static void capture_during_post(void)
{
    deferred_unlock();
    assert(!pc5_store.disk.reserved && pc5_banks[3].writing == 255);
    exchange_pages(12, 1, 1);
    assert(pc5_store.disk.reserved);
}

static void fault_with_lease(int shutdown)
{
    begin_test();
    exchange_pages(4, 8, 2);
    if (shutdown) {
        assert(!__wine_ps5_swap_stop());
        assert(!pc5_defer_ready && pc5_aio.disabled && !pc5_store.disk.reserved);
    } else {
        refused = 1;
        assert(!__wine_ps5_deferred_pump(capture_during_post, deferred_lock));
        refused = 0;
        check_fault_isolated();
        assert(pc5_banks[3].failed && pc5_banks[3].mask == 255);
        assert(pc5_banks[4].active && pc5_banks[4].mask == 1 && pc5_store.disk.reserved);
        unsigned before = write_calls;
        exchange_pages(13, 7, 1);
        assert(pump() && pc5_aio.pending == 1 && flight(0) == &pc5_banks[4]);
        assert(requests[0]->nbyte == 8 * LEN && !pc5_store.disk.reserved);
        assert(!__wine_ps5_swap_poll() && pc5_aio.completed == 1 && write_calls == before);
    }
    assert(!pc5_banks[3].reserve_end && !pc5_banks[4].reserve_end);
    deny_read = 1;
    for (unsigned i = 4; i < 12; ++i) load_rw(i);
    deny_read = 0;
    finish_test();
}

static void demand_fragmentation(void)
{
    enum { HIGH = 66948, HOLES = 20724, PAGES = 128, LOOPS = 16 };
    begin_test();
    paused = 3;
    submit_run(4, 2);
    submit_run(6, 2);
    assert(pc5_aio.pending == 2);
    struct pc5_disk_list *d = &pc5_store.disk;
    d->high = d->used = HIGH;
    /* Model one measured high-water mark and hole count. The ordering
     * is synthetic: earlier eight-page runs, later 15-page runs, an
     * occupied tail and scattered holes elsewhere. */
    for (unsigned i = 0; i < 128; ++i)
        for (unsigned j = 0; j < 8; ++j) pc5_disk_put(d, 512 + i * 16 + j + 1);
    for (unsigned i = 0; i < 16; ++i)
        for (unsigned j = 0; j < 15; ++j) pc5_disk_put(d, 4095 + i * 64 + j + 1);
    for (unsigned i = 0; i < HOLES - 128 * 8 - 16 * 15 - 1; ++i)
        pc5_disk_put(d, 8192 + i * 2 + 1);
    pc5_disk_put(d, HIGH - 2);
    assert(pc5_disk_holes(d) == HOLES && !pc5_disk_can_extend(d));
    unsigned before = write_calls;
    uint64_t breaks = pc5_defer_stats.breaks;
    for (unsigned pass = 0; pass < LOOPS; ++pass) {
        for (unsigned i = 8; i < 8 + PAGES; ++i) exchange_pages(i, 1, 1);
        for (unsigned i = 8; i < 8 + PAGES; ++i) load_rw(i);
    }
    printf("Deferred at high=%u holes=%u: %u captures, %u sync flushes, %llu breaks, growth=%u slots\n",
           HIGH, HOLES, LOOPS * PAGES, write_calls - before,
           (unsigned long long)(pc5_defer_stats.breaks - breaks), d->high - HIGH);
    /* The first two confirmed short writes train the policy. A third
     * short prefix was already open. Subsequent rounds reuse both full
     * ranges without any further extension or synchronous write. */
    assert(write_calls - before == 3 && pc5_defer_stats.breaks - breaks == 3);
    assert(d->high == HIGH + 128 && pc5_disk_holes(d) == HOLES + 128 && !d->reserved);
    paused = 0;
    assert(!__wine_ps5_swap_poll());
    d->used = 5;
    finish_test();
}

static void verify_longest(const struct pc5_disk_list *list, unsigned first, unsigned stop)
{
    unsigned used = 0, best = 0;
    for (unsigned i = first; i < stop; ++i) {
        if (pc5_disk_is_free(list, i)) ++used;
        else used = 0;
        if (used > best) best = used;
    }
    if (best > 64) best = 64;
    uint32_t bit = 0;
    unsigned group = pc5_disk_longest(list, &bit);
    assert(best == list->longest[0]);
    if (!best) {
        assert(group == PC5_STORE_DISK / 32);
        return;
    }
    assert(group < PC5_STORE_DISK / 32 && bit && !(bit & (bit - 1)));
    unsigned start = (group << 5) + __builtin_ctz(bit);
    assert(start >= first && start + best <= stop);
    for (unsigned i = 0; i < best; ++i) assert(pc5_disk_is_free(list, start + i));
}

static void arbitrary_runs(void)
{
    static struct pc5_disk_list slots;
    slots.high = slots.used = PC5_STORE_DISK;
    /* Run lengths straddle the 16-way tree boundaries near the end of
     * the file, with shorter full-aligned and isolated competitors. */
    for (unsigned i = 0; i < 32; ++i) {
        unsigned first = PC5_STORE_DISK - 640;
        unsigned start = first + 128 - i;
        pc5_disk_range(&slots, first, first + 32, 1);
        pc5_disk_range(&slots, PC5_STORE_DISK - 1, PC5_STORE_DISK, 1);
        for (unsigned n = 1; n <= 67; ++n) {
            pc5_disk_range(&slots, start + n - 1, start + n, 1);
            verify_longest(&slots, first, PC5_STORE_DISK);
        }
        for (unsigned n = 67; n > 0; --n) {
            pc5_disk_range(&slots, start + n - 1, start + n, 0);
            verify_longest(&slots, first, PC5_STORE_DISK);
        }
        pc5_disk_range(&slots, first, first + 32, 0);
        pc5_disk_range(&slots, PC5_STORE_DISK - 1, PC5_STORE_DISK, 0);
        verify_longest(&slots, first, PC5_STORE_DISK);
    }
    unsigned seed = 0x199503u;
    const unsigned first = 131072 - 256, end = first + 512;
    for (unsigned pass = 0; pass < 10000; ++pass) {
        seed = 1664525u * seed + 1013904223u;
        unsigned start = first + ((seed >> 9) % 448);
        unsigned n = 1 + ((seed >> 20) & 63);
        pc5_disk_range(&slots, start, start + n, seed & 1);
        verify_longest(&slots, first, end);
    }
}

static void isolated_holes(void)
{
    begin_test();
    struct pc5_disk_list *d = &pc5_store.disk;
    d->high = d->used = 32768;
    for (unsigned i = 0; i < 12000; ++i) pc5_disk_put(d, 4 + 2 * i);
    pc5_disk_put(d, d->high);
    assert(!pc5_disk_can_extend(d));
    for (unsigned pass = 0; pass < 64; ++pass) {
        exchange_pages(4, 2, 2);
        assert(!d->reserved && d->high == 32768 && slot_of(4) != slot_of(5));
        load_rw(4);
        load_rw(5);
        assert(pc5_disk_holes(d) == 12001 && d->longest[0] == 1);
    }
    /* An unaligned 64-page free strip beats an earlier aligned group
     * and the isolated tail. No new disk slots may be allocated. */
    for (unsigned i = 0; i < 32; ++i) pc5_disk_put(d, 24576 + i + 1);
    for (unsigned i = 0; i < 64; ++i) pc5_disk_put(d, 25009 + i + 1);
    exchange_pages(4, 64, 2);
    assert(slot_of(4) == 25009 && slot_of(67) == 25072 && d->high == 32768);
    assert(d->longest[0] == 32 && !d->reserved);
    assert(pump() && requests[0]->nbyte == 64 * LEN && !__wine_ps5_swap_poll());
    d->used = 65;
    finish_test();
}

static void intermittent_pressure(unsigned high, unsigned holes)
{
    enum { PAGES = 128, ROUNDS = 32 };
    begin_test();
    paused = 3;
    submit_run(4, 2);
    submit_run(6, 2);
    struct pc5_disk_list *d = &pc5_store.disk;
    d->high = d->used = high;
    for (unsigned i = 0; i < 128; ++i)
        for (unsigned j = 0; j < 10; ++j) pc5_disk_put(d, 512 + i * 16 + j + 1);
    for (unsigned i = 0; i < holes - 128 * 10; ++i) pc5_disk_put(d, 4096 + i * 2 + 1);
    assert(pc5_disk_holes(d) == holes && !pc5_disk_can_extend(d));
    uint64_t breaks = pc5_defer_stats.breaks, flushes = pc5_defer_stats.flushes;
    for (unsigned pass = 0; pass < ROUNDS; ++pass) {
        for (unsigned i = 0; i < PAGES; ++i) {
            exchange_pages(8 + i, 1, 1);
            if ((i & 15) == 7) {
                /* GPU owner has both IDs busy. It still needs a fresh
                 * slot between mandatory exchanges of the same CPU bank. */
                submit_run(140, 1);
                load_rw(140);
            }
            assert(pc5_aio.pending == 2);
        }
        for (unsigned i = 8; i < 8 + PAGES; ++i) load_rw(i);
        assert(pc5_defer_stats.breaks == breaks + 3 && d->high == high + 128);
    }
    printf("Intermittent pressure high=%u holes=%u: %u CPU captures, %u GPU, %llu forced, %llu short, +%u slots\n",
           high, holes, PAGES * ROUNDS, PAGES * ROUNDS / 16,
           (unsigned long long)(pc5_defer_stats.flushes - flushes),
           (unsigned long long)(pc5_defer_stats.breaks - breaks), d->high - high);
    assert(pc5_defer_stats.breaks == breaks + 3 && pc5_defer_stats.flushes == flushes + 3);
    assert(d->high == high + 128 && pc5_disk_holes(d) == holes + 128 && !d->reserved);
    paused = 0;
    assert(!__wine_ps5_swap_poll());
    d->used = 5;
    finish_test();
}

static void pressure_limits(void)
{
    static struct pc5_disk_list d;
    const unsigned high = 65406;
    const uint64_t t = UINT64_C(3000000000);
    d.high = high;
    d.used = high - 20330;
    d.longest[0] = 12;
    assert(!pc5_disk_can_extend(&d));
    assert(!pc5_disk_wide(&d, high, t));
    pc5_disk_feedback(&d, 10, t);
    assert(!pc5_disk_wide(&d, high, t));
    pc5_disk_feedback(&d, 11, t + PC5_WIDE_NS + 1);
    assert(!pc5_disk_wide(&d, high, t + PC5_WIDE_NS + 2));
    pc5_disk_feedback(&d, 12, t + PC5_WIDE_NS + 2);
    assert(pc5_disk_wide(&d, high, t + PC5_WIDE_NS + 3));
    /* An elapsed or reversed clock disarms the controller. A failed
     * pwrite contributes no observation, even between short successes. */
    assert(!pc5_disk_wide(&d, high, t));
    pc5_disk_feedback(&d, 1, t);
    pc5_disk_feedback(&d, 1, 0);
    pc5_disk_feedback(&d, 1, t + 1);
    assert(!pc5_disk_wide(&d, high, t + 1));
    pc5_disk_feedback(&d, 1, t + 2);
    assert(!pc5_disk_wide(&d, high, t + PC5_WIDE_NS + 3));
    pc5_disk_feedback(&d, 1, t + 3);
    pc5_disk_feedback(&d, 1, t + 4);
    assert(pc5_disk_wide(&d, high, t + 5));
    d.longest[0] = 32;
    assert(!pc5_disk_wide(&d, high, t + 5));
    d.longest[0] = 31;
    /* Count leased positions against the cap, independently of whether
     * they are included in the ordinary free-hole sample. */
    d.reserved = 63;
    assert(pc5_disk_slack(&d) == PC5_WIDE_GAPS + d.used);
    d.high = d.used + pc5_disk_budget(&d) + pc5_disk_slack(&d) - 64;
    assert(pc5_disk_wide(&d, d.high, t + 5));
    ++d.high;
    assert(!pc5_disk_wide(&d, d.high, t + 5));
    d.used = PC5_STORE_DISK / 4;
    assert(pc5_disk_slack(&d) == PC5_STORE_DISK / 16);
    d.high = d.used + pc5_disk_budget(&d) + pc5_disk_slack(&d) - 64;
    assert(pc5_disk_wide(&d, d.high, t + 5));
    ++d.high;
    assert(!pc5_disk_wide(&d, d.high, t + 5));
    d.used = PC5_STORE_DISK - 40000;
    d.high = PC5_STORE_DISK - 64;
    assert(pc5_disk_wide(&d, d.high, t + 5));
    ++d.high;
    assert(!pc5_disk_wide(&d, d.high, t + 5));
}

static void pressure_start(void)
{
    begin_test();
    struct pc5_disk_list *d = &pc5_store.disk;
    const unsigned high = 65406;
    d->high = d->used = high;
    for (unsigned i = 0; i < 20330; ++i) pc5_disk_put(d, 4096 + i * 2 + 1);
    uint64_t before = pc5_defer_stats.wide;
    /* Return an unused suffix under pressure through real
     * captures and short AIO posts. No AIO post may grant new credit. */
    uint64_t now = pc5_io_stamp();
    pc5_disk_feedback(d, 8, now);
    pc5_disk_feedback(d, 9, now);
    assert(d->wide_left == PC5_WIDE_STARTS);
    exchange_pages(4, 8, 2);
    assert(d->high == high + 64 && d->reserved == 56 && d->wide_left == PC5_WIDE_STARTS - 1);
    assert(pump() && requests[0]->nbyte == 8 * LEN && !__wine_ps5_swap_poll());
    assert(!d->reserved && d->longest[0] == 56);
    exchange_pages(12, 8, 2);
    assert(slot_of(12) == high + 8 && d->high == high + 64 && d->reserved == 48);
    assert(pump() && !__wine_ps5_swap_poll() && d->wide_left == PC5_WIDE_STARTS - 1);
    assert(pc5_defer_stats.wide == before + 1);
    d->used = 17;
    finish_test();
    assert(!d->last_forced && !d->wide_left);
}

static void credit_exhaustion(void)
{
    begin_test();
    struct pc5_disk_list *d = &pc5_store.disk;
    const unsigned high = 65406;
    d->high = d->used = high;
    for (unsigned i = 0; i < 20330; ++i) pc5_disk_put(d, 4096 + i * 2 + 1);
    uint64_t now = pc5_io_stamp(), before = pc5_defer_stats.wide;
    pc5_disk_feedback(d, 10, now);
    pc5_disk_feedback(d, 10, now);
    /* Keep just the leading pages from each posted bank in the model.
     * Reoccupy the released suffix to force the next independent start. */
    for (unsigned i = 0; i < PC5_WIDE_STARTS; ++i) {
        exchange_pages(4 + i * 8, 8, 2);
        assert(pump() && !__wine_ps5_swap_poll());
        assert(d->high == high + 64 * (i + 1) && !d->reserved);
        pc5_disk_range(d, d->high - 56, d->high, 0);
        d->used += 56;
        assert(d->wide_left == PC5_WIDE_STARTS - i - 1);
    }
    exchange_pages(100, 1, 1);
    assert(slot_of(100) < high && d->high == high + 64 * PC5_WIDE_STARTS);
    assert(pc5_defer_stats.wide == before + PC5_WIDE_STARTS);
    d->used = 2 + 8 * PC5_WIDE_STARTS;
    finish_test();
}

static pthread_mutex_t restore_gate = PTHREAD_MUTEX_INITIALIZER;
static int closing, pulse_io;
static unsigned post_handoffs;

static void restore_leave(void)
{
    assert(pulse_io && pthread_mutex_trylock(&restore_gate) == EBUSY);
    ++post_handoffs;
    deferred_unlock();
}

static void offer_restore(void)
{
    errno = EDOM;
    __wine_ps5_restore_pump(&restore_gate, &closing, &pulse_io, restore_leave, deferred_lock);
    assert(!unlocked && errno == EDOM);
}

static void check_restore_pump(void)
{
    begin_test();
    unsigned before = write_calls;
    uint64_t posted = pc5_defer_stats.fault_posts;
    exchange_pages(4, 63, 1);
    offer_restore();
    assert(!pc5_aio.pending && !post_handoffs);
    exchange_pages(67, 1, 1);
    closing = 1;
    offer_restore();
    closing = 0;
    assert(!pthread_mutex_lock(&restore_gate));
    offer_restore();
    assert(!pthread_mutex_unlock(&restore_gate));
    pc5_handoff = source[8];
    offer_restore();
    pc5_handoff = NULL;
    __wine_ps5_fault_scope((void *)address[7]);
    offer_restore();
    __wine_ps5_fault_scope(NULL);
    pulse_io = 1;
    offer_restore();
    assert(pulse_io && !post_handoffs);
    pulse_io = 0;
    paused = 3;
    offer_restore();
    assert(pc5_aio.pending == 1 && post_handoffs == 1 && !pulse_io);
    assert(pc5_defer_stats.fault_posts == posted + 1 && requests[0]->nbyte == 64 * LEN);
    exchange_pages(68, 64, 1);
    uint64_t samples = pc5_defer_stats.fault_polls;
    tick_count = 3;
    tick = 0;
    ticks[0] = ticks[1] = ticks[2] = pc5_aio.jobs[0].start / 1000 + 100;
    offer_restore(); /* one poll and one clock read inside the device check */
    offer_restore(); /* no second poll during the same clock tick */
    assert(tick == 3 && pc5_defer_stats.fault_polls == samples + 1);
    tick_count = 0;
    assert(pc5_aio.pending == 1 && post_handoffs == 1 && write_calls == before);
    discard(6);
    load_rw(7);
    check_counts(126, 2); /* The seed page was already written synchronously. */
    paused = 0;
    usleep(3000);
    offer_restore();
    assert(pc5_aio.pending == 1 && pc5_aio.completed == 1 && post_handoffs == 2);
    assert(pc5_defer_stats.fault_posts == posted + 2 && !pulse_io && write_calls == before);
    partial = 1;
    assert(!__wine_ps5_swap_poll());
    check_fault_isolated();
    partial = 0;
    finish_test();
    begin_test();
    exchange_pages(4, 64, 2);
    refused = 1;
    offer_restore();
    refused = 0;
    check_fault_isolated();
    assert(!pc5_aio.pending && !pulse_io && post_handoffs == 3);
    exchange_pages(68, 64, 2);
    offer_restore();
    assert(pc5_aio.pending == 1 && post_handoffs == 4 && !pulse_io && flight(0) == &pc5_banks[4]);
    assert(!__wine_ps5_swap_poll() && pc5_aio.completed == 1 && pc5_aio.bytes == 64 * LEN);
    finish_test();
    puts("Restore pump: 128 pages, 2 submissions, no sync flush, saturated device and failed submissions passed");
}

/* A normal title pulse can run between two read faults. A second
 * submission used to leave no CPU bank available for the next donor,
 * even when the first I/O had reached terminal status but not deletion. */
static void cross_pump_banks(unsigned initial, unsigned more, unsigned terminal_only)
{
    begin_test();
    unsigned old = write_calls;
    uint64_t blocked = pc5_defer_stats.blocked, singles = pc5_defer_stats.singles;
    uint64_t flushes = pc5_defer_stats.flushes, flushed = pc5_defer_stats.flushed;
    paused = 3;
    exchange_pages(4, 64, 2);
    offer_restore();
    assert(pc5_aio.pending == 1 && requests[0]->nbyte == 64 * LEN);
    exchange_pages(68, initial, 1);
    if (terminal_only) {
        /* Observe a completed request before any delete. A failed
         * delete now irrevocably consumes the right to use its ID. */
        int status = -1;
        paused = 0;
        assert(!sceKernelAioPollRequest(pc5_aio.jobs[0].id, &status));
        pc5_aio.jobs[0].terminal = status & ~PC5_AIO_NOTIFIED;
        assert(pc5_aio.jobs[0].terminal == PC5_AIO_COMPLETE && pc5_aio.pending == 1);
    } else assert(__wine_ps5_swap_poll() == 1);
    int second = pump();
    exchange_pages(68 + initial, more, 2);
    unsigned sync = write_calls - old;
    unsigned full = initial + more > 64;
    printf("CPU leases: first=64 second=%u extra=%u terminal=%u pending=%u singles=%llu blocked=%llu sync=%u\n",
           initial, more, terminal_only, pc5_aio.pending,
           (unsigned long long)(pc5_defer_stats.singles - singles),
           (unsigned long long)(pc5_defer_stats.blocked - blocked), sync);
    assert(!second && pc5_aio.pending == 1);
    assert(pc5_defer_stats.blocked == blocked && pc5_defer_stats.singles == singles);
    assert(sync == full && pc5_defer_stats.flushes == flushes + full);
    assert(pc5_defer_stats.flushed == flushed + full * 64);
    if (full) assert(last_write == 64 * LEN);
    /* Reads and drops must not return submitted offsets early. */
    unsigned retired_a = slot_of(6), retired_b = slot_of(7);
    discard(6);
    load_rw(7);
    assert(!pc5_disk_is_free(&pc5_store.disk, retired_a) && !pc5_disk_is_free(&pc5_store.disk, retired_b));
    paused = 0;
    assert(!__wine_ps5_swap_poll());
    assert(pc5_aio.retired == 2);
    assert(pc5_disk_is_free(&pc5_store.disk, retired_a) && pc5_disk_is_free(&pc5_store.disk, retired_b));
    /* No extra fault, timeout or new write is needed after retirement. */
    assert(pc5_aio.completed == 1 && pump() && pc5_aio.pending == 1);
    assert(requests[0]->nbyte == (initial + more - 64 * full) * LEN);
    assert(!__wine_ps5_swap_poll() && pc5_aio.completed == 2);
    assert(pc5_aio.bytes == (64 + initial + more - 64 * full) * LEN);
    assert(write_calls == old + sync);
    finish_test();
}

int main(void)
{
    char directory[] = "/tmp/pc5-deferred-XXXXXX";
    assert(mkdtemp(directory));
    assert(snprintf(name, sizeof(name), "%s/pages", directory) > 0);
    for (unsigned i = 0; i < N; ++i) {
        address[i] = UINT64_C(0x230000000) + i * LEN;
        for (unsigned j = 0; j < LEN; ++j) source[i][j] = (unsigned char)(j * 29 + i);
    }
    alarm(30);
    no_pulse();
    visibility_and_reuse();
    small_batches();
    failed_completion(0);
    failed_completion(1);
    failed_flush(0);
    failed_flush(1);
    failed_submit();
    retire_empty_bank(0);
    retire_empty_bank(1);
    gpu_pumps_deferred();
    gpu_lending();
    interleaved_writers();
    reserve_boundaries();
    reserve_holes();
    last_position();
    nonraw_lease();
    arbitrary_runs();
    isolated_holes();
    demand_fragmentation();
    intermittent_pressure(65406, 20330);
    intermittent_pressure(154997, 74273);
    pressure_limits();
    pressure_start();
    credit_exhaustion();
    check_restore_pump();
    cross_pump_banks(8, 56, 0);
    cross_pump_banks(8, 56, 1);
    cross_pump_banks(64, 24, 0);
    fault_with_lease(0);
    fault_with_lease(1);
    alarm(0);
    assert(submits == deletes && !duplicate_copies);
    assert(!rmdir(directory));
    puts("Deferred write: visibility, reuse, short and failed writes, GPU lending and nested fault passed");
    return 0;
}
