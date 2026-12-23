/* SPDX-License-Identifier: GPL-3.0-or-later */
static int pending, polls_aio;
static unsigned long long poll_cost;
static int __wine_ps5_swap_room(void);
#define main demand_zero_suite
#include "test_wine_demand_zero.c"
#undef main

static int __wine_ps5_swap_room(void)
{
    ++polls_aio;
    model_clock += poll_cost;
    return pending == 1;
}

enum { MIB = 1 << 20, SIZE = 64 * MIB };
static const SIZE_T page = host_page_size, pool = (SIZE_T)12 << 30;
static const ULONG64 period = 250000000;

static void setup(struct file_view *view)
{
    owner = view;
    loader = 1;
    model_len = view->size = (SIZE_T)MODEL_PAGES * page;
    model_clock = UINT64_C(200000000000);
    free_pool = 26 * MIB;
    largest_extent = 7 * page;
    ps5_peak_gpu = 892 * MIB;
    ps5_gpu_seen = model_clock;
    ps5_peak_until = model_clock + UINT64_C(120000000000);
    ps5_out = ps5_next_feedback = 3000;
    ps5_in = ps5_next_restore = 2000;
    ps5_cold_sample(model_clock);
    ps5_churn.until = model_clock + UINT64_C(2000000000);
    budget = 0;
    set_page_vprot(start, model_len, PS5_ZERO_RW);
    host_prot_record(start, model_len, PS5_ZERO_READY);
    for (unsigned i = 0; i < MODEL_PAGES; ++i) {
        contents[i] = (unsigned char)(i ^ (i >> 8) ^ 0x53u);
        live[i] = 1;
        ps5_queue_page(start + i * page);
    }
    ps5_private_low = (UINT_PTR)start;
    ps5_private_high = (UINT_PTR)start + model_len;
    memset(ps5_private_regions, 0xff, sizeof(ps5_private_regions));
    assert(ps5_prepare_io(start, page));
    assert(*host_prot_entry((UINT_PTR)start / page, 0) == PS5_ZERO_PINNED);
    host_prot_record(start + page, page, PS5_ZERO_HOT);
    ps5_protect_refault(start + page);
    assert(!ps5_burst_sample(model_clock));
}

static void verify(void)
{
    assert(!ps5_urgent_out && !ps5_fault_errors && !batch_open && !ps5_walking);
    assert(live[0] && live[1] && !was_saved[0] && !was_saved[1]);
    assert(ps5_zero_prepare(start, model_len));
    for (unsigned i = 0; i < MODEL_PAGES; ++i)
        assert(live[i] && !was_saved[i] && contents[i] == (unsigned char)(i ^ (i >> 8) ^ 0x53u));
}

static void quiet(void)
{
    /* First touches, speculative donor pages and small allocation volume
     * are deliberately independent from the mandatory demand counters. */
    zero_filled += 128 * MIB;
    ps5_exchange_pages += 3200;
    ps5_exchange_extra += 2800;
    ps5_exchange_failed += 300;
    for (unsigned i = 0; i < 16; ++i) __wine_ps5_gpu_budget(8 * MIB);
    model_clock += period;
    ULONG64 old = ps5_out;
    __wine_ps5_private_pulse();
    assert(!ps5_burst.active && !ps5_burst.pulses && ps5_out == old);
    assert(ps5_idle_target == 16 * MIB);
    /* A verified fit and an initial shortage covered by clean release
     * cannot train a future shortage. */
    free_pool = SIZE + 2 * MIB;
    __wine_ps5_gpu_budget(SIZE);
    clean_pool = SIZE + 2 * MIB;
    free_pool = 0;
    __wine_ps5_gpu_budget(SIZE);
    assert(!ps5_burst_sample(model_clock) && ps5_out == old);
    /* An incomplete positive probe alone is not evidence of a deficit. */
    walk_status = 1;
    force_recount = 1;
    competing = 1;
    recount_base = 2 * MIB;
    clean_pool = 0;
    batch_ns = 2000000;
    assert(!recover_complete(SIZE));
    assert(!ps5_burst_sample(model_clock));
    puts("Wine burst model: excluded traffic, extra captures, failures, clean fits and incomplete walks");
}

static void gpu(void)
{
    free_pool = 0;
    batch_ns = 2000000;
    ULONG64 begin = model_clock;
    unsigned old = batches;
    __wine_ps5_gpu_budget(SIZE);
    assert(ps5_burst.wide && !ps5_urgent_out);
    /* 64 MiB + the original 8 MiB margin. The same request using
     * 32-page batches only would have needed 144 batches at this rate. */
    assert(budget * page == SIZE + 8 * MIB && batches - old == 73);
    assert(model_clock - begin == UINT64_C(146000000));
    assert(ps5_burst_sample(model_clock) && ps5_burst.gpu == SIZE);
    /* A failed primary placement and the repeat stay one peak. */
    ps5_burst_request(SIZE + 32 * page, model_clock);
    assert(ps5_burst_sample(model_clock) && ps5_burst.gpu == SIZE + 32 * page);
    assert(ps5_burst_target(pool, 26 * MIB) == SIZE + 24 * MIB + 32 * page);
    /* A pending physical retry owns admission, including during churn. */
    unsigned ticket = ps5_retry_begin(model_clock, SIZE, FALSE);
    ps5_backoff_ns = model_clock + UINT64_C(1500000000);
    free_pool = 26 * MIB;
    model_clock += 40000000;
    old = batches;
    __wine_ps5_private_pulse();
    assert(old == batches);
    __wine_ps5_gpu_retry_done(ticket);
    batch_ns = 1000000;
    unsigned original = budget;
    const SIZE_T goal = SIZE + 24 * MIB + 32 * page;
    for (unsigned i = 0; i < 105; ++i) {
        model_clock += 20000000;
        free_pool = 26 * MIB + (budget - original) * page;
        unsigned before = budget;
        __wine_ps5_private_pulse();
        assert(budget - before <= 64 && !ps5_urgent_out && !ps5_pulse_io);
        if (free_pool >= goal) assert(budget == before);
    }
    assert(ps5_burst.pulses && free_pool == goal && ps5_burst.saved == goal - 26 * MIB);
    printf("Wine burst model: 64 MiB deficit in 73 batches, rebuilt %zu KiB without HOT or pinned victims\n",
           (size_t)(ps5_burst.saved >> 10));
    model_clock += 2 * UINT64_C(1000000000);
    assert(!ps5_burst_sample(model_clock) && !ps5_idle_debt && !ps5_burst.high);
}

static void cpu(void)
{
    /* Explicit counters model successful mandatory replacements. Neither
     * restore prefetch nor seven extra captures per exchange enter this rate. */
    ps5_exchange_zero += 64;
    ps5_exchange_restore += 64;
    ps5_exchange_pages += 1024;
    model_clock += period;
    assert(ps5_burst_sample(model_clock) && ps5_burst.pages == 128);
    assert(ps5_burst.cpu == 8 * MIB && !ps5_burst.gpu);
    assert(ps5_burst_target(pool, 17 * MIB) == 32 * MIB);
    assert(ps5_burst_target(pool, 28 * MIB) == 32 * MIB);
    assert(ps5_burst_target(pool, 33 * MIB) == 24 * MIB);
    assert(ps5_burst_target(pool, 28 * MIB) == 24 * MIB);
    ps5_exchange_restore += 3220;
    model_clock += period;
    assert(ps5_burst_sample(model_clock) && ps5_burst.cpu == 32 * MIB);
    assert(ps5_burst_target(pool, 26 * MIB) == 56 * MIB);
    ps5_backoff_ns = model_clock + UINT64_C(2000000000);
    ps5_slow_streak = 4;
    __wine_ps5_private_pulse();
    assert(ps5_burst.pulses == 1 && budget == PS5_CLUSTER);
    model_clock += UINT64_C(1000000000);
    assert(!ps5_burst_sample(model_clock) && !ps5_burst.pages && !ps5_idle_debt);
    /* A more sustained input of about 536 mandatory replacements per
     * second is enough to prevent the old 24 MiB ceiling from winning. */
    for (unsigned i = 0; i < 24; ++i) {
        ps5_exchange_restore += 134;
        model_clock += period;
        assert(ps5_burst_sample(model_clock) && ps5_burst.pages == 134);
        assert(ps5_burst_target(pool, 15 * MIB) == 24 * MIB + 536 * page);
    }
    /* The same timestamps are a peak, never an additive second request. */
    ps5_burst_request(SIZE, model_clock);
    ps5_burst_request(SIZE, model_clock);
    assert(ps5_burst_sample(model_clock) && ps5_burst.gpu == SIZE);
    assert(ps5_burst_target(pool, 26 * MIB) == 88 * MIB + 536 * page);
    assert(!ps5_burst.refill || ps5_burst.low < ps5_burst.high);
    puts("Wine burst model: CPU-only demand, rate ceiling, hysteresis and expiry passed");
}

static void limits(void)
{
    /* Slow or flat partial physical samples cannot generate an arbitrary
     * amount of new I/O. Exclude a stale giant request from the peak. */
    ps5_burst_request((SIZE_T)1531 * MIB, model_clock);
    assert(!ps5_burst_sample(model_clock));
    ps5_burst_request(128 * MIB, model_clock);
    assert(ps5_burst_sample(model_clock));
    assert(ps5_burst_target(pool, 0) == 128 * MIB);
    ps5_burst.allowance = 127 * MIB;
    free_pool = 0;
    batch_ns = 1000000;
    for (unsigned i = 0; i < 20; ++i) {
        model_clock += 30000000;
        __wine_ps5_private_pulse();
    }
    assert(ps5_burst.saved == MIB && ps5_burst.allowance == 128 * MIB);
    assert(!ps5_burst_target(pool, 0));
    model_clock -= UINT64_C(1000000000);
    assert(!ps5_burst_sample(model_clock));
    ps5_exchange_zero += 5000;
    model_clock += UINT64_C(1200000000);
    assert(!ps5_burst_sample(model_clock));
    puts("Wine burst model: flat measurements, 128 MiB cap, stale samples and backwards clock passed");
}

static void small(void)
{
    /* Two nearby physical refusals are a peak, not additive debt. */
    ps5_short_recovery(MIB, model_clock);
    model_clock += 1000000;
    ps5_short_recovery(9175040, model_clock);
    assert(!ps5_burst_sample(model_clock));
    model_clock += 32000000;
    ps5_short_recovery(4063232, model_clock);
    assert(ps5_burst_sample(model_clock) && ps5_burst.gpu == 9175040);
    assert(ps5_burst_target(pool, 0) == 24 * MIB + 9175040);
    free_pool = MIB;
    batch_ns = 1000000;
    __wine_ps5_private_pulse();
    assert(budget && budget <= PS5_CLUSTER && ps5_burst.saved == budget * page);
    SIZE_T paid = ps5_burst.allowance;
    model_clock += 20000000;
    ps5_short_recovery(4063232, model_clock);
    assert(ps5_burst_sample(model_clock) && ps5_burst.allowance == paid);
    model_clock += 750000000;
    assert(!ps5_burst_sample(model_clock) && !ps5_burst.short_peak && !ps5_idle_debt);
    ps5_short_recovery(8 * MIB, model_clock);
    model_clock += period + 1;
    ps5_short_recovery(8 * MIB, model_clock);
    assert(!ps5_burst_sample(model_clock));
    puts("Wine small burst: physical peak, capped pulse, no double debt, expiry and isolated samples passed");
}

/* Model a burst of first touches at the first VM handoff. The total
 * request and interval bounds are taken from R120, timings are synthetic. */
static void compete_for_slack(void)
{
    if (!ps5_foreground || !budget) return;
    zero_filled += 16 * page;
    recount_base -= 16 * page;
    on_release = NULL;
}

static void handoff(void)
{
    const SIZE_T request = 46661632, observed = 48971776;
    assert(ps5_contested_fit(request, observed, 0, TRUE));
    assert(!ps5_contested_fit(request, 37797888, 0, TRUE));
    assert(!ps5_contested_fit(request, request + 2 * MIB - page, 0, TRUE));
    assert(!ps5_contested_fit(request, observed, 1, TRUE));
    assert(!ps5_contested_fit(request, observed, 0, FALSE));
    assert(!ps5_contested_fit(8 * MIB, observed, 0, TRUE));
    assert(!ps5_contested_fit(512 * MIB, 600 * MIB, 0, TRUE));
    /* One group of 32, then 39 of 64. A second physical pass sees
     * exactly the measured peak, short of the speculative watermark. */
    force_recount = 1;
    recount_base = observed + 16 * page - (32 + 39 * 64) * page;
    batch_ns = 10000000;
    on_release = compete_for_slack;
    unsigned ticket = __wine_ps5_gpu_recover(request);
    assert(!on_release && ticket > 1 && ps5_retry_owner == ticket);
    assert(ps5_transfer_active() && !ps5_foreground && !batch_open);
    assert(physical_free() >= request + 2 * MIB && physical_free() < request + request / 8);
    assert(recount_calls == 3 && !ps5_fault_errors);
    __wine_ps5_gpu_retry_done(ticket);
    assert(!ps5_retry_owner && !ps5_transfer_active());
    printf("Wine contested fit: %zu bytes, current %zu, groups %u, probes %u, protected retry passed\n",
           request, physical_free(), batches, recount_calls);
    force_recount = batch_ns = 0;
}

static void single_lane(void)
{
    /* Identical active pressure with a full native queue. Only one
     * ordinary 32/64-page capture is allowed on each title tick. */
    free_pool = 4 * MIB;
    pending = 2;
    batch_ns = 800000;
    ps5_burst_request(SIZE, model_clock);
    for (unsigned i = 0; i < 4; ++i) {
        model_clock += 16000000;
        __wine_ps5_private_pulse();
    }
    assert(polls_aio == 2 && idle_batches == 4 && ps5_burst.pulses == 4);
    assert(budget == 192 && ps5_burst.saved == 192 * page && ps5_burst.allowance == 192 * page);
    puts("Wine pulse cadence: 192 pages over four model ticks with a full AIO queue");
}

static void cadence(void)
{
    /* Model the title tick, actual VM handoff and one remaining AIO
     * slot. The two training groups may not issue a second capture. */
    free_pool = 4 * MIB;
    pending = 1;
    batch_ns = 800000;
    ps5_burst_request(SIZE, model_clock);
    unsigned old = budget;
    for (unsigned i = 0; i < 4; ++i) {
        model_clock += 16000000;
        unsigned before = budget;
        __wine_ps5_private_pulse();
        assert(budget - before == (i < 2 ? 32 : 128));
    }
    assert(polls_aio == 2 && idle_batches == 6 && ps5_burst.pulses == 4);
    assert(budget - old == 320 && ps5_burst.saved == 320 * page && ps5_burst.allowance == 320 * page);
    assert(ps5_idle_saved == ps5_burst.saved && ps5_idle_calls == 4);
    assert(ps5_idle_debt + 320 * page == ps5_idle_target - free_pool);
    /* A slower full capture can admit a half width under the same
     * clock. A busy queue, disabled AIO or expensive poll cannot. */
    for (unsigned i = 0; i < 12; ++i) {
        ps5_burst.fast = 2; /* Independent trials after training. */
        unsigned before = budget;
        model_clock += 20000000;
        batch_ns = i == 0 ? 1100000 : i == 4 ? 1450000 : 800000;
        poll_cost = i == 3 ? 500000 : 0;
        pending = i == 1 ? 0 : i == 2 ? 2 : 1;
        ps5_backoff_ns = i == 5 ? model_clock + 8000000 : 0;
        ps5_cold.backoff = i == 6 ? model_clock + 8000000 : 0;
        ps5_churn.sample_in = i == 7 ? 400 : 0;
        ps5_churn.sample_out = 100;
        ps5_churn.until = model_clock + 50000000;
        ps5_slow_streak = i == 8 ? 2 : 0;
        if (i == 9) {
            ps5_burst.allowance = ps5_burst.high - 96 * page;
            ps5_idle_debt = 96 * page;
        }
        if (i == 10) {
            ps5_burst.allowance = ps5_burst.high - 80 * page;
            ps5_idle_debt = 80 * page;
        }
        if (i == 11) {
            ps5_idle_debt = 0;
            ps5_burst.allowance = ps5_burst.high;
        }
        ps5_check_ns = model_clock + 60000000;
        __wine_ps5_private_pulse();
        if (!i) assert(!ps5_burst.fast); /* 2.2 ms with a fixed per-batch service cost. */
        assert(budget - before == (i == 0 || i == 9 ? 96 : i == 11 ? 0 : 64));
        assert(ps5_burst.allowance <= ps5_burst.high);
        assert(!ps5_urgent_out && !ps5_pulse_io && !ps5_walking && !batch_open);
    }
    assert(!ps5_idle_debt && ps5_idle_saved == ps5_burst.saved && ps5_burst.saved == budget * page);
    puts("Wine pulse cadence: 320 vs 192 pages over four model ticks, queue limits, cost and refault guards passed");
}

static void slow(void)
{
    /* A slow batch must not widen. A failed idle batch must respect
     * error backoff even while the recent demand signal is still live. */
    batch_ns = 5000000;
    free_pool = 0;
    __wine_ps5_gpu_budget(SIZE);
    assert(!ps5_burst.wide && ps5_out > 3000 && budget * page < SIZE);
    batch_error = 1;
    model_clock += 40000000;
    __wine_ps5_private_pulse();
    assert(ps5_fault_errors == 1 && ps5_burst.hold > model_clock && ps5_burst.pulses == 1);
    unsigned old = batches;
    batch_error = 0;
    model_clock += 500000000;
    __wine_ps5_private_pulse();
    assert(batches == old && ps5_burst.pulses == 1);
    puts("Wine burst model: slow budget remains narrow and write error suppresses idle refill");
}

int main(int argc, char **argv)
{
    struct file_view view = {VPROT_READ | VPROT_WRITE, TRUE, start, LENGTH};
    assert(argc == 2);
    setup(&view);
    if (!strcmp(argv[1], "quiet")) quiet();
    else if (!strcmp(argv[1], "gpu")) gpu();
    else if (!strcmp(argv[1], "cpu")) cpu();
    else if (!strcmp(argv[1], "handoff")) handoff();
    else if (!strcmp(argv[1], "limits")) limits();
    else if (!strcmp(argv[1], "small")) small();
    else if (!strcmp(argv[1], "single")) single_lane();
    else if (!strcmp(argv[1], "cadence")) cadence();
    else if (!strcmp(argv[1], "slow")) slow();
    else return 2;
    if (!batch_error && !ps5_fault_errors) verify();
    return 0;
}
