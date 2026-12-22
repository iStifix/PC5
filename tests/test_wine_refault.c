/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Share the instrumented direct allocator and the real Wine helpers.
 * The model records a distinct payload byte and state per native page. */
#define main demand_zero_suite
#include "test_wine_demand_zero.c"
#undef main

enum { MIB = 1 << 20, KIB = 1024 };
static const SIZE_T capacity = (SIZE_T)12 << 30;
static const ULONG64 period = 250000000;
static const SIZE_T page = host_page_size;
static unsigned restored_count;

static unsigned char payload(unsigned i)
{
    return (unsigned char)((i * 31u) ^ (i >> 4) ^ 93u);
}

static void restore_pages(unsigned count)
{
    for (unsigned j = 0; j < count; ++j) {
        unsigned i = restored_count++;
        assert(was_saved[i] && !live[i]);
        assert(!ps5_fault_fill(start + i * page, page));
        assert(live[i] && !was_saved[i] && contents[i] == payload(i));
        assert(*host_prot_entry((UINT_PTR)(start + i * page) / page, 0) == PS5_ZERO_HOT);
    }
    model_resident += count * page;
}

static void fill_model(struct file_view *view)
{
    unsigned scanned;
    owner = view;
    loader = 1;
    model_len = view->size = (SIZE_T)MODEL_PAGES * page;
    model_clock = UINT64_C(4000000000);
    model_resident = (SIZE_T)5 << 30;
    free_pool = 26 * MIB;
    largest_extent = 112 * KIB;
    ps5_peak_gpu = 892 * MIB;
    ps5_peak_until = model_clock + UINT64_C(120000000000);
    ps5_gpu_seen = model_clock;
    budget = 0;
    set_page_vprot(start, model_len, PS5_ZERO_RW);
    host_prot_record(start, model_len, PS5_ZERO_READY);
    for (unsigned i = 0; i < MODEL_PAGES; ++i) {
        contents[i] = payload(i);
        live[i] = 1;
        ps5_queue_page(start + i * page);
    }
    /* Pre-existing stored pages are outside the new sampling window. */
    for (unsigned i = 0; i < 64; ++i)
        assert(ps5_take_batch(32, 4096, &scanned, FALSE) == 32);
    restore_pages(512);
    ps5_next_restore = ps5_in;
    ps5_next_feedback = ps5_out;
    assert(ps5_in == 512 && ps5_out == 2048);
    ps5_cold_sample(model_clock);
}

static void test_repeated_reads(void)
{
    /* Four small returns reach the threshold together. A one-time
     * restore or a cumulative count from a prior scene cannot enable it. */
    for (unsigned i = 0; i < 4; ++i) {
        restore_pages(8);
        model_clock += period;
        ps5_cold_sample(model_clock);
        assert(ps5_churn.sample_in == (i + 1) * 8 && !ps5_churn.sample_out);
        assert(!!ps5_churn_active(model_clock) == (i == 3));
    }
    /* The old combination of a 12 GiB pool and 16,704 KiB of small
     * traffic yields 853,248 KiB despite the low-memory policy. */
    ps5_small_peak = 16704 * KIB;
    ps5_small_until = model_clock + period;
    SIZE_T unbounded = ps5_cold_target(capacity, 96 * MIB, model_clock);
    assert(unbounded == 853248 * KIB);
    ULONG64 before = ps5_out;
    __wine_ps5_private_pulse();
    assert(!ps5_idle_debt && ps5_idle_target == 16 * MIB && ps5_churn.idle == 1);
    assert(ps5_out == before && !ps5_urgent_out && !ps5_fault_errors);
    ps5_private_commit_pressure(32 * MIB);
    assert(!ps5_goal && ps5_churn.commit && ps5_out == before);
    /* An aggregate fit with one MiB left has the 32-page headroom.
     * Do not force the full four-cluster synchronous margin here. */
    free_pool = 17 * MIB;
    __wine_ps5_gpu_budget(16 * MIB);
    assert(ps5_churn.budget == 1 && ps5_out == before);
    printf("Wine refault model: 853248 KiB speculative goal capped at %zu KiB with 26 MiB available\n",
           ps5_idle_target / KIB);

    /* Returning private pages alone is not new allocation growth. */
    restore_pages(522);
    model_clock += period;
    ps5_cold_sample(model_clock);
    assert(!ps5_cold.growth && !ps5_cold.extra && ps5_churn_active(model_clock));
    /* Distinct first touches still train the next healthy interval. */
    zero_filled += 12 * MIB;
    restore_pages(32);
    model_clock += period;
    ps5_cold_sample(model_clock);
    assert(!ps5_cold.growth && ps5_cold.extra == 96 * MIB);
}

static void test_refill_and_recovery(void)
{
    /* A series of samples just below and above the low watermark must
     * not cause oscillation between a high burst and no reclamation. */
    const unsigned available[] = { 26, 17, 16, 15, 17, 23, 24, 23, 17 };
    for (unsigned i = 0; i < sizeof(available) / sizeof(available[0]); ++i) {
        SIZE_T target = ps5_churn_target(capacity, available[i] * MIB, 96 * MIB, model_clock, TRUE);
        assert(target == (i >= 3 && i < 6 ? 24 : 16) * (SIZE_T)MIB);
    }
    free_pool = 15 * MIB;
    ps5_deadline_ns = ps5_pressure_next = ps5_check_ns = ps5_backoff_ns = 0;
    ps5_next_restore = ps5_in;
    ps5_next_feedback = ps5_out;
    ULONG64 old = ps5_out;
    __wine_ps5_private_pulse();
    assert(ps5_idle_target == 24 * MIB && ps5_idle_debt && ps5_out > old);
    assert(!ps5_urgent_out && ps5_churn_active(model_clock));

    old = ps5_out;
    free_pool = 16 * MIB + 31 * page;
    __wine_ps5_gpu_budget(16 * MIB);
    assert(ps5_out > old && ps5_churn.budget == 1);
    old = ps5_out;
    free_pool = 12 * MIB;
    __wine_ps5_gpu_budget(16 * MIB);
    assert(ps5_out > old && !ps5_urgent_out);

    /* A genuine driver refusal retains the original physical recount
     * and permission to evict cold pages and retry exactly once. */
    force_recount = 1;
    recovery_budget = budget;
    recount_base = 0;
    old = ps5_out;
    assert(recover_complete(8 * MIB));
    assert(physical_free() >= 8 * MIB && ps5_out > old && !ps5_urgent_out);
    force_recount = 0;
    for (unsigned i = 0; i < restored_count; ++i)
        assert(live[i] && !was_saved[i] && contents[i] == payload(i));
    assert(ps5_zero_prepare(start, model_len));
    for (unsigned i = 0; i < MODEL_PAGES; ++i)
        assert(live[i] && !was_saved[i] && contents[i] == payload(i));
    assert(!budget && ps5_in == ps5_out && !ps5_fault_errors);
    puts("Wine refault guard: 16/24 MiB hysteresis, 31-page reserve shortfall and mandatory recovery passed");
}

static void test_expiry(void)
{
    model_clock += UINT64_C(3000000000);
    ps5_cold_sample(model_clock);
    assert(!ps5_churn_active(model_clock) && !ps5_churn.sample_in && !ps5_churn.sample_out);
    assert(ps5_churn_target(capacity, 26 * MIB, 96 * MIB, model_clock, TRUE) == 96 * MIB);
    model_clock -= 100000000;
    ps5_cold_sample(model_clock);
    assert(!ps5_churn_active(model_clock) && !ps5_churn.refill);
    /* Pure counter input tests the ratio boundary independently from
     * the real stored-page restoration and payload checks above. */
    for (unsigned i = 0; i < 8; ++i) {
        model_clock += period;
        ps5_in += 32;
        ps5_out += 128;
        ps5_cold_sample(model_clock);
        assert(!ps5_churn_active(model_clock));
    }
    assert(ps5_churn.sample_in == 128 && ps5_churn.sample_out == 512);
    ps5_goal = 12 * MIB;
    ps5_idle_debt = 400 * MIB;
    ps5_check_ns = model_clock + 4 * period;
    model_clock += period;
    ps5_in += 33;
    ps5_out += 128;
    ps5_cold_sample(model_clock);
    assert(ps5_churn_active(model_clock) && ps5_churn.sample_in == 129);
    assert(!ps5_goal && !ps5_idle_debt && !ps5_check_ns);
    const ULONG64 until = ps5_churn.until;
    for (unsigned i = 0; i < 8; ++i) {
        model_clock += period;
        ps5_cold_sample(model_clock);
        assert(ps5_churn.until == until);
        assert(!!ps5_churn_active(model_clock) == (model_clock < until));
    }
    assert(!ps5_churn.sample_in && !ps5_churn.sample_out && !ps5_churn.ceiling);
    puts("Wine refault guard: ratio boundary, old debt, quiet expiry, stale samples and reversed clock passed");
}

int main(void)
{
    struct file_view view = {VPROT_READ | VPROT_WRITE, TRUE, start, LENGTH};
    fill_model(&view);
    test_repeated_reads();
    test_refill_and_recovery();
    test_expiry();
    return 0;
}
