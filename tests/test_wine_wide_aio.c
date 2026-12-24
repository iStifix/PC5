/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Use the real private store, named only until open, and retain the exact
 * requests lent by Wine. Complete writes out of order at poll time. */
#define PC5_TEST_WIDE_AIO 1
#define PC5_TEST_AIO_PAIRS 1
#define PC5_TEST_SWAP_AIO 1
#define PC5_TEST_DEFERRED_WRITE 1
#define PC5_TEST_PARALLEL_READ 1
#define main wide_private_store_suite
#include "test_wine_private_store.c"
#undef main
#include <sys/wait.h>

#ifdef PC5_TEST_AIO_WAIT
enum { NORMAL = 11 };
static unsigned wait_calls, polls_at_wait, after_wait, consume_on_wait, change_wait_id;
static int wait_rc;
#else
enum { NORMAL = 9 };
#endif
_Static_assert(PC5_AIO_DEPTH == 8 && PC5_NORMAL_BANKS == (int)NORMAL && PC5_DEFER_BANKS == 2,
               "exercise the full production queue");

enum { ALL = 255, WIDTH = PC5_AIO_DEPTH };
/* Neither the order nor the numerical magnitude of an ID encodes a job
 * slot. A retired slot gets the same ID again on its next submission. */
static const int ids[WIDTH] = {31, 0, 900, 7, 128, 2, 81, 15};
static struct pc5_aio_request *in_flight[WIDTH];
static unsigned live, terminal, ready, unlocked, short_mask, abort_mask;
static unsigned vector_polls, vector_deletes, single_polls, single_deletes;
static unsigned poll_mask, delete_mask, uncertain;
static int poll_error, delete_error, refuse;
static unsigned refuse_scratch, corrupt_scratch;

#ifdef PC5_TEST_AIO_MULTI
static unsigned many_calls, one_calls, scratch_calls, during_submit;
static int scalar_poll_error;
static int multi_fault;
enum { MULTI_OK, MULTI_EMPTY, MULTI_PARTIAL, MULTI_DUPLICATE, MULTI_BUSY, MULTI_MISSING };
static struct pc5_aio_request *borrowed;
static struct pc5_aio_request image[2];

static void check_borrowed(void)
{
    if (!borrowed) return;
    for (unsigned j = 0; j < 2; ++j) {
        const struct pc5_aio_request *q = borrowed + j;
        assert(q->fd == image[j].fd && q->offset == image[j].offset && q->nbyte == image[j].nbyte);
        assert(q->buf == image[j].buf && q->result == image[j].result);
    }
}

int sceKernelAioSubmitWriteCommandsMultiple(struct pc5_aio_request *req, int count,
                                            int priority, int *out)
{
    assert(req && count == 2 && priority == 2 && out && out[0] == -1 && out[1] == -1);
    assert(req[0].fd == req[1].fd && req[0].buf != req[1].buf && req[0].result != req[1].result);
    struct stat st;
    assert(!fstat(req[0].fd, &st) && !st.st_nlink);
    unsigned scratch = req[0].fd != pc5_swap_fd;
    if (scratch) {
        ++scratch_calls;
        assert(!unlocked && !pc5_aio.pending && !pc5_pairs.multi_enabled);
    } else {
        ++many_calls;
        assert(unlocked && !pc5_pairs.queued && pc5_pairs.multi_enabled);
        check_borrowed();
        assert(!borrowed || borrowed != req);
    }
    unsigned free_slots = ALL & ~live;
    unsigned slots[2];
    for (unsigned i = 0; i < 2; ++i) {
        struct pc5_aio_request *q = req + i;
        assert(q->result && !((uintptr_t)q->buf % LEN) && q->offset >= 0 && !(q->offset % LEN));
        assert(free_slots && q->nbyte && !(q->nbyte % LEN) && q->nbyte <= 64 * LEN);
        slots[i] = (unsigned)__builtin_ctz(free_slots);
        free_slots &= free_slots - 1;
        if (scratch) {
            assert(q->nbyte == LEN && q->offset == (off_t)i * LEN);
            assert(q->buf == pc5_pairs.data + i * LEN);
        } else {
            unsigned bank;
            for (bank = 0; bank < PC5_NORMAL_BANKS; ++bank)
                if (pc5_banks[bank].pages[0] == q->buf) break;
            assert(bank < PC5_NORMAL_BANKS && bank != pc5_stage);
            const struct pc5_stage_bank *b = pc5_banks + bank;
            assert(b->writing && b->mask && !b->active && b->base * (off_t)LEN == q->offset);
            assert(q->nbyte == (size_t)__builtin_popcountll(b->writing) * LEN);
        }
        for (unsigned k = 0; k < WIDTH; ++k) {
            const struct pc5_aio_request *other = in_flight[k];
            if (!other) continue;
            assert(other != q && other->result != q->result && other->buf != q->buf);
            assert(other->fd != q->fd || other->offset + (off_t)other->nbyte <= q->offset ||
                   q->offset + (off_t)q->nbyte <= other->offset);
        }
    }
    assert(req[0].offset + (off_t)req[0].nbyte <= req[1].offset ||
           req[1].offset + (off_t)req[1].nbyte <= req[0].offset);
    if (during_submit && !scratch) {
        /* Both buffers must be visible while the VM is unlocked, even
         * before a kernel ID has been written back. */
        deny_read = 1;
        load_rw(32);
        load_rw(36);
        deny_read = 0;
        during_submit = 0;
    }
    if (multi_fault == MULTI_EMPTY) return -114;
    out[0] = ids[slots[0]];
    if (multi_fault == MULTI_PARTIAL) return -115;
    if (multi_fault == MULTI_MISSING) return 0;
    if (multi_fault == MULTI_DUPLICATE) { out[1] = out[0]; return 0; }
    if (multi_fault == MULTI_BUSY) {
        assert(live & 1);
        out[1] = ids[0];
        return 0;
    }
    out[1] = ids[slots[1]];
    for (unsigned i = 0; i < 2; ++i) {
        live |= 1u << slots[i];
        in_flight[slots[i]] = req + i;
    }
    if (!scratch && !borrowed) {
        borrowed = req;
        image[0] = req[0];
        image[1] = req[1];
    }
    return 0;
}
#endif

static unsigned lookup_id(int id)
{
    for (unsigned i = 0; i < WIDTH; ++i)
        if (id == ids[i]) {
            /* Any stale access after delete (including retries on error)
             * would now act on a request owned by another caller. */
            assert((live & (1u << i)) && in_flight[i]);
            return i;
        }
    abort();
}

int sceKernelAioSubmitWriteCommands(struct pc5_aio_request *q, int count, int priority, int *id)
{
#ifdef PC5_TEST_AIO_MULTI
    ++one_calls;
#endif
    assert(count == 1 && priority == 2 && *id == -1 && q->result);
    assert(q->nbyte && !(q->nbyte % LEN) && q->nbyte <= 64 * LEN);
    assert(!((uintptr_t)q->buf % LEN) && !(q->offset % LEN) && q->offset >= 0);
    struct stat st;
    assert(!fstat(q->fd, &st) && !st.st_nlink);
    unsigned i = 0;
    if (q->fd == pc5_swap_fd) {
        assert(unlocked && q->nbyte >= 2 * LEN);
        while (i < WIDTH && q != &pc5_aio.jobs[i].request) ++i;
        assert(i < WIDTH && pc5_aio.jobs[i].bank < PC5_STAGE_BANKS);
        struct pc5_stage_bank *b = &pc5_banks[pc5_aio.jobs[i].bank];
        assert(q->buf == b->pages[0] && b->writing && q->offset == (off_t)b->base * LEN);
#ifdef PC5_TEST_AIO_MULTI
        if (multi_fault == MULTI_BUSY && (pc5_pairs.multi_checking || pc5_pairs.multi_done)) {
            assert(in_flight[1] && in_flight[1]->fd != q->fd);
            *id = ids[1]; /* A still-live scratch ID, including zero. */
            return 0;
        }
#endif
        if (refuse) {
#ifdef PC5_TEST_AIO_WAIT
            if (refuse == 2) *id = 6000; /* Error with an ambiguous lease. */
#endif
            return -91;
        }
    } else {
        assert(!unlocked);
        while (i < WIDTH && in_flight[i]) ++i;
        if (i == refuse_scratch) return -103;
    }
    assert(i < WIDTH && !in_flight[i] && !(live & (1u << i)));
    for (unsigned k = 0; k < WIDTH; ++k) {
        struct pc5_aio_request *other = in_flight[k];
        if (!other) continue;
        assert(q != other && q->buf != other->buf && q->result != other->result);
        assert(q->fd != other->fd || q->offset + (off_t)q->nbyte <= other->offset ||
               other->offset + (off_t)other->nbyte <= q->offset);
    }
    in_flight[i] = q;
    live |= 1u << i;
    *id = ids[i];
    return 0;
}

static int observe(unsigned i)
{
    unsigned bit = 1u << i;
    struct pc5_aio_request *q = in_flight[i];
    if (!(ready & bit)) return (i & 1) ? 1 : 2;
    if (!(terminal & bit)) {
        ssize_t n = -1;
        if (!(bit & abort_mask)) {
            size_t bytes = q->nbyte - ((short_mask & bit) ? 31 : 0);
            n = pwrite(q->fd, q->buf, bytes, q->offset);
            assert(n == (ssize_t)bytes);
            if (q->fd != pc5_swap_fd && ((corrupt_scratch == 1 && i == WIDTH - 1) ||
                                         (corrupt_scratch == 2 && i == 1))) {
                unsigned char b = ((unsigned char *)q->buf)[bytes - 1] ^ 0x40;
                assert(pwrite(q->fd, &b, 1, q->offset + n - 1) == 1);
            }
        }
        q->result->value = n;
        q->result->state = (abort_mask & bit) ? PC5_AIO_ABORT : PC5_AIO_COMPLETE;
        terminal |= bit;
    }
    return q->result->state | PC5_AIO_NOTIFIED;
}

static int consume(unsigned i)
{
    unsigned bit = 1u << i;
    assert((live & terminal & bit) && in_flight[i]);
    in_flight[i] = NULL;
    live &= ~bit;
    terminal &= ~bit;
    return uncertain & bit ? -97 : 0;
}

int sceKernelAioPollRequest(int id, int *state)
{
    ++single_polls;
#ifdef PC5_TEST_AIO_MULTI
    if (scalar_poll_error) return -123;
#endif
    *state = observe(lookup_id(id));
    return 0;
}

int sceKernelAioDeleteRequest(int id, int *result)
{
    ++single_deletes;
    *result = consume(lookup_id(id));
    return 0;
}

/* Validate the compacted input before modifying any output. The third
 * live request may occupy slot seven, even though count is only three. */
static unsigned ordered_mask(const int *list, int count)
{
    assert(count >= 2 && count <= WIDTH);
    unsigned mask = 0;
    for (int j = 0; j < count; ++j) {
        unsigned bit = 1u << lookup_id(list[j]);
        assert(bit > mask);
        mask |= bit;
    }
    return mask;
}

int sceKernelAioPollRequests(int *list, int count, int *states)
{
    ++vector_polls;
    poll_mask = ordered_mask(list, count);
    assert(poll_mask == live);
    /* A partial result is insufficient, even with a zero return. */
    if (poll_error == 1) return -101;
    for (int j = count - 1; j >= 0; --j)
        if (poll_error != 2 || j != 1) states[j] = observe(lookup_id(list[j]));
    if (poll_error == 3) list[count - 1] = list[0];
    return 0;
}

int sceKernelAioDeleteRequests(int *list, int count, int *results)
{
    ++vector_deletes;
    delete_mask = ordered_mask(list, count);
    assert(delete_mask == terminal);
    for (int j = count - 1; j >= 0; --j) {
        int result = consume(lookup_id(list[j]));
        if (delete_error != 3 || j != 1) results[j] = result;
    }
    /* The device has already consumed the IDs. Subsequent retries are
     * forbidden regardless of the result returned to the caller. */
    if (delete_error == 1) return -102;
    if (delete_error == 2) list[0] = list[count - 1];
    return 0;
}

#ifdef PC5_TEST_AIO_WAIT
int sceKernelAioWaitRequests(int *list, int count, int *states, uint32_t mode, uint32_t *usec)
{
    assert(unlocked && !pc5_aio.probing && !pc5_pairs.checking && pc5_pairs.verified == WIDTH);
    assert(pc5_pairs.queued == 2 && live == ALL && ordered_mask(list, count) == ALL);
    assert(mode == 2 && usec && *usec == 2000 && states);
    ++wait_calls;
    assert(wait_calls == 1);
    polls_at_wait = vector_polls;
    for (int i = 0; i < count; ++i) {
        unsigned slot = lookup_id(list[i]);
        assert(in_flight[slot]->fd == pc5_swap_fd);
        states[i] = (after_wait & (1u << slot)) ? PC5_AIO_COMPLETE : 2;
    }
    if (change_wait_id) list[0] = list[1];
    if (consume_on_wait) {
        /* Model a restore thread taking the VM lock while the owner is
         * asleep. A previously queued slot must remain pinned. */
        deny_read = 1;
        load_rw(32);
        deny_read = 0;
    }
    /* A wakeup never transfers ownership. Only the following poll can
     * publish bytes, including a completion racing the timeout. */
    ready = after_wait;
    *usec = 0;
    errno = EAGAIN;
    return wait_rc;
}
#endif

static void leave_vm(void) { assert(!unlocked); unlocked = 1; }
static void enter_vm(void) { assert(unlocked); unlocked = 0; }

static void post_gpu(unsigned first, unsigned count)
{
    assert(first + count <= N && !unlocked);
    __wine_ps5_batch_begin();
    for (unsigned i = first; i < first + count; ++i) save_rw(i);
    errno = EDOM;
    assert(!__wine_ps5_batch_gpu(leave_vm, enter_vm) && !unlocked && errno == EDOM);
}

static void cpu(unsigned first)
{
    fault_recycling = 2;
    __wine_ps5_batch_begin();
    for (unsigned i = first; i < first + 8; ++i) save_rw(i);
    assert(!__wine_ps5_batch_end() && !pc5_defer_capture);
    fault_recycling = 0;
}

static void scalar_probe(void)
{
    empty();
#ifdef PC5_TEST_AIO_MULTI
    borrowed = NULL;
    many_calls = one_calls = scratch_calls = during_submit = 0;
    multi_fault = MULTI_OK;
#endif
#ifdef PC5_TEST_AIO_WAIT
    wait_calls = polls_at_wait = after_wait = consume_on_wait = change_wait_id = 0;
    wait_rc = 0;
#endif
    assert(!live && !terminal && !pc5_aio.pending && !pc5_store.pending);
    for (unsigned i = 0; i < PC5_STAGE_BANKS; ++i)
        assert(!pc5_banks[i].writing && !pc5_banks[i].mask && !pc5_banks[i].failed);
    memset(&pc5_aio, 0, sizeof(pc5_aio));
    memset(&pc5_pairs, 0, sizeof(pc5_pairs));
    memset(&pc5_store.disk, 0, sizeof(pc5_store.disk));
    pc5_stage = 0;
    refuse = poll_error = delete_error = 0;
    refuse_scratch = WIDTH;
    corrupt_scratch = 0;
    short_mask = abort_mask = uncertain = 0;
    ready = ALL;
    pc5_aio_probe();
    pc5_aio_probe();
    assert(pc5_aio.enabled && !pc5_aio.pending);
    assert(pc5_aio_limit() == 1 && !pc5_pairs.verified);
}

static void vector_probe(void)
{
    scalar_probe();
    pc5_pair_probe(0);
    assert(live == ALL && !pc5_aio.pending && !pc5_aio.submitted);
    ready = ALL ^ (1u << 6);
    pc5_pair_probe(0);
    assert(live == ALL && pc5_aio_limit() == 1 && !pc5_pairs.verified && pc5_pairs.checking);
    ready = ALL;
    pc5_pair_probe(0);
    assert(poll_mask == ALL && delete_mask == ALL);
    assert(pc5_pairs.done && pc5_pairs.enabled && !live && !terminal);
    assert(pc5_pairs.verified == WIDTH && pc5_aio_limit() == WIDTH);
    empty();
}

static void begin_queue(void)
{
    vector_probe();
    ready = 0;
    post_gpu(3, 1);
    assert(pc5_swap_fd >= 0 && !pc5_aio.pending && pc5_defer_ready);
    vector_deletes = vector_polls = single_deletes = single_polls = poll_mask = delete_mask = 0;
}

static void finish_queue(void)
{
    assert(!live && !terminal && !pc5_aio.pending && !unlocked);
    for (unsigned i = N; i-- > 0;) if (closed[i]) load_rw(i);
    unsigned staged_pages, pinned;
    pc5_stage_counts(&staged_pages, &pinned);
    assert(!staged_pages && !pinned && !pc5_store.disk.used && !pc5_store.disk.reserved);
    assert(!duplicate_copies);
    empty();
}

static void fill_queue(void)
{
    begin_queue();
    unsigned before = write_calls;
    for (unsigned i = 0; i < WIDTH; ++i) {
        post_gpu(4 + i * 3, 3);
        assert(pc5_aio.pending == i + 1 && pc5_aio.submitted == i + 1);
        assert(live == ((2u << i) - 1));
        assert(__wine_ps5_swap_room() == (i + 1 < WIDTH));
    }
    assert(!pc5_aio.fallbacks && write_calls == before && !pc5_aio.completed);
}

static void reap(unsigned mask)
{
    ready = mask;
    errno = EDOM;
    unsigned expected = live & ~mask;
    assert(__wine_ps5_swap_poll() == __builtin_popcount(expected));
    assert(errno == EDOM && live == expected);
}

static void failed_probe(unsigned mode)
{
    scalar_probe();
    if (mode == 1) refuse_scratch = 5;
    if (mode == 2) corrupt_scratch = 1;
    if (mode == 3) poll_error = 1;
    if (mode == 4) short_mask = 0x80;
    pc5_pair_probe(0);
    assert(live == (mode == 1 ? 0x1f : ALL) && pc5_aio_limit() == 1);
    pc5_pair_probe(0);
    assert(pc5_pairs.done && !pc5_pairs.enabled && !pc5_pairs.verified && pc5_pairs.rc);
    assert(pc5_aio_limit() == 1 && pc5_aio.enabled && !pc5_aio.disabled && !pc5_aio.errors);
    assert(!live && !terminal && !pc5_aio.pending && pc5_pairs.fd == -1);
    empty();
    ready = short_mask = corrupt_scratch = 0;
    poll_error = 0;
    post_gpu(3, 1);
    post_gpu(4, 3);
    assert(!__wine_ps5_swap_room() && pc5_aio.pending == 1 && pc5_pairs.peak == 1);
    unsigned before = write_calls;
    post_gpu(7, 3);
    assert(write_calls == before + 1 && pc5_aio.fallbacks == 1 && pc5_aio.submitted == 1);
    assert(pc5_aio.pending == 1 && live == 1 && !pc5_pairs.polls && !pc5_pairs.deletes);
    reap(ALL);
    assert(pc5_aio.completed == 1 && pc5_aio.bytes == 3 * LEN);
    finish_queue();
}

static void saturated_reuse(void)
{
    fill_queue();
#ifndef PC5_TEST_AIO_WAIT
    unsigned before = write_calls;
    post_gpu(32, 3);
    assert(write_calls == before + 1 && last_write == 3 * LEN && pc5_aio.fallbacks == 1);
    assert(pc5_aio.pending == WIDTH && live == ALL);
#endif

    /* Free every other request, leaving noncontiguous jobs. Discard one
     * page from slot 7 and read another while their writes remain pinned. */
    unsigned old_polls = vector_polls, old_deletes = vector_deletes;
    reap(0x55);
    assert(poll_mask == ALL && delete_mask == 0x55);
    assert(vector_polls == old_polls + 1 && vector_deletes == old_deletes + 1);
    assert(pc5_aio.completed == 4 && pc5_aio.bytes == 12 * LEN);
    assert(pc5_pairs.peak == WIDTH && pc5_pairs.deleted_ids == 4);
    struct pc5_stage_bank *last = &pc5_banks[pc5_aio.jobs[7].bank];
    unsigned old_slot = last->base;
    deny_read = 1;
    load_rw(25);
    assert(!__wine_ps5_drop_rw((void *)address[26]));
    closed[26] = 0;
    deny_read = 0;
    assert(!pc5_disk_is_free(&pc5_store.disk, old_slot));
    assert(!pc5_disk_is_free(&pc5_store.disk, old_slot + 1));
    assert(last->writing == 7 && last->mask == 4);
    uint64_t polled = pc5_pairs.polled_ids;
    reap(0x22);
    assert(poll_mask == 0xaa && delete_mask == 0x22 && live == 0x88);
    assert(pc5_pairs.polled_ids == polled + 4 && pc5_pairs.deleted_ids == 6);
    ready = 0;
    source[25][100] ^= 0x77;
    source[26][321] ^= 0x87;
    post_gpu(25, 2);
    assert(pc5_aio.pending == 3 && live == 0x89);
    assert(pc5_aio.jobs[0].id == ids[0] && last->writing == 7 && last->mask == 4);
    assert(!pc5_disk_is_free(&pc5_store.disk, old_slot));
    assert(!pc5_disk_is_free(&pc5_store.disk, old_slot + 1));
    old_deletes = single_deletes;
    reap(0x80);
    assert(poll_mask == 0x89 && single_deletes == old_deletes + 1);
    assert(!last->writing && !last->mask && pc5_aio.retired == 2);
    assert(pc5_disk_is_free(&pc5_store.disk, old_slot));
    assert(pc5_disk_is_free(&pc5_store.disk, old_slot + 1));
    reap(ALL);
    assert(poll_mask == 9 && delete_mask == 9 && pc5_aio.completed == 9);
    assert(pc5_aio.bytes == 26 * LEN && !pc5_pairs.held);
    finish_queue();
}

/* Refill the same eight jobs and the same guest addresses with a fresh
 * pattern each time. Every subset of terminal jobs is observed exactly
 * once on the first poll, and only its complement can be retired later. */
static void all_completion_orders(void)
{
    begin_queue();
    unsigned before = write_calls;
    for (unsigned mask = 0; mask <= ALL; ++mask) {
        ready = 0;
        for (unsigned i = 0; i < WIDTH; ++i) {
            unsigned first = 4 + i * 2;
            source[first][257] = (unsigned char)mask;
            source[first + 1][LEN - 7] = (unsigned char)(mask ^ i);
            post_gpu(first, 2);
        }
        assert(live == ALL);
        unsigned seen = __builtin_popcount(mask);
        unsigned bulk = vector_deletes, single = single_deletes;
        reap(mask);
        assert(poll_mask == ALL && pc5_aio.completed == mask * WIDTH + seen);
        assert(vector_deletes == bulk + (seen > 1) && single_deletes == single + (seen == 1));
        if (seen > 1) assert(delete_mask == mask);
        for (unsigned i = 0; i < WIDTH; ++i)
            assert(pc5_aio.jobs[i].pending == !(mask & (1u << i)));
        reap(ALL);
        assert(pc5_aio.completed == (mask + 1) * WIDTH);
        if (seen < WIDTH - 1) assert(poll_mask == (ALL ^ mask) && delete_mask == poll_mask);
        for (unsigned i = 4; i < 4 + 2 * WIDTH; ++i) load_rw(i);
    }
    assert(write_calls == before && !pc5_aio.fallbacks && !pc5_pairs.held && !pc5_pairs.fallbacks);
    finish_queue();
}

static void mixed_writers(void)
{
    begin_queue();
    unsigned before = write_calls;
    cpu(4);
    post_gpu(12, 8);
    assert(pc5_aio.pending == 2 && pc5_aio.jobs[0].bank >= PC5_NORMAL_BANKS);
    for (unsigned i = 0; i < 6; ++i) post_gpu(20 + i * 8, 8);
    assert(live == ALL && write_calls == before && !pc5_aio.fallbacks);
    cpu(68);
    reap(0x5a);
    /* A second CPU bank remains available to absorb faults until the
     * first CPU write has completed, irrespective of free GPU slots. */
    assert(!__wine_ps5_deferred_pump(leave_vm, enter_vm));
    deny_read = 1;
    load_rw(4);
    load_rw(63);
    deny_read = 0;
    reap(0x21);
    assert(pc5_aio.retired == 1);
    ready = 0;
    assert(__wine_ps5_deferred_pump(leave_vm, enter_vm));
    assert(pc5_aio.jobs[0].bank >= PC5_NORMAL_BANKS && !unlocked);
    reap(ALL);
    assert(pc5_aio.completed == 9 && pc5_aio.retired == 2 && pc5_aio.bytes == 72 * LEN);
    assert(write_calls == before);
    finish_queue();
}

static void failed_poll(int mode)
{
    fill_queue();
    unsigned prior = single_polls;
    poll_error = mode;
    reap(0x49);
    assert(!pc5_pairs.enabled && pc5_pairs.fallbacks == 1 && pc5_aio.enabled);
    assert(pc5_aio.completed == 3 && !pc5_pairs.held);
    assert(single_polls == prior + WIDTH && !vector_deletes);
    poll_error = 0;
    reap(ALL);
    assert(pc5_aio.completed == WIDTH && !pc5_aio.errors);
    finish_queue();
}

static void check_live_fault(void)
{
    assert(pc5_aio.enabled && !pc5_aio.disabled && pc5_defer_ready);
    assert(pc5_aio.errors && pc5_aio.faults && !pc5_aio.draining && !pc5_aio.ramp);
    assert(pc5_aio_limit() == WIDTH);
}

static void failed_writes(void)
{
    fill_queue();
    abort_mask = 1u << 6;
    short_mask = 1u << 3;
    reap(ALL);
    check_live_fault();
    assert(pc5_aio.errors == 2 && pc5_aio.completed == WIDTH - 2);
    assert(pc5_aio.bytes == 18 * LEN && !pc5_pairs.held);
    deny_read = 1;
    for (unsigned i = 0; i < 3; ++i) {
        load_rw(13 + i);
        load_rw(22 + i);
    }
    deny_read = 0;
    finish_queue();
    begin_queue();
    for (unsigned i = 0; i < 6; ++i) post_gpu(4 + i * 3, 3);
    refuse = 1;
    unsigned prior = write_calls;
    post_gpu(22, 3);
    assert(write_calls == prior + 1 && pc5_aio.fallbacks == 1);
    check_live_fault();
    assert(pc5_aio.pending == 6);
    reap(ALL);
    assert(pc5_aio.completed == 6);
    finish_queue();
}

static void failed_delete(int mode)
{
    /* A real process exit releases quarantined descriptors. No fixture
     * reset is permitted while unconfirmed writes may own the banks. */
    pid_t child = fork();
    assert(child >= 0);
    if (child) {
        int status;
        assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
        return;
    }
    fill_queue();
    reap(0x55);
    ready = 0xa8; /* Slots 3, 5 and 7. Slot 1 is still writing. */
    uncertain = mode == 0 ? 0x20 : 0;
    delete_error = mode;
    unsigned held = mode == 1 || mode == 2 ? 0xa8 : 0x20;
    assert(__wine_ps5_swap_poll() == 1 + __builtin_popcount(held));
    check_live_fault();
    assert(delete_mask == 0xa8 && live == 2 && !pc5_pairs.enabled);
    assert(pc5_pairs.held == (unsigned)__builtin_popcount(held));
    for (unsigned i = 0; i < WIDTH; ++i) {
        struct pc5_aio_job *job = &pc5_aio.jobs[i];
        if (!(held & (1u << i))) {
            assert(job->pending == (i == 1));
            continue;
        }
        assert(job->pending && job->id < 0 && pc5_banks[job->bank].writing == 7);
        deny_read = 1;
        for (unsigned j = 0; j < 3; ++j) load_rw(4 + i * 3 + j);
        deny_read = 0;
    }
    unsigned calls = vector_deletes;
    ready = ALL;
    assert(!__wine_ps5_swap_stop() && !live && !terminal);
    assert(!__wine_ps5_swap_stop() && vector_deletes == calls && pc5_swap_fd >= 0);
    assert(pc5_aio.pending == pc5_pairs.held && pc5_aio.completed == WIDTH - pc5_pairs.held);
    _exit(0);
}

#ifdef PC5_TEST_AIO_WAIT
struct backlog {
    struct pc5_stage_bank *first, *second;
    unsigned writes;
};

static struct backlog queue_two(void)
{
    fill_queue();
    assert(__wine_ps5_write_congested());
    struct backlog b = {&pc5_batch, NULL, write_calls};
    post_gpu(32, 3);
    assert(pc5_pairs.queued == 1 && !wait_calls && write_calls == b.writes);
    b.second = &pc5_batch;
    assert(b.first != b.second && b.first->mask == 7);
    post_gpu(35, 3);
    assert(pc5_pairs.queued == 2 && !wait_calls && write_calls == b.writes);
    assert(&pc5_batch != b.first && &pc5_batch != b.second && b.second->mask == 7);
    assert(pc5_aio.submitted == WIDTH && !pc5_aio.fallbacks && live == ALL);
    assert(pc5_pairs.sealed == 2 && pc5_pairs.high == 2 && __wine_ps5_write_congested());
    return b;
}

static void pump_one(struct pc5_stage_bank *expected, unsigned remaining)
{
    unsigned before = pc5_aio.submitted;
    ready = 0;
    assert(__wine_ps5_deferred_pump(leave_vm, enter_vm));
    assert(!unlocked && pc5_pairs.queued == remaining && pc5_aio.submitted == before + 1);
    unsigned matches = 0;
    for (unsigned i = 0; i < WIDTH; ++i)
        if (in_flight[i] && in_flight[i]->buf == expected->pages[0]) ++matches;
    assert(matches == 1);
}

#ifdef PC5_TEST_AIO_MULTI
static void multi_probe_suite(int error)
{
    vector_probe();
    unsigned prior_poll = vector_polls, prior_delete = vector_deletes;
    assert(!pc5_pairs.multi_enabled && !pc5_pairs.multi_checking && !pc5_pairs.multi_done);
    pc5_multi_probe(0);
    assert(scratch_calls == 1 && !many_calls && !pc5_aio.submitted && !pc5_aio.pending);
    assert(pc5_pairs.multi_checking && !pc5_pairs.multi_enabled && live == 3);
    if (error == 1) {
        ready = 2;
        pc5_multi_probe(0);
        assert(pc5_pairs.multi_checking && live == 3 && terminal == 2);
        assert(!pc5_pairs.multi_enabled && vector_deletes == prior_delete);
    }
    ready = ALL;
    if (error == 2) short_mask = 2;
    if (error == 3) deny_read = 1;
    if (error == 4) corrupt_scratch = 2;
    pc5_multi_probe(0);
    deny_read = short_mask = corrupt_scratch = 0;
    assert(pc5_pairs.multi_done && !pc5_pairs.multi_checking && !live && !terminal);
    assert(pc5_pairs.multi_enabled == (error < 2) && !!pc5_pairs.multi_rc == (error >= 2));
    assert(vector_polls == prior_poll + 1 + (error == 1) && vector_deletes == prior_delete + 1);
    pc5_multi_probe(0);
    assert(scratch_calls == 1 && pc5_pairs.enabled && pc5_aio.enabled && !pc5_aio.pending);
    assert(!pc5_aio.submitted && !pc5_aio.completed && !pc5_pairs.multi_mask);
    empty();
}

/* The second batch must use scalar requests while a half-retired
 * command array is still visible to the kernel. The retired job slot
 * and ID themselves may be recycled immediately. */
static void multi_split(unsigned released)
{
    struct backlog b = queue_two();
    unsigned singles = one_calls;
    pc5_pairs.multi_enabled = 1;
    during_submit = 1;
    ready = 0x92; /* Jobs 1 and 4 for the pair, job 7 for a fresh capture. */
    post_gpu(38, 3);
    ready = 0;
    assert(!during_submit && many_calls == 1 && one_calls == singles + 1);
    assert(pc5_pairs.multi_calls == 1 && !pc5_pairs.multi_errors && pc5_pairs.multi_mask);
    assert(live == ALL && !pc5_pairs.queued && pc5_aio.pending == WIDTH && pc5_aio.submitted == 11);
    assert(in_flight[1]->buf == b.first->pages[0] && in_flight[4]->buf == b.second->pages[0]);
    assert(pc5_aio.jobs[1].id == ids[1] && pc5_aio.jobs[4].id == ids[4]);
    assert(b.first->mask == 6 && b.second->mask == 5);
    unsigned kept = released == 1 ? 4 : 1;
    struct pc5_aio_request *peer = in_flight[kept];
    struct pc5_stage_bank *held = kept == 1 ? b.first : b.second;
    unsigned pin = held->base + (kept == 4);
    reap(1u << released);
    assert(pc5_pairs.multi_mask && pc5_aio.retired == 1 && !pc5_disk_is_free(&pc5_store.disk, pin));
    ready = 0;
    post_gpu(41, 3);
    assert(pc5_aio.jobs[released].id == ids[released] && in_flight[kept] == peer && live == ALL);
    check_borrowed();
    post_gpu(44, 3);
    post_gpu(47, 3);
    assert(pc5_pairs.queued == 2);
    ready = 0x25; /* Three fresh slots, separate from the first pair. */
    singles = one_calls;
    post_gpu(50, 3);
    assert(!pc5_pairs.queued && many_calls == 1 && one_calls == singles + 3);
    assert(live == ALL && in_flight[kept] == peer && pc5_pairs.multi_mask);
    check_borrowed();
    reap(1u << kept);
    assert(!pc5_pairs.multi_mask && pc5_aio.retired == 2 && pc5_disk_is_free(&pc5_store.disk, pin));
    borrowed = NULL;
    ready = 0;
    post_gpu(53, 3);
    post_gpu(56, 3);
    post_gpu(59, 3);
    ready = 0x49;
    post_gpu(62, 3);
    assert(many_calls == 2 && pc5_pairs.multi_calls == 2 && pc5_pairs.multi_mask);
    reap(ALL);
    assert(!pc5_pairs.multi_mask && pc5_aio.completed == 19 && pc5_aio.bytes == 57 * LEN);
    assert(!wait_calls && !pc5_aio.fallbacks && write_calls == b.writes);
    finish_queue();
}

static void multi_pulse(void)
{
    struct backlog b = queue_two();
    pc5_pairs.multi_enabled = 1;
    reap(ALL);
    unsigned singles = one_calls;
    pump_one(b.first, 1);
    pump_one(b.second, 0);
    assert(!many_calls && one_calls == singles + 2 && !pc5_pairs.multi_mask);
    reap(ALL);
    finish_queue();
    b = queue_two();
    pc5_pairs.multi_enabled = 1;
    singles = one_calls;
    struct pc5_stage_bank *next = &pc5_batch;
    ready = 0x40;
    post_gpu(38, 3);
    assert(!many_calls && one_calls == singles + 1 && in_flight[6]->buf == b.first->pages[0]);
    assert(pc5_pairs.queued == 2 && !wait_calls && !pc5_pairs.multi_mask);
    reap(ALL);
    pump_one(b.second, 1);
    pump_one(next, 0);
    reap(ALL);
    finish_queue();
}

static void multi_ambiguous(int mode, int probe)
{
    pid_t child = fork();
    assert(child >= 0);
    if (child) {
        int status;
        assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
        return;
    }
    if (probe) {
        vector_probe();
        multi_fault = mode;
        pc5_multi_probe(0);
        assert(!pc5_pairs.multi_enabled && pc5_pairs.multi_done && pc5_pairs.multi_rc);
        assert(pc5_pairs.enabled && pc5_aio.enabled && !pc5_aio.pending && !pc5_aio.errors);
        assert(scratch_calls == 1 && !many_calls && opens == closes + 1);
        pc5_multi_probe(0);
        if (mode != MULTI_EMPTY) {
            /* The scratch submit returned an ID but no trustworthy
             * completion. A later scalar write is given that same ID. */
            assert(pc5_pairs.scratch[0].id == ids[0] && pc5_pairs.scratch[0].pending);
            unsigned before = vector_polls + single_polls + vector_deletes + single_deletes;
            post_gpu(3, 1);
            post_gpu(4, 3);
            check_live_fault();
            assert(pc5_aio.pending == 1 && pc5_aio.jobs[0].id < 0);
            assert(pc5_pairs.multi_rc == -14 && pc5_pairs.fd >= 0);
            assert(before == vector_polls + single_polls + vector_deletes + single_deletes);
        }
        assert(scratch_calls == 1 && !__wine_ps5_swap_stop());
        _exit(0);
    }
    struct backlog b = queue_two();
    unsigned singles = one_calls;
    multi_fault = mode;
    pc5_pairs.multi_enabled = 1;
    ready = 0x92;
    post_gpu(38, 3);
    check_live_fault();
    assert(!pc5_pairs.multi_enabled && many_calls == 1 && pc5_pairs.multi_errors == 1);
    assert(one_calls == singles + 1 && in_flight[7] && pc5_aio.jobs[7].pending);
    assert(!pc5_pairs.queued && b.first->writing == 7 && b.second->writing == 7);
    assert(pc5_aio.jobs[1].pending && pc5_aio.jobs[1].id < 0);
    assert(pc5_aio.jobs[4].pending && pc5_aio.jobs[4].id < 0);
    unsigned count = mode == MULTI_BUSY ? 3 : 2;
    if (mode == MULTI_BUSY) {
        assert(pc5_aio.jobs[0].pending && pc5_aio.jobs[0].id < 0);
        live &= ~1u;
        in_flight[0] = NULL; /* No second use of the conflicting number. */
    }
    assert(write_calls == b.writes); /* The unrelated new capture still uses AIO. */
    deny_read = 1;
    for (unsigned i = 32; i < 38; ++i) load_rw(i);
    deny_read = 0;
    ready = ALL;
    assert(!__wine_ps5_swap_stop() && !live && !terminal && pc5_aio.pending == count);
    assert(!__wine_ps5_swap_stop() && !__wine_ps5_deferred_pump(leave_vm, enter_vm));
    assert(b.first->writing == 7 && b.second->writing == 7 && pc5_swap_fd >= 0);
    assert(many_calls == 1 && one_calls == singles + 1 && write_calls == b.writes);
    _exit(0);
}

static void multi_retirement_error(void)
{
    pid_t child = fork();
    assert(child >= 0);
    if (child) {
        int status;
        assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
        return;
    }
    struct backlog b = queue_two();
    pc5_pairs.multi_enabled = 1;
    ready = 0x92;
    post_gpu(38, 3);
    assert(many_calls == 1 && pc5_pairs.multi_mask);
    ready = 0x12;
    uncertain = 0x10;
    assert(__wine_ps5_swap_poll() == WIDTH - 1);
    check_live_fault();
    assert(!b.first->writing && !b.first->mask && b.second->writing == 7);
    assert(pc5_aio.jobs[4].pending && pc5_aio.jobs[4].id < 0);
    assert(pc5_pairs.multi_mask && pc5_pairs.held == 1);
    check_borrowed();
    deny_read = 1;
    for (unsigned i = 35; i < 38; ++i) load_rw(i);
    deny_read = 0;
    ready = ALL;
    assert(!__wine_ps5_swap_stop() && pc5_aio.pending == 1 && pc5_aio.completed == 10);
    assert(pc5_pairs.multi_mask && b.second->writing == 7 && pc5_swap_fd >= 0);
    check_borrowed();
    _exit(0);
}

static void multi_probe_conflict(int after_error)
{
    pid_t child = fork();
    assert(child >= 0);
    if (child) {
        int status;
        assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
        return;
    }
    vector_probe();
    pc5_multi_probe(0);
    assert(pc5_pairs.multi_checking && live == 3 && pc5_pairs.scratch[1].id == 0);
    if (after_error) {
        if (after_error == 1) poll_error = 1;
        else pc5_pairs.multi_tries = 16;
        pc5_multi_probe(0);
        poll_error = 0;
        assert(pc5_pairs.multi_done && !pc5_pairs.multi_checking && pc5_pairs.multi_rc);
        assert(pc5_pairs.fd >= 0 && pc5_pairs.scratch[1].pending && pc5_pairs.scratch[1].id == 0);
    }
    unsigned polls_before = vector_polls + single_polls;
    unsigned deleted_before = vector_deletes + single_deletes;
    multi_fault = MULTI_BUSY;
    post_gpu(3, 1);
    unsigned writes = write_calls;
    post_gpu(4, 3);
    check_live_fault();
    assert(pc5_aio.pending == 1 && pc5_aio.jobs[0].id < 0);
    assert(pc5_pairs.scratch[1].id < 0 && pc5_pairs.multi_rc);
    pc5_multi_probe(0);
    assert(pc5_pairs.multi_done && !pc5_pairs.multi_enabled && !pc5_pairs.multi_checking);
    assert(pc5_pairs.fd >= 0 && pc5_pairs.fd != pc5_swap_fd);
    deny_read = 1;
    for (unsigned i = 4; i < 7; ++i) load_rw(i);
    deny_read = 0;
    assert(!__wine_ps5_swap_stop() && pc5_aio.pending == 1 && live == 3);
    assert(vector_polls + single_polls == polls_before && vector_deletes + single_deletes == deleted_before);
    assert(write_calls == writes && pc5_banks[pc5_aio.jobs[0].bank].writing == 7);
    _exit(0);
}
#endif

static void backpressure(unsigned progress, int timeout)
{
    struct backlog b = queue_two();
    struct pc5_stage_bank *next = &pc5_batch;
    after_wait = progress ? 0x10 : 0;
    consume_on_wait = 1;
    wait_rc = timeout ? (int32_t)UINT32_C(0x8002003c) : 0;
    post_gpu(38, 3);
    assert(wait_calls == 1 && vector_polls > polls_at_wait && pc5_pairs.queued == 2);
    assert(pc5_pairs.waits == 1 && !pc5_pairs.wait_rc && pc5_pairs.timeout == (unsigned)timeout);
    assert(pc5_pairs.resumed == progress && pc5_pairs.sync_full == !progress);
    assert(!pc5_aio.disabled && pc5_aio.pending == WIDTH && live == ALL);
    assert(b.first->mask == 6 && b.first->writing == 7);
    assert(!pc5_disk_is_free(&pc5_store.disk, b.first->base));
    if (progress) {
        assert(write_calls == b.writes && !pc5_aio.fallbacks && pc5_aio.completed == 1);
        assert(pc5_aio.submitted == WIDTH + 1 && in_flight[4]->buf == b.first->pages[0]);
    } else {
        assert(write_calls == b.writes + 1 && last_write == 3 * LEN && pc5_aio.fallbacks == 1);
        assert(pc5_aio.submitted == WIDTH && !pc5_aio.completed);
    }
    /* The queued copies remain authoritative after the wait. */
    deny_read = 1;
    load_rw(36);
    if (progress) load_rw(39);
    deny_read = 0;
    reap(ALL);
    assert(__wine_ps5_write_congested());
    pump_one(progress ? b.second : b.first, 1);
    pump_one(progress ? next : b.second, 0);
    assert(pc5_aio.pending == 2 && wait_calls == 1);
    assert(!__wine_ps5_write_congested() && pc5_pairs.posted == 2 + progress);
    reap(ALL);
    assert(pc5_aio.completed == 10 + progress && pc5_aio.retired == 2 + progress);
    assert(write_calls == b.writes + !progress);
    finish_queue();
}

static void rejected_wait(int mutate_id)
{
    struct backlog b = queue_two();
    change_wait_id = mutate_id;
    wait_rc = mutate_id ? 0 : -402;
    post_gpu(38, 3);
    assert(pc5_pairs.wait_rc && !pc5_pairs.timeout && wait_calls == 1 && vector_polls > polls_at_wait);
    assert(pc5_aio.enabled && !pc5_aio.errors && !pc5_pairs.held && pc5_pairs.queued == 2);
    post_gpu(41, 3);
    assert(wait_calls == 1 && pc5_pairs.sync_full == 2 && write_calls == b.writes + 2);
    reap(ALL);
    pump_one(b.first, 1);
    pump_one(b.second, 0);
    reap(ALL);
    assert(pc5_aio.completed == 10 && !pc5_pairs.held);
    finish_queue();
}

static void gpu_drains_backlog(void)
{
    struct backlog b = queue_two();
    ready = 0x92; /* Slots 1, 4 and 7. */
    struct pc5_stage_bank *next = &pc5_batch;
    post_gpu(38, 3);
    assert(!wait_calls && !pc5_pairs.queued && pc5_aio.pending == WIDTH && live == ALL);
    assert(write_calls == b.writes && !pc5_aio.fallbacks && pc5_aio.submitted == 11);
    assert(in_flight[1]->buf == b.first->pages[0] && in_flight[4]->buf == b.second->pages[0]);
    assert(in_flight[7]->buf == next->pages[0]);
    reap(ALL);
    assert(pc5_aio.completed == 11 && pc5_aio.bytes == 33 * LEN);
    finish_queue();
}

static void drop_backlog(void)
{
    struct backlog b = queue_two();
    for (unsigned i = 32; i < 38; ++i) {
        assert(!__wine_ps5_drop_rw((void *)address[i]));
        closed[i] = 0;
    }
    assert(!b.first->mask && !b.second->mask);
    reap(ALL);
    for (unsigned i = 0; i < 2 && pc5_pairs.queued; ++i)
        __wine_ps5_deferred_pump(leave_vm, enter_vm);
    assert(!live && !pc5_pairs.queued && !wait_calls && pc5_aio.submitted == WIDTH);
    assert(pc5_pairs.discarded == 2 && !pc5_pairs.posted);
    assert(!b.first->writing && !b.second->writing && write_calls == b.writes);
    finish_queue();
}

static void drop_tail(void)
{
    struct backlog b = queue_two();
    for (unsigned i = 35; i < 38; ++i) {
        assert(!__wine_ps5_drop_rw((void *)address[i]));
        closed[i] = 0;
    }
    assert(b.first->mask == 7 && !b.second->mask);
    struct pc5_stage_bank *next = &pc5_batch;
    post_gpu(38, 3);
    /* A dead second bank must be recycled even behind a live head,
     * before treating the queue as full and entering WaitRequests. */
    assert(!wait_calls && !pc5_aio.fallbacks && write_calls == b.writes);
    assert(pc5_pairs.queued == 2 && pc5_pairs.discarded == 1 && !pc5_pairs.sync_full);
    assert(!b.second->writing && b.first->writing == 7 && next->writing == 7);
    assert(__wine_ps5_write_congested());
    reap(ALL);
    assert(__wine_ps5_write_congested());
    pump_one(b.first, 1);
    assert(__wine_ps5_write_congested());
    pump_one(next, 0);
    assert(!__wine_ps5_write_congested());
    reap(ALL);
    assert(pc5_aio.completed == 10 && pc5_pairs.posted == 2);
    finish_queue();
}

static void commit_queue(void)
{
    begin_queue();
    struct pc5_stage_bank *first = &pc5_batch;
    unsigned before = write_calls;
    for (unsigned i = 0; i < 3; ++i) {
        __wine_ps5_batch_begin();
        for (unsigned j = 0; j < 4; ++j) save_rw(4 + i * 4 + j);
        errno = EDOM;
        assert(!__wine_ps5_batch_commit() && errno == EDOM);
        assert(!unlocked && !live && !wait_calls && !pc5_aio.pending);
        assert(pc5_pairs.queued == (i == 0 ? 1u : 2u));
        assert(write_calls == before + (i == 2));
    }
    deny_read = 1;
    load_rw(5);
    load_rw(10);
    deny_read = 0;
    pump_one(first, 1);
    assert(__wine_ps5_deferred_pump(leave_vm, enter_vm) && !pc5_pairs.queued);
    reap(ALL);
    assert(pc5_aio.retired == 2 && pc5_aio.completed == 2);
    finish_queue();
}

static void ambiguous_backlog(void)
{
    pid_t child = fork();
    assert(child >= 0);
    if (child) {
        int status;
        assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
        return;
    }
    struct backlog b = queue_two();
    reap(0x08);
    refuse = 2;
    __wine_ps5_deferred_pump(leave_vm, enter_vm);
    check_live_fault();
    assert(!unlocked && !wait_calls && pc5_pairs.queued == 1);
    assert(pc5_aio.pending == WIDTH && pc5_aio.jobs[3].id < 0 && pc5_aio.jobs[3].pending);
    assert(b.first->writing == 7 && b.first->mask == 7 && write_calls == b.writes);
    deny_read = 1;
    for (unsigned i = 32; i < 38; ++i) load_rw(i);
    deny_read = 0;
    ready = ALL;
    assert(!__wine_ps5_swap_stop() && !live && pc5_aio.pending == 1);
    assert(!__wine_ps5_swap_stop() && b.first->writing == 7 && pc5_swap_fd >= 0);
    assert(!wait_calls && write_calls == b.writes);
    _exit(0);
}
#endif

#if defined(PC5_TEST_CPU_LOANS) && defined(PC5_TEST_AIO_WAIT)
/* A borrowed bank is counted by its live records, never by a private
 * implementation bit. This also catches capture into pc5_batch by
 * mistake or publication to the same file position by two writers. */
static struct pc5_stage_bank *cpu_owner(unsigned page)
{
    uint32_t *id = pc5_store_find(address[page]);
    assert(id && *id && pc5_record(*id)->length == LEN);
    unsigned slot = pc5_record(*id)->first - 1;
    struct pc5_stage_bank *b = pc5_find_flight(slot);
    assert(b && b != &pc5_batch && b->writing && !b->failed && b->role == PC5_BANK_CPU);
    assert(!pc5_disk_is_free(&pc5_store.disk, slot) && !pc5_defer_reserved(slot));
    return b;
}

static void cpu_pages(unsigned first, unsigned pages)
{
    assert(!(pages % 8) && first + pages <= N);
    for (unsigned i = first; i < first + pages; i += 8) cpu(i);
}

static void check_cpu_storage(unsigned expected, unsigned pins)
{
    unsigned staged_pages, pinned, held = 0;
    pc5_stage_counts(&staged_pages, &pinned);
    assert(staged_pages == expected && pinned == pins);
    assert(pc5_store.disk.used == pc5_store_active() + pinned);
    for (unsigned i = 0; i < PC5_STAGE_BANKS; ++i) {
        const struct pc5_stage_bank *b = pc5_banks + i;
        assert(b->reserve_first <= b->reserve_end);
        for (unsigned slot = b->reserve_first; slot < b->reserve_end; ++slot) {
            assert(!pc5_disk_is_free(&pc5_store.disk, slot) && pc5_defer_reserved(slot) && pc5_slot_busy(slot));
            ++held;
        }
    }
    assert(pc5_store.disk.reserved == held);
}

static void pump_cpu(void)
{
    unsigned pending = pc5_aio.pending;
    uint64_t submits = pc5_aio.submitted;
    errno = EDOM;
    assert(__wine_ps5_deferred_pump(leave_vm, enter_vm) && !unlocked && errno == EDOM);
    assert(pc5_aio.pending == pending + 1 && pc5_aio.submitted == submits + 1);
    unsigned normal = 0, borrowed = 0;
    for (unsigned i = 0; i < WIDTH; ++i) {
        const struct pc5_aio_job *j = pc5_aio.jobs + i;
        if (!j->pending) continue;
        if (j->bank >= PC5_NORMAL_BANKS) ++normal;
        else ++borrowed;
        assert(j->bank != pc5_stage && !pc5_banks[j->bank].active);
    }
    assert(normal <= 1 && borrowed <= 4);
}

static void cpu_loan_window(void)
{
    begin_queue();
    unsigned before = write_calls;
    uint64_t flushes = pc5_defer_stats.flushes;
    uint64_t loans = pc5_defer_stats.loans, posts = pc5_defer_stats.loan_posts;
    cpu_pages(4, 384);
    fprintf(stderr, "CPU loans: 384 captures, %u locked writes, %llu forced flushes\n",
            write_calls - before, (unsigned long long)(pc5_defer_stats.flushes - flushes));
    assert(write_calls == before && pc5_defer_stats.flushes == flushes);
    assert(pc5_defer_stats.loans == loans + 4 && pc5_defer_stats.loan_posts == posts);
    unsigned used = 0;
    for (unsigned k = 0; k < 6; ++k) {
        struct pc5_stage_bank *b = cpu_owner(4 + 64 * k);
        unsigned bank = b - pc5_banks;
        assert(b->active && b->writing == UINT64_MAX && b->mask == UINT64_MAX);
        assert((bank >= PC5_NORMAL_BANKS) == (k < 2));
        assert(!(used & (1u << bank)));
        used |= 1u << bank;
        for (unsigned j = 1; j < 64; ++j) assert(cpu_owner(4 + 64 * k + j) == b);
    }
    assert(pc5_spare_bank() < PC5_NORMAL_BANKS && !pc5_store.disk.reserved);
    check_cpu_storage(384, 0);
    for (unsigned i = 0; i < 5; ++i) pump_cpu();
    assert(pc5_defer_stats.loan_posts == posts + 4);
    assert(live == 31 && pc5_aio.pending == 5 && !__wine_ps5_deferred_pump(leave_vm, enter_vm));
    assert(pc5_aio.jobs[0].bank >= PC5_NORMAL_BANKS && pc5_aio.jobs[1].bank < PC5_NORMAL_BANKS);
    /* A sixth concurrent attempt cannot consume the only dedicated CPU
     * bank. Appending a new run cannot create a fifth borrowed bank. */
    cpu_pages(388, 8);
    assert(write_calls == before + 1 && last_write == 64 * LEN);
    assert(pc5_defer_stats.flushes == flushes + 1 && cpu_owner(388) >= pc5_banks + PC5_NORMAL_BANKS);
    assert(!__wine_ps5_deferred_pump(leave_vm, enter_vm) && !wait_calls);
    struct pc5_stage_bank *pinned = pc5_banks + pc5_aio.jobs[1].bank;
    unsigned first = 132;
    while (first < 388 && cpu_owner(first) != pinned) first += 64;
    assert(first < 388);
    deny_read = 1;
    load_rw(first);
    assert(!__wine_ps5_drop_rw((void *)address[first + 1]));
    closed[first + 1] = 0;
    deny_read = 0;
    check_cpu_storage(326, 2);
    assert(pinned->writing == UINT64_MAX && pinned->mask == (UINT64_MAX & ~UINT64_C(3)));
    reap(0x15);
    assert(!pc5_disk_is_free(&pc5_store.disk, pinned->base));
    assert(!pc5_disk_is_free(&pc5_store.disk, pinned->base + 1));
    assert(pc5_slot_busy(pinned->base) && pc5_slot_busy(pinned->base + 1));
    ready = 0;
    pump_cpu();
    reap(ALL);
    assert(!pinned->writing && !pinned->mask && pc5_aio.retired == 2);
    assert(pc5_defer_stats.loans == loans + 4 && pc5_defer_stats.loan_posts == posts + 4);
    for (unsigned i = 0; i < PC5_STAGE_BANKS; ++i) assert(pc5_banks[i].role == PC5_BANK_FREE);
    assert(!pc5_slot_busy(pinned->base) && !pc5_slot_busy(pinned->base + 1));
    assert(pc5_aio.completed == 6 && pc5_aio.bytes == 328 * LEN);
    finish_queue();
}

static void cpu_loan_empty(void)
{
    begin_queue();
    cpu_pages(4, 136);
    struct pc5_stage_bank *b = cpu_owner(132);
    assert(b < pc5_banks + PC5_NORMAL_BANKS && b->active && b->mask == 255);
    assert(b->reserve_end - b->reserve_first == 56);
    unsigned old = b->base;
    check_cpu_storage(136, 0);
    deny_read = 1;
    for (unsigned i = 132; i < 140; ++i) load_rw(i);
    deny_read = 0;
    check_cpu_storage(128, 0);
    assert(!b->writing && !b->mask && !b->active && !b->reserve_end && !pc5_store.disk.reserved);
    assert(b->role == PC5_BANK_FREE);
    for (unsigned i = 0; i < 64; ++i) assert(pc5_disk_is_free(&pc5_store.disk, old + i));
    cpu_pages(140, 8);
    assert(cpu_owner(140) < pc5_banks + PC5_NORMAL_BANKS);
    assert(pc5_store.disk.reserved == 56);
    pump_cpu();
    pump_cpu();
    assert(!pc5_store.disk.reserved && !__wine_ps5_deferred_pump(leave_vm, enter_vm));
    reap(ALL);
    pump_cpu();
    reap(ALL);
    finish_queue();
}

static void cpu_loan_reuse(void)
{
    begin_queue();
    unsigned before = write_calls;
    uint64_t loans = pc5_defer_stats.loans, posts = pc5_defer_stats.loan_posts;
    cpu_pages(4, 192);
    pump_cpu();
    pump_cpu();
    struct pc5_stage_bank *loan = cpu_owner(132);
    assert(pc5_aio.jobs[1].bank == (unsigned)(loan - pc5_banks));
    reap(2);
    assert(loan->role == PC5_BANK_FREE && !loan->writing && !loan->mask && !loan->active);
    /* The oldest dedicated job is still writing. The returned ordinary
     * bank can now capture another prefix and take the recycled ID. */
    ready = 0;
    cpu_pages(196, 8);
    assert(cpu_owner(196) == loan && loan->writing == 255 && loan->active);
    pump_cpu();
    assert(in_flight[1]->buf == loan->pages[0] && in_flight[1]->nbyte == 8 * LEN);
    assert(pc5_defer_stats.loans == loans + 2 && pc5_defer_stats.loan_posts == posts + 2);
    assert(write_calls == before && !pc5_store.disk.reserved);
    reap(ALL);
    ready = 0;
    pump_cpu();
    reap(ALL);
    assert(pc5_aio.completed == 4 && pc5_aio.bytes == 200 * LEN);
    finish_queue();
}

static void cpu_loan_spare(void)
{
    fill_queue();
    unsigned before = write_calls;
    unsigned stage = pc5_stage;
    cpu_pages(36, 192);
    assert(!wait_calls && write_calls == before && pc5_stage == stage);
    assert(cpu_owner(164) < pc5_banks + PC5_NORMAL_BANKS);
    unsigned spare = pc5_spare_bank();
    assert(spare < PC5_NORMAL_BANKS && spare != pc5_stage);
    cpu_pages(228, 8);
    assert(pc5_spare_bank() == spare && pc5_stage == stage);
    assert(write_calls == before + 1 && last_write == 64 * LEN && live == ALL);
    /* The last spare is for the GPU's next capture, not a CPU lease. */
    post_gpu(28, 3);
    assert(pc5_stage == spare && pc5_pairs.queued == 1 && !wait_calls && write_calls == before + 1);
    reap(ALL);
    ready = 0;
    assert(__wine_ps5_deferred_pump(leave_vm, enter_vm) && !pc5_pairs.queued);
    reap(ALL);
    for (unsigned i = 0; i < 3; ++i) {
        ready = 0;
        pump_cpu();
        reap(ALL);
    }
    assert(pc5_aio.completed == 12);
    finish_queue();
}

static void cpu_loan_refusal(void)
{
    begin_queue();
    cpu_pages(4, 200);
    pump_cpu();
    struct pc5_stage_bank *failed = cpu_owner(132);
    assert(failed < pc5_banks + PC5_NORMAL_BANKS);
    unsigned before = write_calls;
    refuse = 1;
    assert(!__wine_ps5_deferred_pump(leave_vm, enter_vm) && !unlocked);
    refuse = 0;
    check_live_fault();
    assert(pc5_store.disk.reserved == 56);
    assert(failed->failed && failed->mask == UINT64_MAX && !failed->writing);
    assert(failed->role == PC5_BANK_FREE && pc5_spare_bank() != (unsigned)(failed - pc5_banks));
    assert(!pc5_banks[pc5_stage].failed && write_calls == before);
    deny_read = 1;
    for (unsigned i = 132; i < 204; ++i) load_rw(i);
    deny_read = 0;
    assert(!failed->mask && !failed->failed && !failed->active);
    reap(ALL);
    finish_queue();
}

static unsigned gpu_stage, gpu_spare;

static void exchange_inside_gpu_unlock(void)
{
    leave_vm();
    assert(pc5_stage == gpu_stage && pc5_batch.mask == 7 && pc5_batch.writing == 7);
    assert(pc5_banks[gpu_spare].role == PC5_BANK_HANDOFF && pc5_spare_bank() != gpu_spare);
    assert(pc5_aio.pending == 1 && pc5_aio.jobs[0].bank >= PC5_NORMAL_BANKS);
    /* GPU submission selected its next capture bank while holding VM.
     * A competing fault may consume other banks during the native call,
     * but neither the GPU source nor its selected destination. */
    cpu_pages(140, 256);
    for (unsigned k = 0; k < 4; ++k) {
        unsigned bank = cpu_owner(140 + k * 64) - pc5_banks;
        assert(bank < PC5_NORMAL_BANKS && bank != gpu_spare && bank != gpu_stage);
    }
    assert(!pc5_banks[gpu_spare].mask && !pc5_banks[gpu_spare].writing);
    assert(pc5_stage == gpu_stage && pc5_batch.mask == 7 && pc5_batch.writing == 7);
}

static void cpu_loan_gpu_unlock(void)
{
    begin_queue();
    unsigned before = write_calls;
    cpu_pages(4, 128);
    pump_cpu();
    __wine_ps5_batch_begin();
    for (unsigned i = 132; i < 135; ++i) save_rw(i);
    gpu_stage = pc5_stage;
    gpu_spare = pc5_spare_bank();
    assert(gpu_spare < PC5_NORMAL_BANKS && gpu_spare != gpu_stage);
    assert(!__wine_ps5_batch_gpu(exchange_inside_gpu_unlock, enter_vm));
    assert(!unlocked && pc5_stage == gpu_spare && pc5_aio.pending == 2);
    assert(pc5_batch.role == PC5_BANK_FREE);
    assert(pc5_aio.jobs[1].bank == gpu_stage && !pc5_batch.active && !pc5_batch.mask && !pc5_batch.writing);
    post_gpu(396, 3);
    assert(pc5_aio.jobs[2].bank == gpu_spare && pc5_aio.pending == 3 && write_calls == before);
    check_cpu_storage(390, 0);
    reap(ALL);
    for (unsigned i = 0; i < 5; ++i) {
        ready = 0;
        pump_cpu();
        reap(ALL);
    }
    assert(pc5_aio.completed == 8 && pc5_aio.bytes == 390 * LEN);
    finish_queue();
}

static void cpu_loan_shutdown(void)
{
    begin_queue();
    cpu_pages(4, 200);
    assert(pc5_store.disk.reserved == 56);
    pump_cpu();
    pump_cpu();
    assert(live == 3 && pc5_store.disk.reserved == 56);
    check_cpu_storage(200, 0);
    unsigned before = write_calls;
    assert(__wine_ps5_swap_stop() && !pc5_defer_ready && !pc5_store.disk.reserved);
    assert(!__wine_ps5_deferred_pump(leave_vm, enter_vm));
    deny_read = 1;
    for (unsigned i = 4; i < 204; ++i) load_rw(i);
    deny_read = 0;
    load_rw(3);
    check_cpu_storage(0, 128);
    assert(pc5_swap_fd >= 0 && write_calls == before);
    ready = 2;
    assert(__wine_ps5_swap_stop() && pc5_aio.retired == 64 && pc5_swap_fd >= 0);
    ready = ALL;
    assert(!__wine_ps5_swap_stop() && pc5_aio.retired == 128 && pc5_swap_fd == -1);
    assert(!wait_calls && write_calls == before);
    finish_queue();
}
#endif

#ifdef PC5_TEST_AIO_MULTI
/* Hold the device busy at a deterministic clock value. A synthetic
 * long I/O must not depend on wall-clock scheduling or sleeping. */
static int busy_at(uint64_t usec)
{
    assert(!tick_count && !ready && live);
    tick_count = sizeof(ticks) / sizeof(ticks[0]);
    for (unsigned i = 0; i < tick_count; ++i) ticks[i] = usec;
    tick = 0;
    errno = EDOM;
    int pending = __wine_ps5_swap_poll();
    assert(errno == EDOM && tick);
    tick = tick_count = 0;
    return pending;
}

static void check_resume(unsigned depth)
{
    assert(pc5_aio.enabled && !pc5_aio.disabled && !pc5_aio.rc);
    assert(!pc5_aio.draining && !pc5_aio.errors && !pc5_aio.faults);
    assert(pc5_aio.resumes == 1 && pc5_aio_limit() == depth);
    assert(pc5_aio.ramp == (depth == WIDTH ? 0 : depth));
}

static void stall_live(unsigned elapsed)
{
    begin_queue();
    post_gpu(4, 3);
    if (elapsed) post_gpu(7, 3);
    unsigned count = 1 + elapsed;
    uint64_t now = pc5_io_stamp() / 1000;
    assert(now > 250000 && !pc5_aio.stalls && !pc5_aio.resumes && !pc5_aio.ramp);
    struct pc5_aio_job *job = &pc5_aio.jobs[0];
    job->start = (now - (elapsed ? 250000 : 1000)) * 1000;
    if (elapsed) {
        pc5_aio.jobs[1].start = (now - 1000) * 1000;
        assert(busy_at(now - 1) == 2);
    } else {
        /* The first 255 successful polls report a genuine busy state. */
        assert(!job->missed);
        for (unsigned i = 0; i < 255; ++i) assert(busy_at(now) == 1);
        assert(job->missed == 255);
    }
    assert(pc5_aio.enabled && !pc5_aio.disabled && !pc5_aio.stalls);
    assert(busy_at(now) == (int)count);
    assert(pc5_aio.enabled && !pc5_aio.disabled && pc5_aio.rc == -3);
    assert(pc5_aio.stalls == 1 && !pc5_aio.resumes && !pc5_aio.completed);
    assert(pc5_aio.late && pc5_aio.draining && !pc5_aio.ramp && pc5_aio_limit() == WIDTH);
    assert(!pc5_aio.errors && !pc5_aio.faults);
    assert(pc5_aio.submitted == count && job->pending && job->id == ids[0]);
    assert(__wine_ps5_swap_room() && pc5_defer_ready);
    assert(!__wine_ps5_deferred_pump(leave_vm, enter_vm) && !unlocked);
    assert(busy_at(now + 1) == (int)count && pc5_aio.stalls == 1);
}

static void recover_window(unsigned elapsed)
{
    stall_live(elapsed);
    struct pc5_stage_bank *b = pc5_banks + pc5_aio.jobs[0].bank;
    unsigned slot = b->base;
    deny_read = 1;
    load_rw(4);
    deny_read = 0;
    assert(b->writing == 7 && b->mask == 6 && !pc5_disk_is_free(&pc5_store.disk, slot));
    unsigned before = write_calls;
    post_gpu(10, 2);
    assert(pc5_aio.pending == 2 + elapsed && in_flight[1 + elapsed] && write_calls == before);
    /* Successfully writing all fresh requests must not clear the
     * outstanding timeout. Only retiring the late ID can do that. */
    reap(ALL ^ 1);
    assert(pc5_aio.completed == 1 + elapsed && live == 1 && pc5_aio.pending == 1);
    assert(pc5_aio.enabled && !pc5_aio.disabled && pc5_aio.rc == -3 && !pc5_aio.resumes);
    assert(pc5_aio.draining && !pc5_aio.ramp && pc5_aio_limit() == WIDTH);
    reap(ALL);
    assert(pc5_disk_is_free(&pc5_store.disk, slot) && pc5_aio.retired == 1);
    assert(pc5_aio.completed == elapsed + 2 && !pc5_pairs.held && pc5_defer_ready);
    check_resume(1);
    /* Empty polls and successful retirement of the old flight do not
     * contribute to the new window's graduation. */
    reap(0);
    check_resume(1);
    unsigned start = 12;
    const unsigned widths[] = {1, 1, 2, 4, 8};
    const unsigned next[] = {1, 2, 4, 8, 8};
    for (unsigned pass = 0; pass < sizeof(widths) / sizeof(widths[0]); ++pass) {
        unsigned width = widths[pass];
        unsigned done = pc5_aio.completed, groups = vector_deletes;
        ready = 0;
        for (unsigned i = 0; i < width; ++i) {
            post_gpu(start, 2);
            start += 2;
            assert(pc5_aio.pending == i + 1 && !pc5_pairs.queued);
            assert(__wine_ps5_swap_room() == (i + 1 < width));
            check_resume(width);
        }
        if (elapsed && width == 4) {
            reap(5);
            assert(pc5_aio.completed == done + 2);
            check_resume(4);
        }
        reap(ALL);
        assert(pc5_aio.completed == done + width);
        if (width > 1) assert(vector_deletes > groups);
        check_resume(next[pass]);
    }
    assert(pc5_aio.stalls == 1 && !pc5_aio.fallbacks && !wait_calls);
    finish_queue();
}

static void delayed_fifo(int damaged)
{
    struct backlog b = queue_two();
    uint64_t now = pc5_io_stamp() / 1000;
    assert(now > 250000);
    for (unsigned i = 0; i < WIDTH; ++i)
        pc5_aio.jobs[i].start = (now - (i == 3 || i == 6 ? 250000 : 1000)) * 1000;
    assert(busy_at(now) == WIDTH && pc5_aio.draining && pc5_aio.late);
    assert(pc5_aio.enabled && !pc5_aio.disabled && pc5_pairs.queued == 2 && !pc5_pairs.discarded);
    assert(!__wine_ps5_deferred_pump(leave_vm, enter_vm) && !wait_calls);
    deny_read = 1;
    load_rw(33);
    deny_read = 0;
    assert(b.first->writing == 7 && b.first->mask == 5 && b.second->writing == 7);
    /* Keep the second late ID live. The queue still services a previously
     * sealed prefix as soon as there is an independently available ID. */
    if (damaged) short_mask = 1u << 3;
    reap(1u << 3);
    if (damaged) check_live_fault();
    else assert(pc5_aio.draining && !pc5_aio.resumes && pc5_aio_limit() == WIDTH);
    assert(pc5_pairs.queued == 2 && !pc5_pairs.discarded);
    short_mask = 0;
    pump_one(b.first, 1);
    assert(live == ALL && pc5_aio.pending == WIDTH);
    reap(ALL);
    if (damaged) check_live_fault();
    else check_resume(1);
    pump_one(b.second, 0);
    reap(ALL);
    if (damaged) check_live_fault();
    else check_resume(1);
    assert(pc5_aio.retired == 1 && pc5_pairs.posted == 2 && !pc5_pairs.discarded);
    assert(pc5_aio.completed == 10u - (unsigned)damaged && write_calls == b.writes);
    finish_queue();
}

enum stall_error {
    STALL_SHORT, STALL_ABORT, STALL_STOP, STALL_DELETE, STALL_POLL,
    STALL_CLOCK_MISSING, STALL_CLOCK_REVERSE, STALL_POLL_LIMIT
};

static void isolated_failure(enum stall_error mode)
{
    /* A failed delete intentionally pins the last buffer until exit.
     * Also isolate shutdown so it cannot disable subsequent fixtures. */
    pid_t child = fork();
    assert(child >= 0);
    if (child) {
        int status;
        assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
        return;
    }
    if (mode >= STALL_CLOCK_MISSING) {
        begin_queue();
        post_gpu(4, 3);
        uint64_t now = pc5_io_stamp() / 1000;
        pc5_aio.jobs[0].start = now * 1000;
        if (mode == STALL_POLL_LIMIT) {
            pc5_aio.jobs[0].missed = 255;
            scalar_poll_error = 1;
        }
        assert(busy_at(mode == STALL_CLOCK_MISSING ? 0 :
                       mode == STALL_CLOCK_REVERSE ? now - 1 : now) == 1);
        scalar_poll_error = 0;
    } else {
        stall_live(0);
        short_mask = mode == STALL_SHORT;
        abort_mask = mode == STALL_ABORT;
        uncertain = mode == STALL_DELETE;
        if (mode == STALL_STOP) assert(__wine_ps5_swap_stop());
        if (mode == STALL_POLL) {
            scalar_poll_error = 1;
            assert(__wine_ps5_swap_poll() == 1);
            scalar_poll_error = 0;
        }
    }
    ready = ALL;
    assert(__wine_ps5_swap_poll() == (mode == STALL_DELETE));
    assert(!live && !terminal && !pc5_aio.resumes);
    if (mode == STALL_STOP) {
        assert(!pc5_aio.enabled && pc5_aio.disabled && !pc5_defer_ready);
        assert(!__wine_ps5_swap_room() && !__wine_ps5_swap_stop());
        finish_queue();
        _exit(0);
    }
    check_live_fault();
    if (mode == STALL_DELETE) {
        assert(pc5_pairs.held == 1 && pc5_aio.jobs[0].id < 0 && pc5_aio.pending == 1);
        assert(pc5_swap_fd >= 0);
    }
    if (mode == STALL_SHORT || mode == STALL_ABORT || mode == STALL_DELETE) {
        deny_read = 1;
        for (unsigned i = 4; i < 7; ++i) load_rw(i);
        deny_read = 0;
    }
    short_mask = abort_mask = uncertain = ready = 0;
    unsigned writes = write_calls, completed = pc5_aio.completed;
    post_gpu(8, 3);
    assert(live == (mode == STALL_DELETE ? 2u : 1u) && write_calls == writes);
    ready = ALL;
    assert(__wine_ps5_swap_poll() == (mode == STALL_DELETE));
    assert(pc5_aio.completed == completed + 1 && !pc5_aio.resumes);
    assert(!__wine_ps5_swap_stop() && !pc5_aio.enabled && pc5_aio.disabled && !live);
    if (mode != STALL_DELETE) finish_queue();
    _exit(0);
}
#endif

static void drain_queue(void)
{
    fill_queue();
    deny_read = 1;
    for (unsigned i = 4; i < 28; ++i) load_rw(i);
    deny_read = 0;
    load_rw(3);
    assert(!pc5_store_active() && pc5_store.disk.used == 24 && pc5_swap_fd >= 0);
    errno = EDOM;
    ready = 0x35;
    assert(__wine_ps5_swap_stop() && errno == EDOM && live == 0xca && pc5_aio.retired == 12);
    assert(!pc5_aio.enabled && pc5_aio.disabled && !__wine_ps5_swap_room());
    ready = 0x4a;
    assert(__wine_ps5_swap_stop() && live == 0x80 && pc5_aio.retired == 21);
    ready = ALL;
    assert(!__wine_ps5_swap_stop() && !live && pc5_aio.retired == 24);
    assert(pc5_aio.completed == WIDTH && pc5_swap_fd == -1);
    finish_queue();
}

int main(void)
{
    char dir[] = "/tmp/pc5-wide-XXXXXX";
    assert(mkdtemp(dir) && snprintf(name, sizeof(name), "%s/pages", dir) > 0);
    for (unsigned i = 0; i < N; ++i) {
        address[i] = UINT64_C(0x230000000) + i * LEN;
        for (unsigned j = 0; j < LEN; ++j) source[i][j] = (unsigned char)(j * 29 + i);
#if defined(PC5_TEST_CPU_LOANS) && defined(PC5_TEST_AIO_WAIT)
        source[i][LEN - 3] ^= (unsigned char)(i >> 8);
#endif
    }
    alarm(30);
    for (unsigned mode = 1; mode <= 4; ++mode) failed_probe(mode);
    saturated_reuse();
    all_completion_orders();
    mixed_writers();
    for (int mode = 1; mode <= 3; ++mode) failed_poll(mode);
    failed_writes();
    for (int mode = 0; mode <= 3; ++mode) failed_delete(mode);
#ifdef PC5_TEST_AIO_WAIT
    backpressure(0, 1);
    backpressure(1, 0);
    backpressure(1, 1);
    rejected_wait(0);
    rejected_wait(1);
    gpu_drains_backlog();
    drop_backlog();
    drop_tail();
    commit_queue();
    ambiguous_backlog();
#ifdef PC5_TEST_AIO_MULTI
    recover_window(0);
    recover_window(1);
    delayed_fifo(0);
    delayed_fifo(1);
    for (int mode = STALL_SHORT; mode <= STALL_POLL_LIMIT; ++mode) isolated_failure(mode);
    puts("AIO recovery: 256 busy polls, 250 ms, live submissions, 1/2/4/8 ramp and isolated faults passed");
    for (int i = 0; i < 5; ++i) multi_probe_suite(i);
    multi_split(1);
    multi_split(4);
    multi_pulse();
    multi_retirement_error();
    for (int i = 0; i < 3; ++i) multi_probe_conflict(i);
    for (int mode = MULTI_EMPTY; mode <= MULTI_MISSING; ++mode) {
        multi_ambiguous(mode, 0);
        if (mode != MULTI_BUSY) multi_ambiguous(mode, 1);
    }
    puts("Multiple submission: scratch validation, independent retirement, ID reuse, collisions and quarantine passed");
#endif
    puts("Wide AIO: queued banks, bounded wait, late completion, FIFO drain, dropped and ambiguous requests passed");
#ifdef PC5_TEST_CPU_LOANS
    cpu_loan_window();
    cpu_loan_empty();
    cpu_loan_reuse();
    cpu_loan_spare();
    cpu_loan_refusal();
    cpu_loan_gpu_unlock();
    cpu_loan_shutdown();
    puts("CPU loans: six banks, five native requests, last spare, pinning, unreserve and shutdown passed");
#endif
#endif
    drain_queue();
    alarm(0);
    assert(!rmdir(dir));
    puts("Wide AIO: verified depth 1/8, 256 completion subsets, reuse, saturation, mixed banks, errors and shutdown passed");
    return 0;
}
