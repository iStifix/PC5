/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Reuse the real Wine page history, protection cache and locked capture.
 * Only the physical pool query needs to reflect the fixture's released
 * clean pages and the capacity returned by each individual sample. */
#define main demand_zero_reference
#include "test_wine_demand_zero.c"
#undef main

enum { P = host_page_size, REQUEST = 257 * P, N = 8192, HOT = 258, PIN = 259 };
static unsigned samples, invalid_at, closing_at;
static SIZE_T sampled_goal;
static ULONG64 clock_change;

static SIZE_T rescue_sample(SIZE_T n, SIZE_T *pool, SIZE_T *extent)
{
    assert(n && !extent);
    sampled_goal = n;
    ++samples;
    if (samples == closing_at) ps5_closing = 1;
    if (samples == 1) model_clock += clock_change;
    *pool = samples == invalid_at ? 0 : (SIZE_T)12 << 30;
    return physical_free();
}

#define __wine_ps5_pool_available rescue_sample
#ifndef ROUND_SIZE
#define ROUND_SIZE(addr,size,mask) (((SIZE_T)(size) + ((UINT_PTR)(addr) & (mask)) + (mask)) & ~(UINT_PTR)(mask))
#endif
#include "commit_reclaim.inc"
#undef __wine_ps5_pool_available

static char *address_of(unsigned i) { return start + (SIZE_T)i * P; }
static BYTE marker(unsigned i) { return *host_prot_entry((UINT_PTR)address_of(i) >> 14, 0); }

static void setup(unsigned count)
{
    static struct file_view view;
    assert(count <= N && !batch_open && !ps5_exclude_first && !ps5_exclude_end);
    view = (struct file_view){VPROT_READ | VPROT_WRITE, TRUE, start, N * P};
    owner = &view;
    model_len = view.size;
    loader = force_recount = model_spans = 1;
    model_clock = UINT64_C(1000000000);
    capture_ns = batch_ns = batch_stop = clock_change = 0;
    samples = invalid_at = closing_at = sampled_goal = 0;
    ps5_walking = ps5_foreground = ps5_pulse_io = ps5_closing = 0;
    ps5_fault_errors = ps5_commit_saved = ps5_urgent_out = ps5_scanned = ps5_out = 0;
    ps5_recent_count = ps5_recent_head = ps5_depth = 0;
    ps5_head = PS5_HISTORY - 2;
    clean_pool = reclaim_spent = stolen_clean = recount_base = free_pool = 0;
    budget = recovery_budget = paired_credits = batches = model_groups = 0;
    batch_error = io_error = 0;
    set_page_vprot(start, model_len, PS5_ZERO_RW);
    host_prot_record(start, model_len, PS5_ZERO_READY);
    host_prot_record(address_of(HOT), P, PS5_ZERO_HOT);
    host_prot_record(address_of(PIN), P, PS5_ZERO_PINNED);
    for (unsigned i = 0; i < N; ++i) {
        live[i] = 1;
        was_saved[i] = 0;
        contents[i] = (unsigned char)(i ^ 0x6d);
        if (i < count) ps5_queue_page(address_of(i));
    }
    for (unsigned i = 0; i <= PS5_HOT_KEEP; ++i) ps5_protect_refault(address_of(HOT));
}

static BOOL reclaim(void *addr, SIZE_T bytes, SIZE_T fresh, unsigned phase)
{
    mutex_lock(&virtual_mutex);
    BOOL ok = ps5_commit_reclaim(addr, bytes, fresh, phase);
    mutex_unlock(&virtual_mutex);
    assert(!batch_open && !ps5_exclude_first && !ps5_exclude_end && !model_groups);
    assert(!ps5_urgent_out && !ps5_recent_head && ps5_recent_count == PS5_HOT_KEEP + 1);
    assert(live[HOT] && live[PIN] && marker(HOT) == PS5_ZERO_HOT && marker(PIN) == PS5_ZERO_PINNED);
    assert(ps5_commit_saved == (SIZE_T)budget * P);
    return ok;
}

static void check_target(unsigned pages)
{
    unsigned seen[258] = {0};
    for (unsigned i = 0; i < ps5_depth; ++i) {
        UINT_PTR id = ps5_history[(ps5_head + i) & (PS5_HISTORY - 1)];
        UINT_PTR pos = id - ((UINT_PTR)start >> 14);
        if (pos < pages) ++seen[pos];
    }
    for (unsigned i = 0; i < pages; ++i) {
        assert(seen[i] == 1 && live[i] && !was_saved[i] && marker(i) == PS5_ZERO_READY);
        assert(contents[i] == (unsigned char)(i ^ 0x6d));
    }
}

static void test_physical_shortage(void)
{
    _Static_assert(REQUEST == 4210688, "observed commit size");
    setup(N);
    assert(!physical_free() && reclaim(start, REQUEST, REQUEST, 0));
    assert(sampled_goal == REQUEST && physical_free() == REQUEST && batches == 5);
    assert(budget == 257 && ps5_out == 257 && !ps5_fault_errors);
    check_target(257);
    /* The first donor immediately follows the right edge. */
    assert(was_saved[257] && marker(257) == PS5_ZERO_SAVED);
    for (unsigned i = 0; i < N; ++i) {
        if (!was_saved[i]) continue;
        assert(!live[i] && stored[i] == (unsigned char)(i ^ 0x6d));
        assert(!__wine_ps5_load_rw(address_of(i)));
    }
    assert(!budget);

    setup(N);
    /* Both edge pages are shared with neighbouring Windows pages.
     * The hint queue wraps, and the target crosses a protection leaf. */
    assert(reclaim(start + page_size, REQUEST, REQUEST, 2));
    assert(sampled_goal == 258 * P && budget == 258 && batches == 5);
    check_target(258);
    assert(was_saved[260] && !was_saved[257]);

    setup(N);
    assert(reclaim(start, REQUEST, 3 * P, 0));
    assert(sampled_goal == 4 * P && budget == 4);
    check_target(257);
    setup(N);
    assert(reclaim(start, REQUEST, 3 * P, 1));
    assert(sampled_goal == REQUEST && budget == 257);
    check_target(257);
}

static void test_clean_and_failed_samples(void)
{
    setup(N);
    recount_base = REQUEST;
    assert(reclaim(start, REQUEST, REQUEST, 0) && samples == 1 && !batches && !budget);
    setup(N);
    clean_pool = REQUEST + P;
    assert(reclaim(start, REQUEST, REQUEST, 0));
    assert(samples == 2 && clean_pool == P && !batches && !budget && physical_free() == REQUEST);
    setup(N);
    recount_base = P;
    clean_pool = 250 * P;
    stolen_clean = 2 * P;
    assert(reclaim(start, REQUEST, REQUEST, 0));
    assert(samples == 2 && budget == 8 && physical_free() == REQUEST);
    check_target(257);
    for (unsigned i = 1; i <= 2; ++i) {
        setup(N);
        clean_pool = P;
        invalid_at = i;
        assert(!reclaim(start, REQUEST, REQUEST, 0) && samples == i && !batches && !budget);
    }
}

static void test_limits(void)
{
    setup(512);
    assert(!reclaim(start, REQUEST, REQUEST, 0) && !budget && !ps5_scanned);
    setup(0);
    for (unsigned i = 0; i < 600; ++i) ps5_queue_page(address_of(i % 257));
    assert(!reclaim(start, REQUEST, REQUEST, 0));
    assert(ps5_depth == 600 && ps5_scanned == 8 * 8 * PS5_CLUSTER && !budget && !batches);
    /* Even continuous trickle progress must not defeat the pass limit.
     * Each group contains exactly one usable page after 255 stale hints. */
    setup(0);
    for (unsigned i = 0; i < 68; ++i) {
        for (unsigned j = 1; j < 8 * PS5_CLUSTER; ++j) ps5_queue_page(address_of(PIN));
        ps5_queue_page(address_of(260 + i));
    }
    assert(reclaim(start, REQUEST, REQUEST, 0));
    assert(batches == 64 && budget == 64 && ps5_scanned == 64 * 8 * PS5_CLUSTER);
    assert(live[324] && ps5_depth == 4 * 8 * PS5_CLUSTER);
    setup(N);
    io_error = 1;
    assert(!reclaim(start, REQUEST, REQUEST, 0) && ps5_fault_errors && !budget && batches == 1);
    check_target(257);
    setup(N);
    batch_error = 1;
    assert(!reclaim(start, REQUEST, REQUEST, 0) && ps5_fault_errors && batches == 1);
    assert(budget == 64);
    check_target(257);
    setup(N);
    batch_ns = 32000000;
    batch_stop = model_clock + 64000000;
    assert(reclaim(start, REQUEST, REQUEST, 0));
    assert(batches == 2 && budget == 128 && model_clock == batch_stop);
    check_target(257);
    setup(N);
    clock_change = (ULONG64)-1;
    assert(!reclaim(start, REQUEST, REQUEST, 0) && !budget && !batches);
    setup(N);
    closing_at = 1;
    assert(!reclaim(start, REQUEST, REQUEST, 0) && !budget && !batches);
    setup(N);
    closing_at = 1;
    recount_base = REQUEST;
    assert(!reclaim(start, REQUEST, REQUEST, 0) && !budget && !batches);
    setup(N);
    closing_at = 2;
    clean_pool = REQUEST;
    assert(!reclaim(start, REQUEST, REQUEST, 0) && !budget && !batches);
    setup(N);
    assert(reclaim(address_of(N / 2), 64u << 20, 64u << 20, 0));
    assert(sampled_goal == 32u << 20 && budget == 2048 && batches == 32);
    setup(N);
    assert(!reclaim(start, 0, 0, 0));
    loader = 0;
    assert(!reclaim(start, REQUEST, REQUEST, 0));
    loader = ps5_foreground = 1;
    assert(!reclaim(start, REQUEST, REQUEST, 0));
    ps5_foreground = 0;
    ps5_pulse_io = 1;
    assert(!reclaim(start, REQUEST, REQUEST, 0));
    ps5_pulse_io = 0;
    ps5_walking = 1;
    assert(!reclaim(start, REQUEST, REQUEST, 0));
    ps5_walking = 0;
    ps5_closing = 1;
    assert(!reclaim(start, REQUEST, REQUEST, 0) && !samples && !batches);
}

/* A nested attempt may validate an already available tiny commitment.
 * It must neither enter a writer nor borrow from either FIFO. */
static void test_active_owner(void)
{
    for (unsigned busy=1; busy<=3; ++busy)
        for (unsigned pages=1; pages<=3; ++pages)
            for (unsigned scenario=0; scenario<5; ++scenario) {
                setup(N);
                ps5_foreground = busy & 1;
                ps5_pulse_io = !!(busy & 2);
                SIZE_T bytes = pages*P;
                char *from = start;
                if (scenario == 4) {
                    from += page_size;
                    bytes -= page_size;
                }
                recount_base = (pages-(scenario==1))*P;
                invalid_at = scenario == 2;
                closing_at = scenario == 3;
                assert(reclaim(from,bytes,bytes,0) == (scenario==0 || scenario==4));
                assert(samples==1 && sampled_goal==pages*P && !budget && !batches);
                assert(ps5_depth == N && !ps5_out && !reclaim_spent && !ps5_fault_errors);
                check_target(pages);
            }
    setup(N);
    ps5_foreground = 1;
    recount_base = 10*P;
    assert(!reclaim(start,3*P,2*P,0));
    assert(!reclaim(start,3*P,3*P,1));
    assert(!reclaim(start,3*P,3*P,2));
    assert(!reclaim(start + page_size,3*P,3*P,0));
    assert(!reclaim(start,4*P,4*P,0));
    ps5_walking = 1;
    assert(!reclaim(start,P,P,0));
    assert(!samples && !budget && !batches && !ps5_out && ps5_depth==N);
    puts("Tiny commit recovery passed active I/O and GPU owners with one bounded sample and no nested capture");
}

int main(void)
{
    test_physical_shortage();
    test_clean_and_failed_samples();
    test_limits();
    test_active_owner();
    puts("Wine commit rescue passed 257 pages, shared edges, cold hints, physical recount and bounded errors");
    return 0;
}
