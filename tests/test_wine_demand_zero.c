/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

typedef int BOOL;
typedef uintptr_t UINT_PTR;
typedef size_t SIZE_T;
typedef uint64_t ULONG64;
typedef unsigned char BYTE;
enum { FALSE, TRUE, VPROT_READ = 1, VPROT_WRITE = 2, VPROT_GUARD = 16, VPROT_COMMITTED = 32,
       host_page_size = 16384, host_page_mask = 16383, PAGES = 128, LENGTH = PAGES * host_page_size,
       MODEL_PAGES = 176 * 1024 };
#define DECLSPEC_EXPORT
#define ROUND_ADDR(p,mask) ((char *)((uintptr_t)(p) & ~(uintptr_t)(mask)))
/* Span a real protection-cache leaf boundary (one GiB at 16 KiB/page).
 * Page contents stay in a separate test array, no fixed Linux mappings. */
static char *const start = (char *)((UINT_PTR)0x240000000ULL - LENGTH / 2);
static const UINT_PTR user_space_limit = 1ull << 46;
static unsigned char guest[MODEL_PAGES], contents[MODEL_PAGES], live[MODEL_PAGES];
static SIZE_T model_len = LENGTH;
static unsigned attempts, budget = PAGES, max_pages = 16, flex_pages;
static int force_exec_prot, use_kernel_writewatch, reserved = 1, loader, pressure, can_defer = 1;
static int server_private_ready(void) { return loader; }
static BOOL ps5_saved_pages;
enum { PS5_QUERY, PS5_RESTORE, PS5_DROP, page_size = 4096 };
/* Exercise the actual x64 four-byte protection comparison. */
#define _WIN64 1
enum { page_shift = 12, pages_vprot_shift = 20, pages_vprot_size = 3, pages_vprot_mask = (1 << 20) - 1 };
static BYTE leaf[1 << pages_vprot_shift];
static const BYTE *pages_vprot[pages_vprot_size] = { NULL, NULL, leaf };
static BYTE *subpages(const void *p) { return leaf + (((UINT_PTR)p >> page_shift) & pages_vprot_mask); }
static int subpage_guard = -1, saved_page = -1, io_error;
static unsigned char was_saved[MODEL_PAGES], stored[MODEL_PAGES];
static SIZE_T free_pool = 10ull << 30;
static SIZE_T model_resident;
static SIZE_T __wine_ps5_resident_bytes(void) { return model_resident; }
static SIZE_T largest_extent = ~(SIZE_T)0;
static SIZE_T clean_pool, recount_base, reclaim_spent, stolen_clean;
static SIZE_T recount_extent = 65536;
static unsigned int recount_calls, recovery_budget;
static unsigned int wide_walks, walk_status;
static ULONG64 walk_time, model_clock;
static SIZE_T short_limit;
static unsigned pairing_model, paired_credits, paired_draws;
static int competing, force_recount;
SIZE_T __wine_ps5_file_emergency(SIZE_T n)
{
    SIZE_T amount = n < clean_pool ? n : clean_pool;
    clean_pool -= amount;
    reclaim_spent += amount;
    return amount;
}
static SIZE_T physical_free(void)
{
    if (!force_recount) return free_pool;
    if (competing) return recount_base;
    assert(budget >= recovery_budget + paired_credits);
    SIZE_T clean = reclaim_spent > stolen_clean ? reclaim_spent - stolen_clean : 0;
    return recount_base + clean + (budget - recovery_budget - paired_credits) * (SIZE_T)host_page_size;
}
SIZE_T __wine_ps5_pool_recount(SIZE_T n, SIZE_T *pool, SIZE_T *extent)
{
    SIZE_T left = physical_free();
    *pool = 12ull << 30;
    *extent = left < recount_extent ? left : recount_extent;
    ++recount_calls;
    assert(n > 0);
    return short_limit && short_limit < left ? short_limit : left;
}
SIZE_T __wine_ps5_pool_recount_ex(SIZE_T n, SIZE_T *pool, SIZE_T *extent,
                                  unsigned *truncated, unsigned *queries)
{
    SIZE_T left = __wine_ps5_pool_recount(n, pool, extent);
    ++wide_walks;
    *truncated = walk_status;
    *queries = short_limit ? 23380 : 1;
    if (walk_time) model_clock += walk_time;
    if (short_limit && !walk_status) left = physical_free();
    return left;
}
static unsigned pressure_callbacks, drained;
static SIZE_T clean_credit;
void __wine_ps5_fault_drain(void) { ++drained; }
static unsigned refill_calls, recycling;
unsigned __wine_ps5_fault_credits(void) { return paired_credits; }
unsigned __wine_ps5_fault_draws(void) { return paired_draws; }
static void ps5_report_page_loss(void) {}
void pc5_pthread_report(void) {}
void __wine_ps5_fault_report(void) {}
void __wine_ps5_fault_refill(void) { ++refill_calls; }
void __wine_ps5_fault_recycle(int enable)
{
    assert(enable >= 0 && enable <= 2 && !!recycling != !!enable);
    recycling = enable;
}
SIZE_T __wine_ps5_file_gpu_pressure(SIZE_T bytes, SIZE_T available)
{
    assert(available < bytes + (64u << 20));
    ++pressure_callbacks;
    return clean_credit;
}
static struct file_view *owner;
SIZE_T __wine_ps5_pool_available(SIZE_T n, SIZE_T *pool, SIZE_T *extent)
{
    assert(n);
    *pool = 12ull << 30;
    if (extent) *extent = largest_extent < free_pool ? largest_extent : free_pool;
    return free_pool;
}
static unsigned preflights;
SIZE_T __wine_ps5_pool_preflight(SIZE_T n, SIZE_T *pool, SIZE_T *extent,
                                 unsigned int *flags, unsigned int *queries)
{
    /* This fixture models the two possible results. test_wine_empty_pool
     * runs the actual bounded walker on synthetic physical extents. */
    ++preflights;
    SIZE_T available = __wine_ps5_pool_available(n, pool, extent);
    *queries = 1;
    *flags = 0;
    if (*extent && available < n && n < *pool) {
        SIZE_T largest;
        SIZE_T more = __wine_ps5_pool_recount(n + *pool / 192, pool, &largest);
        *queries = 513;
        if (more > available) {
            *extent = largest;
            available = more;
        }
    }
    return available;
}
int __wine_ps5_private_pressure(size_t n) { assert(n); return pressure; }
int __wine_ps5_can_defer(void *p, size_t n) { assert(p && n); return can_defer; }
struct file_view { unsigned protect; BOOL private; void *base; SIZE_T size; };
static struct file_view *find_view(const void *p, SIZE_T bytes)
{
    return owner && p >= owner->base && (UINT_PTR)p + bytes <= (UINT_PTR)owner->base + owner->size ? owner : NULL;
}
static BOOL is_view_valloc(struct file_view *view) { return view->private; }
static int mmap_is_in_reserved_area(void *p, size_t n) { (void)p; (void)n; return reserved; }
static unsigned index_for(const void *p)
{
    UINT_PTR offset = (UINT_PTR)p - (UINT_PTR)start;
    assert(offset < model_len && !(offset & host_page_mask));
    return offset / host_page_size;
}
static void set_page_vprot(void *p, SIZE_T n, BYTE value)
{
    memset(guest + index_for(p), value, n / host_page_size);
    memset(subpages(p), value, n / page_size);
}
static BYTE get_host_page_vprot(const void *p) { return guest[index_for(p)]; }
static ULONG64 capture_ns;
int __wine_ps5_save_rw(void *p)
{
    unsigned i = index_for(p);
    assert(live[i] && !was_saved[i]);
    if (io_error) return -1;
    model_clock += capture_ns;
    stored[i] = contents[i];
    was_saved[i] = 1;
    live[i] = 0;
    if (pairing_model && recycling) {
        assert(paired_credits < 64);
        ++paired_credits;
    }
    ++budget;
    return 0;
}
static unsigned model_spans, model_groups, model_span_pages, model_span_refused;
int __wine_ps5_save_span(void *p, unsigned n)
{
    if (!model_spans || io_error) return -1;
    assert(n >= 2 && n <= 16 && !recycling && index_for(p) + n <= model_len / host_page_size);
    if (model_spans == 2) { ++model_span_refused; return -1; }
    for (unsigned j = 0; j < n; ++j)
        assert(!__wine_ps5_save_rw((char *)p + j * host_page_size));
    ++model_groups;
    model_span_pages += n;
    return 0;
}
int __wine_ps5_load_rw(void *p)
{
    unsigned i = index_for(p);
    assert(!live[i] && was_saved[i]);
    if (io_error) return -1;
    if (!budget) return -ENOMEM;
    if (pairing_model && paired_credits) {
        --paired_credits;
        ++paired_draws;
    }
    contents[i] = stored[i];
    was_saved[i] = 0;
    live[i] = 1;
    --budget;
    return 0;
}
static BYTE get_page_vprot(const void *p)
{
    if ((int)(((UINT_PTR)p - (UINT_PTR)start) / page_size) == subpage_guard) return VPROT_GUARD;
    return get_host_page_vprot(ROUND_ADDR(p, host_page_mask));
}
int __wine_ps5_save_closed(void *p)
{
    assert(saved_page == -1);
    saved_page = index_for(p);
    return 0;
}
int __wine_ps5_closed_range(const void *p, size_t n, int op)
{
    assert(op == PS5_QUERY);
    if (saved_page < 0) return 0;
    const char *q = start + saved_page * host_page_size;
    return saved_page >= 0 && (const char *)p < q + host_page_size && (const char *)p + n > q;
}
int __wine_ps5_discard_private(void *p)
{
    unsigned i = index_for(p);
    assert(live[i]);
    live[i] = 0;
    ++budget;
    return 0;
}
static pthread_mutex_t virtual_mutex = PTHREAD_MUTEX_INITIALIZER;
static void mutex_unlock(pthread_mutex_t *mutex) { assert(!pthread_mutex_unlock(mutex)); }
static void mutex_lock(pthread_mutex_t *mutex) { assert(!pthread_mutex_lock(mutex)); }
static void (*on_acquire)(void);
static void server_enter_uninterrupted_section(pthread_mutex_t *m, sigset_t *s)
{
    (void)s;
    assert(!pthread_mutex_lock(m));
    if (on_acquire) on_acquire();
}
static void (*on_release)(void);
static void server_leave_uninterrupted_section(pthread_mutex_t *m, sigset_t *s)
{
    (void)s;
    assert(!pthread_mutex_unlock(m));
    if (on_release) on_release();
}
static unsigned batch_open, batches;
static int batch_error;
static ULONG64 batch_ns, batch_stop;
static unsigned drift_batches;
static int drift_pages;
static int test_clock(clockid_t id, struct timespec *ts)
{
    if (!model_clock) return clock_gettime(id, ts);
    assert(id == CLOCK_MONOTONIC);
    ts->tv_sec = model_clock / 1000000000;
    ts->tv_nsec = model_clock % 1000000000;
    return 0;
}
void __wine_ps5_batch_begin(void)
{
    assert(!batch_open && (!batch_stop || model_clock < batch_stop));
    batch_open = 1;
}
int __wine_ps5_batch_end(void)
{
    assert(batch_open);
    batch_open = 0;
    ++batches;
    model_clock += batch_ns;
    /* Competing allocations and releases affect the physical sample only,
     * after a completed batch. Keep the VM's page-out estimate independent. */
    if (drift_batches) {
        int pages = drift_pages / (int)drift_batches;
        recount_base = (SIZE_T)((int64_t)recount_base + (int64_t)pages * host_page_size);
        drift_pages -= pages;
        --drift_batches;
    }
    return batch_error ? -1 : 0;
}
static unsigned sleeps, finish_after, release_every, threaded_sleep, freeze_clock;
static int model_sleep(unsigned us);
#define usleep model_sleep
#define clock_gettime test_clock
#include "zero.inc"
#undef clock_gettime
#undef usleep

static int model_sleep(unsigned us)
{
    if (threaded_sleep) return usleep(us);
    assert(!pthread_mutex_trylock(&virtual_mutex));
    assert(ps5_wait_count && us == 1000);
    if (!freeze_clock) model_clock += 1000ull * us;
    else assert(sleeps < 1500); /* terminate a regression even with a frozen clock */
    ++sleeps;
    if (release_every && !(sleeps % release_every)) {
        /* The model producer actually returns pages before publishing
         * progress. This is input timing, not a PS5 I/O measurement. */
        free_pool += 6u << 20;
        ps5_recovery_progress(model_clock);
    }
    if (sleeps == finish_after) {
        ps5_owner = 0;
        ps5_foreground = 0;
    }
    assert(!pthread_mutex_unlock(&virtual_mutex));
    return 0;
}

/* Most cases model an immediate native return. Keep the actual helper's
 * reservation alive only in the dedicated driver-completion tests. */
static int recover_complete(SIZE_T bytes)
{
    int ticket = __wine_ps5_gpu_recover(bytes);
    if (ticket > 1) __wine_ps5_gpu_retry_done(ticket);
    return ticket;
}

static unsigned unlocked_batches, idle_batches;
int __wine_ps5_batch_gpu(void (*release)(void), void (*acquire)(void))
{
    assert(batch_open && !ps5_walking && (ps5_foreground || ps5_pulse_io) && !recycling);
    assert(!ps5_foreground || !ps5_pulse_io);
    release();
    assert(pthread_mutex_trylock(&ps5_pulse_gate) == EBUSY);
    assert(!pthread_mutex_trylock(&virtual_mutex));
    assert(!pthread_mutex_unlock(&virtual_mutex));
    if (ps5_pulse_io) ++idle_batches;
    else ++unlocked_batches;
    acquire();
    return __wine_ps5_batch_end();
}

int __wine_ps5_zero_commit(void *p, size_t n)
{
    unsigned i = index_for(p), pages = n / host_page_size;
    assert(pages && pages <= 16 && i + pages <= model_len / host_page_size && !(n & host_page_mask));
    ++attempts;
    if (paired_credits && pages == 1) {
        --paired_credits;
        ++paired_draws;
    }
    if (!budget && pages == 1 && flex_pages) {
        --flex_pages;
        assert(!live[i] && guest[i] == PS5_ZERO_RW);
        live[i] = 1;
        contents[i] = 0;
        return 1;
    }
    if (!budget && pages == 1) return -ENOMEM;
    if (pages > budget || pages > max_pages) return -1;
    budget -= pages;
    while (pages--) {
        assert(!live[i] && guest[i] == PS5_ZERO_RW);
        live[i] = 1;
        contents[i++] = 0;
    }
    return 0;
}

/* Reuse the same 16-page reservation, revoking every published page
 * between trials. Every trial checks the actual bytes and retry bound. */
static unsigned touch_trial(void)
{
    char *page = start + 16 * host_page_size;
    unsigned before = attempts;
    for (unsigned i = 0; i < 16; ++i) {
        assert(!live[16 + i] && ps5_zero_pending(page + i * host_page_size));
        contents[16 + i] = 0xcc;
    }
    unsigned left = budget;
    int status = ps5_zero_fill(page, 16 * host_page_size);
    unsigned written = left - budget;
    assert((status == 0) == !!written && written <= max_pages);
    assert(attempts > before && attempts <= before + 2);
    for (unsigned i = 0; i < 16; ++i) {
        assert(live[16 + i] == (i < written));
        assert(contents[16 + i] == (i < written ? 0 : 0xcc));
        assert(ps5_zero_pending(page + i * host_page_size) == (i >= written));
    }
    ps5_discard_pages(page, (1u << written) - 1);
    assert(budget == left);
    return written;
}

static void test_adaptive_touch(void)
{
    /* An actual shortage cannot publish a partial or stale page. */
    budget = 0;
    assert(!touch_trial() && ps5_touch_pages == 1 && ps5_touch_left == 32);
    budget = PAGES;
    max_pages = 16;
    for (unsigned i = 0; i < 32; ++i) assert(touch_trial() == 1);
    for (unsigned pages = 2; pages <= 8; pages *= 2)
        for (unsigned i = 0; i < 8; ++i) assert(touch_trial() == pages);
    assert(touch_trial() == 16 && !ps5_touch_left);

    /* Avoid publishing fifteen speculative pages while GPU recovery
     * is yielding the VM. Explicit access still prepares the full range. */
    char *base = start + 16 * host_page_size;
    ps5_foreground = 1;
    unsigned left = budget;
    assert(!ps5_fault_fill(base, 16 * host_page_size));
    assert(left == budget + 1 && !ps5_zero_pending(base));
    assert(ps5_zero_pending(base + host_page_size));
    assert(ps5_zero_prepare(base, 16 * host_page_size) && left == budget + 16);
    ps5_foreground = 0;
    ps5_discard_pages(base, 65535);
    assert(budget == left && touch_trial() == 16);

    /* Model sustained first touches under 16 and 32 KiB extents.
     * A 64 KiB request previously failed once for every publication. */
    for (unsigned limit = 1; limit <= 2; ++limit) {
        pressure = 2;
        assert(ps5_defer_commit(LENGTH));
        assert(touch_trial() == 4);
        max_pages = limit;
        unsigned before = attempts, pages = 0;
        for (unsigned i = 0; i < 912; ++i) pages += touch_trial();
        assert(attempts - before <= 912 + 28);
        assert(limit == 1 ? pages == 912 : pages > 912);
        printf("First-touch %u KiB extent, 912 calls, %u pages, %u refused clusters\n",
               limit * 16, pages, attempts - before - 912);
        max_pages = 16;
        for (unsigned i = 0; i < 64; ++i) assert(touch_trial() <= 4);
        assert(touch_trial() == 4);
        pressure = 1;
        assert(ps5_defer_commit(LENGTH));
        for (unsigned i = 0; i < 8; ++i) assert(touch_trial() == 8);
        assert(touch_trial() == 16 && !ps5_touch_left);
    }
}

static void *prepare(void *p)
{
    assert(__wine_ps5_prepare_host_access(p, 16 * host_page_size));
    return NULL;
}

/* Feed the production controller distinct burst sizes against a 12 GiB
 * model. Each resident page has an independent byte and an ownership bit.
 * Actual 16 KiB payloads and I/O errors are covered in the store tests. */
static void test_shared_pool_bursts(struct file_view *view)
{
    const SIZE_T mib = 1u << 20;
    static const unsigned sizes[] = {892, 1024, 1280, 1536};
    const SIZE_T p = host_page_size;
    model_len = view->size = (SIZE_T)MODEL_PAGES * p;
    for (unsigned k = 0; k < sizeof(sizes) / sizeof(sizes[0]); ++k) {
        SIZE_T request = sizes[k] * mib;
        ps5_head = ps5_depth = ps5_cooldown = 0;
        ps5_peak_gpu = ps5_out = ps5_in = ps5_fault_errors = 0;
        budget = 0;
        free_pool = (392 + k * 41) * mib;
        ps5_working_target(12ull << 30, request);
        SIZE_T target = request + (16u << 20);
        assert(target > request && target <= free_pool + (MODEL_PAGES - 4096) * p);
        set_page_vprot(start, model_len, PS5_ZERO_RW);
        host_prot_record(start, model_len, PS5_ZERO_READY);
        ps5_private_high = (UINT_PTR)start + model_len;
        memset(ps5_private_regions, 0xff, sizeof(ps5_private_regions));
        for (unsigned i = 0; i < MODEL_PAGES; ++i) {
            assert(!was_saved[i]);
            live[i] = 1;
            contents[i] = (unsigned char)(i * 17 + k);
            ps5_queue_page(start + i * p);
        }
        assert(ps5_prepare_io(start + 9 * p, 256 * p));
        __wine_ps5_gpu_budget(request);
        assert(ps5_out * p + free_pool >= target && ps5_out * p + free_pool < target + PS5_CLUSTER * p);
        assert(!ps5_fault_errors && ps5_out == budget);
        for (unsigned i = 9; i < 265; ++i) assert(live[i] && !was_saved[i]);
        for (unsigned j = MODEL_PAGES; j; --j) {
            unsigned i = j - 1;
            if (was_saved[i]) {
                contents[i] = 0;
                assert(!ps5_zero_fill(start + i * p, p));
            }
            assert(live[i] && contents[i] == (unsigned char)(i * 17 + k));
        }
        assert(ps5_out == ps5_in && !budget);
    }
    puts("Wine shared pool model: 892, 1024, 1280 and 1536 MiB requests, pinned spans and reverse refaults passed");
}

/* Compare the former fixed 16-page fault path and actual adaptive
 * publisher under identical access patterns. Payloads are modeled. */
static void test_sparse_commit_streams(void)
{
    const SIZE_T p = host_page_size;
    unsigned old_budget = budget, initial = attempts;
    assert(model_len == MODEL_PAGES * p);
    memset(live, 0, sizeof(live));
    memset(ps5_stream_next, 0, sizeof(ps5_stream_next));
    host_prot_record(start, model_len, PS5_ZERO_PENDING);
    set_page_vprot(start, model_len, PS5_ZERO_RW);
    ps5_zero_level = 1;
    ps5_touch_pages = max_pages = 16;
    ps5_touch_left = 0;
    ps5_head = ps5_depth = 0;
    budget = MODEL_PAGES;
    for (unsigned i = 0; i < MODEL_PAGES; i += 16)
        assert(!ps5_zero_fill(start + i * p, 16 * p));
    assert(!budget && attempts - initial == MODEL_PAGES / 16);
    memset(live, 0, sizeof(live));
    host_prot_record(start, model_len, PS5_ZERO_PENDING);
    ps5_head = ps5_depth = 0;
    budget = MODEL_PAGES;
    initial = attempts;
    for (unsigned i = 0; i < MODEL_PAGES; i += 16) {
        assert(!ps5_fault_fill(start + i * p, 16 * p));
        assert(live[i] && !live[i+1]);
        contents[i] = 83;
    }
    assert(attempts - initial == MODEL_PAGES / 16);
    assert(budget == MODEL_PAGES * 15 / 16 && budget * p == (2640ull << 20));
    /* Pin all requested pages. Existing data survives. */
    assert(ps5_prepare_io(start, 32 * p));
    assert(contents[0] == 83 && contents[16] == 83 && live[31]);
    memset(live, 0, sizeof(live));
    memset(ps5_stream_next, 0, sizeof(ps5_stream_next));
    host_prot_record(start, model_len, PS5_ZERO_PENDING);
    budget = MODEL_PAGES;
    initial = attempts;
    for (unsigned i = 0; i < MODEL_PAGES; ++i)
        if (!live[i]) assert(!ps5_fault_fill(start + i * p, (MODEL_PAGES - i) * p));
    assert(!budget && attempts - initial == MODEL_PAGES / 16 + 1);
    printf("Sparse first touch: 176 MiB backed of 2816 MiB, dense %u publications for %u pages\n",
           attempts - initial, MODEL_PAGES);
    ps5_head = ps5_depth = 0;
    budget = old_budget;
}

static void test_wide_pool(void)
{
    const SIZE_T p = host_page_size, mib = 1u << 20, request = 1605763072;
    const unsigned old_budget = budget;
    force_recount = 1;
    short_limit = 610418688;
    model_clock = 120000000000ULL;
    recount_extent = 24 * mib;
    for (unsigned mode = 0; mode < 5; ++mode) {
        ps5_depth = ps5_head = ps5_recent_head = ps5_recent_count = 0;
        ps5_out = ps5_in = ps5_urgent_out = ps5_fault_errors = 0;
        model_clock += 2000000000ULL;
        host_prot_record(start, 8192 * p, PS5_ZERO_READY);
        for (unsigned j = 0; j < 8192; ++j) ps5_queue_page(start + j * p);
        wide_walks = clean_pool = reclaim_spent = 0;
        recovery_budget = budget;
        recount_base = mode == 0 || mode == 4 ? request + 16 * mib : request - 32 * mib;
        walk_status = mode == 2 ? 1 : mode == 3 ? 4 : 0;
        walk_time = mode == 4 ? 1500000000 : 0;
        batch_ns = 2000000;
        unsigned old = batches;
        int ticket = recover_complete(request);
        assert(!!ticket == (mode < 2) && !ps5_foreground);
        assert(wide_walks == (mode == 0 || mode == 4 ? 1u : 2u));
        if (!mode || mode == 4) assert(old == batches && budget == recovery_budget);
        if (mode == 1) assert(physical_free() == request + 16 * mib && batches - old == 48);
        if (mode > 1) assert(physical_free() >= request && !ticket);
        assert(!ps5_fault_errors && ps5_zero_prepare(start, 8192 * p) && ps5_out == ps5_in);
        assert(budget == old_budget);
    }
    force_recount = short_limit = walk_status = batch_ns = walk_time = model_clock = recovery_budget = 0;
    recount_extent = 65536;
    puts("Wine large GPU refusal: full walk, bounded cold deficit, truncated and timed out samples passed");
}

static void test_cold_controller(void)
{
    const SIZE_T mib = 1u << 20, p = host_page_size;
    const ULONG64 old_fill = zero_filled;
    const unsigned old_budget = budget;
    ps5_out = ps5_in = ps5_next_feedback = ps5_next_restore = 0;
    ps5_head = ps5_depth = ps5_recent_count = ps5_recent_head = 0;
    ps5_deadline_ns = ps5_pressure_next = ps5_check_ns = ps5_idle_debt = 0;
    ps5_backoff_ns = ps5_fault_errors = ps5_peak_gpu = ps5_slow_streak = 0;
    ps5_idle_misses = 0;
    budget = 0;
    model_clock = 2000000000000ULL;
    batch_ns = 3000000;
    memset(&ps5_cold, 0, sizeof(ps5_cold));
    memset(ps5_private_regions, 0xff, sizeof(ps5_private_regions));
    for (unsigned i = 0; i < MODEL_PAGES; ++i) {
        assert(live[i] && !was_saved[i]);
        contents[i] = (unsigned char)(i ^ 91);
        ps5_queue_page(start + i * p);
    }
    assert(ps5_prepare_io(start + 12 * p, 1024 * p));
    __wine_ps5_private_pulse();
    /* Only the model clock advances. CPU traffic replaces an equally
     * sized old allocation. GPU growth consumes half of each release. */
    for (unsigned i = 0; i < 1800; ++i) {
        ULONG64 before = ps5_out;
        model_clock += 17000000;
        free_pool = 32 * mib + budget * p / 2;
        if (!(i % 12)) zero_filled += 24 * mib;
        __wine_ps5_private_pulse();
        assert(ps5_out - before <= 64 && !ps5_fault_errors && !ps5_urgent_out);
    }
    assert(ps5_out == budget && ps5_out * p >= 1024 * mib && ps5_cold.width == 64);
    printf("Cold controller: %llu MiB in model, %zu MiB physical free after competing growth\n",
           (unsigned long long)(ps5_out * p / mib), free_pool / mib);
    for (unsigned i = 12; i < 1036; ++i) assert(live[i] && !was_saved[i]);
    for (unsigned i = MODEL_PAGES - 16384; i < MODEL_PAGES; ++i) assert(live[i]);
    assert(ps5_zero_prepare(start, model_len) && ps5_in == ps5_out && !budget);
    for (unsigned i = 0; i < MODEL_PAGES; ++i)
        assert(live[i] && contents[i] == (unsigned char)(i ^ 91));
    model_clock += 300000000;
    ps5_cold_sample(model_clock);
    assert(ps5_cold_target(12ull << 30, 16 * mib, model_clock) == 16 * mib && !ps5_cold.keep);
    assert(ps5_cold.backoff > model_clock);
    model_clock += 5000000000ULL;
    ps5_cold_sample(model_clock);
    assert(!ps5_cold.extra);
    /* A burst of eager mappings can bypass zero_filled entirely. */
    ps5_depth = 420000;
    model_resident = 4145ull << 20;
    model_clock += 500000000;
    ps5_cold_sample(model_clock);
    model_resident += 98ull << 20;
    model_clock += 250000000;
    zero_filled += 4 * mib;
    ps5_cold_sample(model_clock);
    assert(ps5_cold.growth == 98 * mib && ps5_cold.extra == 784 * mib);
    assert(ps5_cold_target(12ull << 30, 48 * mib, model_clock) == 3072 * mib);
    model_resident = 0;
    memset(&ps5_cold, 0, sizeof(ps5_cold));
    zero_filled = old_fill;
    budget = old_budget;
    ps5_out = ps5_in = ps5_next_feedback = ps5_next_restore = 0;
    ps5_head = ps5_depth = ps5_recent_count = ps5_recent_head = 0;
    ps5_deadline_ns = ps5_pressure_next = ps5_check_ns = ps5_idle_debt = 0;
    model_clock = batch_ns = ps5_gpu_seen = 0;
    free_pool = 10ull << 30;
}

/* Replay the R84 quiet interval without explicit CPU commit calls.
 * Simulate decreasing free physical bytes, then a sharp allocation
 * burst. No wall-clock sleeps. Exercise both fallback and busy paths. */
static void test_quiet_interval(struct file_view *view)
{
    const SIZE_T mib = 1u << 20, p = host_page_size;
    model_clock = 5000000000000ULL;
    ps5_head = ps5_depth = ps5_cooldown = ps5_peak_gpu = 0;
    ps5_in = ps5_out = ps5_backoff_ns = ps5_fault_errors = 0;
    ps5_slow_streak = ps5_next_feedback = ps5_next_restore = 0;
    ps5_check_ns = ps5_idle_debt = ps5_deadline_ns = 0;
    ps5_pressure_next = 0;
    model_len = view->size = (SIZE_T)MODEL_PAGES * p;
    free_pool = 3500 * mib;
    set_page_vprot(start, model_len, PS5_ZERO_RW);
    host_prot_record(start, model_len, PS5_ZERO_READY);
    for (unsigned i = 0; i < MODEL_PAGES; ++i) {
        assert(live[i] && !was_saved[i]);
        contents[i] = (unsigned char)(i ^ 83);
        ps5_queue_page(start + i * p);
    }
    assert(ps5_prepare_io(start + p, 256 * p));
    __wine_ps5_gpu_budget(860 * mib);
    assert(!ps5_out);
    /* No work at the R85 high watermark. Simulate a later decline. */
    free_pool = 1528 * mib;
    __wine_ps5_private_pulse();
    assert(!ps5_out);
    model_clock += 500000000;
    free_pool = 1400 * mib;
    assert(!pthread_mutex_lock(&virtual_mutex));
    __wine_ps5_private_pulse();
    assert(!ps5_out && !batch_open);
    assert(!pthread_mutex_unlock(&virtual_mutex));
    ps5_foreground = 1;
    __wine_ps5_private_pulse();
    assert(!ps5_out);
    ps5_foreground = 0;
    errno = EDOM;
    __wine_ps5_private_pulse();
    /* The first scan hits a run of pinned addresses immediately. */
    assert(ps5_out == 1 && errno == EDOM && !batch_open && idle_batches && !ps5_pulse_io);
    __wine_ps5_private_pulse();
    assert(ps5_out == 1);
    /* Replay the same pool trajectory as the R85 regression, including
     * the initial interval above the new background target. */
    ps5_idle_debt = ps5_check_ns = 0;
    for (unsigned tick = 0; tick < 77 * 60; ++tick) {
        ULONG64 before = ps5_out;
        model_clock += 16666667;
        free_pool = (1528 - (SIZE_T)tick * 940 / (77 * 60)) * mib + ps5_out * p;
        __wine_ps5_private_pulse();
        assert(ps5_out - before <= 8 && !batch_open);
    }
    assert(free_pool >= 892 * mib && ps5_out && !ps5_fault_errors);
    for (unsigned i = 1; i <= 256; ++i) assert(live[i] && !was_saved[i]);
    for (unsigned i = 0; i < MODEL_PAGES; ++i) {
        if (was_saved[i]) assert(!ps5_zero_fill(start + i * p, p));
        assert(contents[i] == (unsigned char)(i ^ 83));
    }
    assert(ps5_out == ps5_in);
    model_clock += 3000000000ULL;
    ps5_idle_debt = 4 * mib;
    ps5_check_ns = model_clock + 1000000000;
    ps5_backoff_ns = 0;
    ps5_next_feedback = ps5_out;
    ps5_next_restore = ps5_in;
    batch_error = 1;
    unsigned before = batches;
    __wine_ps5_private_pulse();
    assert(batches == before + 1 && ps5_fault_errors && !batch_open);
    model_clock += 20000000;
    __wine_ps5_private_pulse();
    assert(batches == before + 1);
    batch_error = 0;
    ps5_private_quiesce();
    assert(!drained && ps5_closing);
    model_clock += 2000000000ull;
    __wine_ps5_private_pulse();
    assert(batches == before + 1);
    ps5_private_stop();
    assert(drained == 1 && refill_calls);
    model_clock += 4000000000ULL;
    __wine_ps5_private_pulse();
    assert(batches == before + 1);
    puts("Wine pressure pulse passed 77 s quiet interval, busy VM, pacing, writer error and shutdown");
}

static void test_refault_isolation(void)
{
    const SIZE_T p = host_page_size, mib = 1u << 20;
    unsigned scanned;
    ps5_head = ps5_depth = ps5_recent_head = ps5_recent_count = 0;
    ps5_cooldown = ps5_peak_gpu = ps5_backoff_ns = 0;
    ps5_out = ps5_in = ps5_urgent_out = ps5_next_feedback = ps5_next_restore = 0;
    ps5_cpu_window = ps5_goal = 0;
    /* Old R85 demoted 4097 restored pages within a handful of scans.
     * Replaying stale hints may not strip refault protection. */
    for (unsigned i = 0; i < 4097; ++i) {
        char *page = start + i * p;
        host_prot_record(page, p, PS5_ZERO_HOT);
        ps5_protect_refault(page);
        ps5_queue_page(page);
    }
    assert(ps5_prepare_io(start, p));
    for (unsigned i = 0; i < 100; ++i)
        assert(!ps5_age_batch(PS5_CLUSTER, 0, &scanned, 0));
    assert(ps5_depth == 0 && ps5_recent_count == 4097 && !ps5_out);
    free_pool = 430 * mib;
    ps5_peak_gpu = 892 * mib;
    for (unsigned i = 0; i < 128; ++i) {
        ps5_private_commit_pressure(32 * mib);
        __wine_ps5_gpu_budget(32 * mib);
    }
    assert(!ps5_out && !ps5_urgent_out && ps5_recent_count == 4097);
    /* Enough aggregate free bytes, no 16 MiB contiguous extent. Neither
     * a contiguous fit nor a refault backoff may consume the hot queue.
     * Even a tight fit must not evict a recently restored page. */
    free_pool = 29 * mib;
    model_clock = 1000000000;
    __wine_ps5_gpu_budget(16 * mib + 128);
    assert(!ps5_out);
    largest_extent = 4833280;
    __wine_ps5_gpu_budget(16 * mib + 128);
    assert(!ps5_out); /* Plenty of headroom for a split placement. */
    free_pool = 17 * mib;
    ps5_backoff_ns = 2000000000;
    __wine_ps5_gpu_budget(16 * mib + 128);
    assert(!ps5_out);
    ps5_backoff_ns = 0;
    __wine_ps5_gpu_budget(16 * mib + 128);
    assert(!ps5_out && !ps5_urgent_out && live[0]);
    /* An observed 32 MiB direct request fell below the physical
     * minimum. A bounded clean release can make it fit with no write. */
    ULONG64 saved_in = ps5_in;
    ps5_in = 1024;
    reclaim_spent = 0;
    clean_pool = 16 * mib;
    free_pool = 33554432;
    __wine_ps5_gpu_budget(32 * mib);
    assert(!reclaim_spent);
    free_pool = 19922944;
    __wine_ps5_gpu_budget(32 * mib);
    assert(reclaim_spent == 34 * mib - free_pool && !ps5_out);
    assert(!ps5_urgent_out && live[0]);
    ps5_in = saved_in;
    clean_pool = reclaim_spent = 0;
    /* The observed 304 KiB shortage previously paid for a 892 MiB peak. */
    ULONG64 prior = ps5_out;
    free_pool = 33243136;
    __wine_ps5_gpu_budget(32 * mib);
    SIZE_T paid = (ps5_out - prior) * p;
    assert(paid >= 36 * mib - free_pool && paid < 36 * mib - free_pool + PS5_CLUSTER * p);
    model_clock = 0;
    largest_extent = ~(SIZE_T)0;
    free_pool = 430 * mib;
    __wine_ps5_gpu_budget(500 * mib);
    assert(ps5_urgent_out == 2048 && ps5_out == 2048 && ps5_recent_count == PS5_HOT_KEEP);
    assert(live[0] && !live[1] && live[2049]);
    assert(ps5_zero_prepare(start, 4097 * p));
    assert(ps5_in == ps5_out && !ps5_depth);
    for (unsigned i = 0; i < 4097; ++i)
        assert(live[i] && !was_saved[i]);
    puts("Wine refault isolation passed 4097 stale hints, 128 small GPU requests, pinned and urgent pages");
}

static void test_verified_recovery(void)
{
    const SIZE_T mib = 1u << 20, page = host_page_size;
    const SIZE_T request = 32 * mib;
    model_clock = 9000000000ULL;
    ps5_head = ps5_depth = ps5_recent_head = ps5_recent_count = 0;
    ps5_backoff_ns = ps5_next_feedback = ps5_next_restore = 0;
    ps5_out = ps5_in = ps5_fault_errors = ps5_urgent_out = 0;
    for (unsigned i = 0; i < 4096; ++i) {
        char *at = start + i * page;
        host_prot_record(at, page, PS5_ZERO_READY);
        ps5_queue_page(at);
    }
    assert(ps5_prepare_io(start, page));
    for (unsigned i = 4096; i < 8192; ++i) {
        char *at = start + i * page;
        host_prot_record(at, page, PS5_ZERO_HOT);
        ps5_protect_refault(at);
    }
    /* R88 first counted 6304 KiB. A READY queue at the 4096-hint
     * floor must now be consumed before an already restored page. */
    free_pool = 6455296;
    largest_extent = 65536;
    __wine_ps5_gpu_budget(request);
    assert(ps5_out && ps5_depth < 4096 && live[0] && !ps5_urgent_out);
    assert(ps5_zero_prepare(start, 8192 * page) && ps5_in == ps5_out);
    /* An initially truncated 8 MiB free sample must not force a write
     * if walking the remaining native extents finds a full 32 MiB. */
    force_recount = 1;
    recount_calls = 0;
    free_pool = 8 * mib;
    recount_base = request + 2 * mib;
    recovery_budget = budget;
    __wine_ps5_gpu_budget(request);
    assert(recount_calls == 1 && budget == recovery_budget && ps5_out == ps5_in);
    /* Refusal with both observed direct prefixes. Clean memory alone
     * can cover either shortfall. No private write is needed here. */
    recovery_budget = budget;
    for (unsigned k = 0; k < 2; ++k) {
        recount_base = k ? 20643840 : 22528000;
        reclaim_spent = recount_calls = 0;
        clean_pool = 16 * mib;
        errno = EDOM;
        assert(recover_complete(request) && errno == EDOM);
        assert(recount_calls == 2 && reclaim_spent <= 16 * mib && recovery_budget == budget);
    }
    /* R89 had 10 MiB free in aggregate for a failed 8 MiB allocation.
     * The count alone could not make a 2 MiB physical boundary usable. */
    recount_base = 10 * mib;
    clean_pool = 16 * mib;
    reclaim_spent = 0;
    assert(recover_complete(8 * mib));
    assert(reclaim_spent == 2 * mib && budget == recovery_budget);
    recount_base = 20643840;
    /* A concurrent allocator can consume a verified release. Do not
     * count a nominal eviction as a successful physical recovery. */
    ps5_recent_count = ps5_depth = 0;
    clean_pool = 16 * mib;
    reclaim_spent = 0;
    competing = 1;
    assert(!recover_complete(request) && reclaim_spent > 0);
    competing = 0;
    recount_calls = 0;
    assert(!recover_complete(request) && !recount_calls);
    /* A flat cooldown cannot trigger a series of full walks. */
    assert(!recover_complete(request) && !recount_calls);
    model_clock += 100000000;
    ps5_foreground = 1;
    assert(!recover_complete(request) && !recount_calls);
    ps5_foreground = 0;
    assert(!recover_complete(0) && !recount_calls);
    force_recount = 0;
    largest_extent = ~(SIZE_T)0;
    model_clock = 0;
    puts("Wine physical recovery passed two actual deficits, pinned ranges, competition and backoff");
}

static void consume_at_handoff(void)
{
    on_release = NULL;
    zero_filled += 16 * host_page_size;
    ps5_in += 5;
}

static void test_uma_accounting(void)
{
    const SIZE_T mib = 1u << 20, p = host_page_size, request = 32 * mib;
    model_clock = 11000000000ULL;
    ps5_backoff_ns = ps5_head = ps5_depth = ps5_recent_head = ps5_recent_count = 0;
    ps5_fault_errors = ps5_urgent_out = ps5_cooldown = ps5_slow_streak = 0;
    ps5_next_feedback = ps5_out = ps5_next_restore = ps5_in = 1024;
    for (unsigned i = 0; i < 8192; ++i) {
        assert(live[i] && !was_saved[i]);
        host_prot_record(start + i * p, p, PS5_ZERO_READY);
        ps5_queue_page(start + i * p);
    }
    assert(ps5_prepare_io(start, p));
    largest_extent = 2 * p;
    free_pool = 34373632; /* 50 spare pages at the last R91 probe. */
    clean_credit = 5 * 256 * 1024;
    __wine_ps5_gpu_budget(request);
    assert(ps5_out == 1024 && !ps5_urgent_out);
    clean_credit = 0;
    on_release = consume_at_handoff;
    __wine_ps5_gpu_budget(request);
    /* Three clusters would leave less than the target after 21 page-ins. */
    assert(!on_release && ps5_out == 1024 + 4 * PS5_CLUSTER && live[0] && !ps5_urgent_out);
    assert(ps5_zero_prepare(start, 8192 * p));
    free_pool = request - 2 * mib;
    clean_credit = 4 * mib;
    ULONG64 previous = ps5_out;
    __wine_ps5_gpu_budget(request);
    assert(ps5_out == previous && !ps5_urgent_out);
    clean_credit = 0;
    force_recount = 1;
    recount_base = request - mib;
    reclaim_spent = clean_pool = 0;
    recovery_budget = budget;
    on_release = consume_at_handoff;
    assert(recover_complete(request));
    assert(!on_release && (ps5_out - previous) * p == 5 * mib + 21 * p);
    assert(ps5_zero_prepare(start, 8192 * p) && live[0] && !ps5_urgent_out);
    force_recount = 0;
    largest_extent = ~(SIZE_T)0;
    model_clock = 0;
    puts("Wine shared pool counted clean releases, 50 spare pages and concurrent CPU publications");
}

static void test_first_turn_and_rebound(void)
{
    const SIZE_T mib = 1u << 20, target = 8 * mib + 32 * host_page_size;
    model_clock = 18000000000ULL;
    ps5_owner = 0;
    ps5_foreground = 0;
    assert(!__wine_ps5_gpu_turn(32 * mib));
    ps5_owner = model_clock;
    ps5_foreground = 1;
    ps5_recovery_epoch(model_clock);
    sleeps = finish_after = release_every = 0;
    assert(!__wine_ps5_gpu_turn(mib) && !sleeps);
    assert(!__wine_ps5_gpu_turn(8 * mib) && sleeps == 16);
    assert(!ps5_wait_count && !ps5_retry_owner && ps5_foreground);
    sleeps = 0;
    finish_after = 6;
    errno = EDOM;
    unsigned turn = __wine_ps5_gpu_turn(8 * mib);
    assert(turn > 1 && ps5_retry_owner == turn && sleeps == 6 && errno == EDOM);
    assert(!ps5_wait_count && !ps5_wait_bytes && !ps5_foreground);
    __wine_ps5_gpu_retry_done(turn);
    assert(!ps5_retry_owner);
    finish_after = sleeps = 0;
    ps5_depth = ps5_recent_count = 0;
    force_recount = 0;
    clean_pool = 0;
    free_pool = 2621440;
    assert(!recover_complete(target));
    unsigned walks = recount_calls;
    /* Physical rollback from a competing request without new ps5_out. */
    model_clock += 3000000;
    free_pool = target + mib;
    assert(recover_complete(target) && recount_calls == walks + 2);
    assert(!ps5_retry_owner && !ps5_wait_count);
    free_pool = 10ull << 30;
    model_clock = 0;
    puts("Wine UMA initial turn: no idle wait, 16 polls, native release and verified recovery within cooldown");
}

static void test_concurrent_leader(void)
{
    const SIZE_T mib = 1u << 20;
    model_clock = 19800000000ULL;
    ps5_owner = model_clock - 40000000;
    ps5_foreground = 1;
    ps5_recovery_epoch(model_clock);
    finish_after = 602;
    release_every = 50;
    sleeps = 0;
    free_pool = 0;
    int ticket = __wine_ps5_gpu_recover(64 * mib);
    assert(ticket > 1 && sleeps == finish_after && sleeps > 192);
    assert(!ps5_wait_count && !ps5_wait_bytes && !ps5_foreground && !ps5_owner);
    assert(ps5_retry_owner == (unsigned)ticket && ps5_retry_bytes == 64 * mib);
    /* The advisory preference expires independently. A driver retry may
     * still own native offsets or be returning an error at this point. */
    model_clock += 250000000;
    assert(!ps5_transfer_active() && ps5_retry_owner == (unsigned)ticket);
    unsigned sampled = preflights;
    errno = EDOM;
    __wine_ps5_gpu_budget(16 * mib);
    assert(preflights == sampled && errno == EDOM && ps5_retry_owner == (unsigned)ticket);
    finish_after = release_every = sleeps = 0;
    unsigned old = recount_calls;
    assert(!__wine_ps5_gpu_recover(8 * mib) && sleeps == 192);
    assert(recount_calls == old && !ps5_wait_count && !ps5_wait_bytes);
    __wine_ps5_gpu_retry_done(ticket + 1);
    assert(ps5_retry_owner == (unsigned)ticket);
    __wine_ps5_gpu_retry_done(ticket);
    assert(!ps5_retry_owner);
    /* The former owner's reservation may no longer exist. The next
     * allocation must sample its own pool after the turn changes. */
    SIZE_T prior_free = free_pool;
    free_pool = 10ull << 30;
    __wine_ps5_gpu_budget(16 * mib);
    assert(preflights == sampled + 1 && errno == EDOM);
    free_pool = prior_free;
    ps5_owner = model_clock;
    ps5_foreground = 1;
    ps5_recovery_epoch(model_clock);
    sleeps = 0;
    assert(!__wine_ps5_gpu_recover(48 * mib) && sleeps == 192);
    assert(recount_calls == old && !ps5_wait_count && !ps5_wait_bytes);
    ps5_foreground = ps5_owner = model_clock = 0;
    free_pool = 10ull << 30;
    puts("Wine recovery: 602 ms progress, 192 ms stall, exact native completion and independent preference expiry passed");
}

static unsigned close_at_lock;
static void close_during_lock(void)
{
    if (!--close_at_lock) {
        __atomic_store_n(&ps5_closing, 1, __ATOMIC_RELEASE);
        on_acquire = NULL;
    }
}

static void test_recovery_shutdown_and_clock(void)
{
    const SIZE_T bytes = 8u << 20;
    unsigned old = recount_calls;
    model_clock = 26000000000ULL;
    free_pool = bytes * 2;
    /* First acquire races the pre-lock check. The second simulates
     * shutdown while a queued caller re-enters the VM after a handoff. */
    for (unsigned i = 1; i <= 2; ++i) {
        close_at_lock = i;
        on_acquire = close_during_lock;
        sleeps = release_every = 0;
        finish_after = 1;
        if (i == 2) {
            ps5_owner = model_clock;
            ps5_foreground = 1;
            ps5_recovery_epoch(model_clock);
        }
        errno = EDOM;
        assert(!__wine_ps5_gpu_recover(bytes) && errno == EDOM);
        assert(!on_acquire && ps5_closing && sleeps == i - 1);
        assert(!ps5_foreground && !ps5_owner && !ps5_retry_owner);
        assert(!ps5_wait_count && !ps5_wait_bytes && !ps5_wait_front);
        assert(recount_calls == old);
        ps5_closing = 0;
    }
    ps5_owner = model_clock;
    ps5_foreground = 1;
    ps5_recovery_epoch(model_clock);
    freeze_clock = 1;
    finish_after = sleeps = 0;
    assert(!__wine_ps5_gpu_recover(bytes));
    assert(sleeps == 192 && model_clock == ps5_owner && ps5_foreground);
    assert(!ps5_wait_count && !ps5_wait_bytes && !ps5_wait_front && !ps5_retry_owner);
    assert(recount_calls == old);
    ps5_foreground = ps5_owner = freeze_clock = model_clock = 0;
    free_pool = 10ull << 30;
    puts("Wine recovery shutdown at both VM acquisitions and frozen nonzero clock passed");
}

static void test_recovery_queue_metadata(void)
{
    ps5_wait_serial = UINT32_MAX;
    ps5_wait_count = 2;
    ps5_waiting[0].id = 1;
    ps5_waiting[0].bytes = host_page_size;
    ps5_waiting[0].start = 1;
    ps5_waiting[1].id = 2;
    ps5_waiting[1].bytes = 2 * host_page_size;
    ps5_waiting[1].start = 2000000000;
    ps5_wait_bytes = 3 * host_page_size;
    ps5_wait_front = 1;
    assert(ps5_wait_new_id() == 3);
    ps5_wait_prune(2000000000);
    assert(ps5_wait_count == 1 && ps5_waiting[0].id == 2 && ps5_wait_front == 2);
    assert(ps5_wait_bytes == 2 * host_page_size);
    ps5_wait_prune(3500000000);
    assert(!ps5_wait_count && !ps5_wait_bytes && !ps5_wait_front);
    puts("Wine recovery queue metadata: ticket wrap and abandoned waiter expiry passed");
}

struct recovery_call {
    SIZE_T bytes;
    unsigned entered, admitted, release, returned, order;
    int ticket;
};
static unsigned native_active, native_order;
static ULONG64 real_now(void)
{
    struct timespec ts;
    assert(!clock_gettime(CLOCK_MONOTONIC, &ts));
    return (ULONG64)ts.tv_sec * 1000000000 + ts.tv_nsec;
}
static void *recovery_thread(void *arg)
{
    struct recovery_call *call = arg;
    __atomic_store_n(&call->entered, 1, __ATOMIC_RELEASE);
    call->ticket = __wine_ps5_gpu_recover(call->bytes);
    if (call->ticket > 1) {
        assert(!__atomic_fetch_add(&native_active, 1, __ATOMIC_ACQ_REL));
        call->order = __atomic_fetch_add(&native_order, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&call->admitted, 1, __ATOMIC_RELEASE);
        while (!__atomic_load_n(&call->release, __ATOMIC_ACQUIRE)) usleep(1000);
        assert(__atomic_fetch_sub(&native_active, 1, __ATOMIC_ACQ_REL) == 1);
        __wine_ps5_gpu_retry_done(call->ticket);
    }
    __atomic_store_n(&call->returned, 1, __ATOMIC_RELEASE);
    return NULL;
}
static void wait_for_queued(unsigned n)
{
    ULONG64 begin = real_now();
    for (;;) {
        assert(!pthread_mutex_lock(&virtual_mutex));
        unsigned count = ps5_wait_count;
        assert(!pthread_mutex_unlock(&virtual_mutex));
        if (count == n) return;
        assert(real_now() - begin < 100000000);
        usleep(100);
    }
}
static void test_recovery_fifo(void)
{
    enum { COUNT = 4 };
    const SIZE_T mib = 1u << 20;
    struct recovery_call calls[COUNT] = {{0}};
    pthread_t threads[COUNT];
    model_clock = 0;
    threaded_sleep = 1;
    force_recount = 0;
    free_pool = 0;
    native_active = native_order = 0;
    ps5_foreground = 1;
    ps5_owner = real_now();
    ps5_recovery_epoch(ps5_owner);
    ULONG64 cohort = ps5_cohort;
    for (unsigned i = 0; i < COUNT; ++i) {
        calls[i].bytes = (i + 1) * 8 * mib;
        assert(!pthread_create(&threads[i], NULL, recovery_thread, &calls[i]));
        wait_for_queued(i + 1);
    }
    assert(ps5_wait_bytes == 80 * mib);
    for (unsigned i = 0; i < 12; ++i) {
        usleep(50000);
        assert(!pthread_mutex_lock(&virtual_mutex));
        free_pool += 8 * mib;
        ps5_recovery_progress(real_now());
        assert(ps5_wait_count == COUNT && ps5_cohort == cohort);
        assert(!pthread_mutex_unlock(&virtual_mutex));
    }
    assert(!pthread_mutex_lock(&virtual_mutex));
    ps5_foreground = 0;
    __atomic_store_n(&ps5_owner, 0, __ATOMIC_RELEASE);
    assert(!pthread_mutex_unlock(&virtual_mutex));
    for (unsigned i = 0; i < COUNT; ++i) {
        ULONG64 begin = real_now();
        while (!__atomic_load_n(&calls[i].admitted, __ATOMIC_ACQUIRE)) {
            assert(real_now() - begin < 300000000);
            usleep(1000);
        }
        assert(calls[i].ticket > 1 && calls[i].order == i);
        assert(ps5_retry_owner == (unsigned)calls[i].ticket && ps5_retry_bytes == calls[i].bytes);
        usleep(5000);
        assert(__atomic_load_n(&native_order, __ATOMIC_ACQUIRE) == i + 1);
        assert(!pthread_mutex_lock(&virtual_mutex));
        assert(free_pool >= calls[i].bytes);
        free_pool -= calls[i].bytes; /* native allocation consumes real model pages */
        assert(ps5_wait_bytes == (i == 0 ? 72 : i == 1 ? 56 : i == 2 ? 32 : 0) * mib);
        assert(!pthread_mutex_unlock(&virtual_mutex));
        __wine_ps5_gpu_retry_done(calls[i].ticket - 1);
        assert(ps5_retry_owner == (unsigned)calls[i].ticket);
        __atomic_store_n(&calls[i].release, 1, __ATOMIC_RELEASE);
        assert(!pthread_join(threads[i], NULL));
    }
    assert(!ps5_wait_count && !ps5_wait_bytes && !ps5_wait_front && !ps5_retry_owner && !native_active);
    assert(free_pool == 16 * mib && ps5_cohort == cohort);
    threaded_sleep = 0;
    free_pool = 10ull << 30;
    puts("Wine recovery FIFO: four simultaneous refusals share one cohort, reserve distinct native turns and recount after each return");
}
static void test_recovery_limits(void)
{
    struct recovery_call calls[PS5_RECOVERY_WAITERS] = {{0}};
    pthread_t threads[PS5_RECOVERY_WAITERS];
    model_clock = 0;
    threaded_sleep = 1;
    ps5_foreground = 1;
    ps5_owner = real_now();
    ps5_recovery_epoch(ps5_owner);
    for (unsigned i = 0; i < PS5_RECOVERY_WAITERS; ++i) {
        calls[i].bytes = host_page_size;
        assert(!pthread_create(&threads[i], NULL, recovery_thread, &calls[i]));
    }
    wait_for_queued(PS5_RECOVERY_WAITERS);
    unsigned old = recount_calls;
    assert(!__wine_ps5_gpu_recover(host_page_size));
    assert(recount_calls == old && ps5_wait_count == PS5_RECOVERY_WAITERS);
    __atomic_store_n(&ps5_closing, 1, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < PS5_RECOVERY_WAITERS; ++i) {
        assert(!pthread_join(threads[i], NULL));
        assert(!calls[i].ticket);
    }
    assert(!ps5_wait_count && !ps5_wait_bytes && !ps5_wait_front);
    ps5_closing = 0;
    struct recovery_call slow = { .bytes = host_page_size };
    pthread_t thread;
    ULONG64 begin = real_now();
    ps5_owner = begin;
    ps5_recovery_epoch(begin);
    assert(!pthread_create(&thread, NULL, recovery_thread, &slow));
    wait_for_queued(1);
    /* Every event returns physical pages. Continued progress still
     * cannot extend this refused request beyond the absolute ceiling. */
    while (!__atomic_load_n(&slow.returned, __ATOMIC_ACQUIRE)) {
        usleep(20000);
        assert(real_now() - begin < 1900000000);
        assert(!pthread_mutex_lock(&virtual_mutex));
        free_pool += host_page_size;
        ps5_recovery_progress(real_now());
        assert(!pthread_mutex_unlock(&virtual_mutex));
    }
    assert(!pthread_join(thread, NULL) && !slow.ticket);
    assert(real_now() - begin >= 1500000000 && recount_calls == old);
    assert(!ps5_wait_count && !ps5_wait_bytes && !ps5_retry_owner);
    ps5_foreground = ps5_owner = threaded_sleep = 0;
    free_pool = 10ull << 30;
    puts("Wine recovery bounds: 32 queued callers, overflow rejection, shutdown cancellation and 1.5 s hard ceiling passed");
}

static void test_recovery_after_stale_hints(void)
{
    const SIZE_T mib = 1u << 20, p = host_page_size;
    const SIZE_T request = 32 * mib;
    model_clock = 20000000000ULL;
    ps5_head = ps5_depth = ps5_recent_head = ps5_recent_count = 0;
    ps5_fault_errors = ps5_urgent_out = ps5_cooldown = 0;
    ps5_out = ps5_next_feedback = ps5_in = ps5_next_restore = 0;
    force_recount = 1;
    recovery_budget = budget;
    recount_base = 11911168;
    clean_pool = 10747904;
    reclaim_spent = 0;
    host_prot_record(start, p, PS5_ZERO_PINNED);
    for (unsigned i = 0; i < 40000; ++i) ps5_queue_page(start);
    for (unsigned i = 1; i <= 2048; ++i) {
        assert(live[i] && !was_saved[i]);
        host_prot_record(start + i * p, p, PS5_ZERO_READY);
        ps5_queue_page(start + i * p);
    }
    unsigned before = batches;
    assert(recover_complete(request));
    assert(ps5_out && live[0] && !ps5_urgent_out && ps5_depth >= 512);
    assert(reclaim_spent == 10747904 && recount_base + reclaim_spent + ps5_out * p >= 36 * mib);
    assert(batches - before <= 32 && !batch_open);
    assert(ps5_zero_prepare(start, 2049 * p) && ps5_in == ps5_out);
    ps5_depth = ps5_recent_count = 0;
    reclaim_spent = 0;
    assert(!recover_complete(request));
    clean_pool = 16 * mib;
    assert(recover_complete(16 * mib));
    force_recount = 0;
    model_clock = 0;
    puts("Wine R93 post-refusal budget recovered beyond 40000 stale hints and admitted a different request");
}

/* Between recovery rounds another thread refaults saved pages, each
 * replacing a resident page. These restores cost zero net physical pages.
 * A separate allocator takes up to eight pages of the actual release. */
static unsigned refault_cursor;
static void exchange_at_handoff(void)
{
    if (!ps5_foreground || budget == recovery_budget) return;
    unsigned before = budget;
    for (unsigned i = 0; i < 32; ++i) {
        while (refault_cursor < MODEL_PAGES && !was_saved[refault_cursor]) ++refault_cursor;
        assert(refault_cursor < MODEL_PAGES);
        assert(!ps5_fault_replace(start + refault_cursor++ * (SIZE_T)host_page_size));
    }
    assert(budget == before && !batch_open && !recycling);
    if (budget - recovery_budget >= 8) recovery_budget += 8;
}

static void test_empty_pool_recovery(void)
{
    enum { ready = 16384, hints = 770174 };
    const SIZE_T p = host_page_size, mib = 1u << 20;
    const SIZE_T requests[] = {2 * mib, 2 * mib, 4 * mib, 2359296 + 1, 7340032 + 128};
    model_clock = 21000000000ULL;
    ps5_head = ps5_depth = ps5_recent_head = ps5_recent_count = 0;
    ps5_fault_errors = ps5_urgent_out = ps5_cooldown = 0;
    ps5_out = ps5_next_feedback = ps5_in = ps5_next_restore = 15000;
    force_recount = 1;
    free_pool = clean_pool = recount_base = reclaim_spent = 0;
    host_prot_record(start, p, PS5_ZERO_PINNED);
    host_prot_record(start + p, ready * p, PS5_ZERO_READY);
    for (unsigned i = 0; i < hints - ready; ++i) ps5_queue_page(start);
    for (unsigned i = 1; i <= ready; ++i) ps5_queue_page(start + i * p);
    assert(ps5_depth == hints);
    refault_cursor = 1;
    on_release = exchange_at_handoff;
    unsigned failures = 0, exchanges = ps5_exchange_restore;
    for (unsigned i = 0; i < sizeof(requests) / sizeof(*requests); ++i) {
        /* Each new allocation sees the same empty shared pool, including
         * both heap attempts for the image and the subsequent buffer. */
        recovery_budget = budget;
        recount_calls = 0;
        int retry = recover_complete(requests[i]);
        assert(!ps5_foreground && !batch_open && !ps5_fault_errors && live[0]);
        assert(recount_calls <= 16);
        assert(!retry || (recount_calls >= 2 && physical_free() >= requests[i]));
        if (!retry) ++failures;
    }
    on_release = NULL;
    assert(ps5_exchange_restore > exchanges && !failures);
    /* A clean pass can look sufficient until another thread uses it.
     * Compare actual progress against the previous native sample. */
    for (unsigned lost = 2; lost <= 3; ++lost) {
        clean_pool = 3 * mib;
        reclaim_spent = 0;
        recovery_budget = budget;
        recount_calls = 0;
        stolen_clean = lost * mib;
        assert(recover_complete(2 * mib));
        assert(recount_calls == 3 && budget > recovery_budget && physical_free() >= 2 * mib);
    }
    stolen_clean = reclaim_spent = 0;
    /* No usable release when another allocator takes every page. */
    competing = 1;
    recount_calls = 0;
    assert(!recover_complete(3 * mib) && !physical_free());
    assert(recount_calls >= 2 && recount_calls <= 16 && !ps5_foreground && !batch_open);
    competing = force_recount = 0;
    recovery_budget = 0;
    assert(ps5_zero_prepare(start, (ready + 1) * p) && ps5_in == ps5_out && live[0]);
    model_clock = 0;
    puts("Wine empty pool recovered both image attempts, buffer and odd sizes during concurrent replacement");
}

static void test_recovery_progress_deadline(void)
{
    /* The first two observations reproduce the R100 heap attempts.
     * 20 and 24 half-MiB batches took 195451 and 194289 us respectively. */
    static const struct {
        SIZE_T request, initial;
        ULONG64 delay;
        unsigned rounds;
        int pages;
    } cases[] = {
        {53084160, 17498112, 9772550, 20, -136},
        {53084160, 32440320, 8095375, 24, 261},
        {(37u << 20) + 128, 3u << 20, 9000000, 0, 0},
    };
    enum { ready = 16384 };
    const SIZE_T p = host_page_size;
    unsigned failures = 0;
    ps5_head = ps5_depth = ps5_recent_head = ps5_recent_count = 0;
    ps5_fault_errors = ps5_urgent_out = ps5_cooldown = 0;
    clean_pool = reclaim_spent = stolen_clean = 0;
    force_recount = 1;
    host_prot_record(start, p, PS5_ZERO_PINNED);
    host_prot_record(start + p, ready * p, PS5_ZERO_READY);
    for (unsigned i = 1; i <= ready; ++i) ps5_queue_page(start + i * p);
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        ULONG64 begin = model_clock = 40000000000ULL + i * 3000000000ULL;
        batch_stop = begin + 1500000000ULL;
        batch_ns = cases[i].delay;
        drift_batches = cases[i].rounds;
        drift_pages = cases[i].pages;
        recovery_budget = budget;
        recount_base = cases[i].initial;
        recount_calls = 0;
        assert(physical_free() == cases[i].initial);
        int retry = recover_complete(cases[i].request);
        assert(!batch_open && !ps5_foreground && !ps5_fault_errors && live[0]);
        assert(!drift_batches && !drift_pages && model_clock - begin >= 192000000);
        assert(!retry || (physical_free() >= cases[i].request && recount_calls >= 3));
        if (!retry) ++failures;
    }
    /* A 16 MiB request, 2 MiB of margin and 3 MiB free require 15 MiB.
     * Two quick 32-page batches should allow fourteen full 64-page writes. */
    recovery_budget = budget;
    batch_ns = 3000000;
    unsigned prior = batches;
    unsigned released = unlocked_batches;
    assert(recover_complete(16u << 20));
    assert(batches - prior == 16 && physical_free() == (18u << 20));
    assert(unlocked_batches - released == 16);
    recovery_budget = budget;
    released = unlocked_batches;
    assert(!pthread_mutex_lock(&ps5_pulse_gate));
    assert(recover_complete(4u << 20));
    assert(unlocked_batches == released && !batch_open);
    assert(!pthread_mutex_unlock(&ps5_pulse_gate));
    assert(ps5_recovery_slice(1, 1u << 20, 5000000) == 16000000);
    assert(ps5_recovery_slice(1u << 20, 1u << 20, 50000000) == 75000000);
    assert(ps5_recovery_slice(1u << 20, p, 50000000) == 192000000);
    /* No extension for nominal saves when another owner takes every
     * release. A slow in-flight write may finish past the deadline. */
    competing = 1;
    recovery_budget = budget;
    batch_ns = 10000000;
    batch_stop = model_clock + 192000000;
    assert(!recover_complete(52u << 20));
    assert(budget > recovery_budget && physical_free() == recount_base);
    competing = 0;
    recovery_budget = budget;
    /* Steady progress cannot extend recovery forever. There are still
     * eligible pages at the deadline, so exhaustion cannot mask a loop. */
    batch_stop = model_clock + 1500000000ULL;
    assert(!recover_complete(256u << 20));
    assert(physical_free() > recount_base && ps5_depth > 512 && !ps5_foreground);
    recovery_budget = budget;
    /* One blocked batch exhausts even the hard limit despite progress. */
    batch_stop = model_clock + 1500000000ULL;
    batch_ns = 2100000000ULL;
    unsigned before = batches;
    assert(!recover_complete(53u << 20));
    assert(batches == before + 1 && physical_free() > recount_base && !batch_open && !ps5_foreground);
    batch_ns = batch_stop = model_clock = 0;
    force_recount = recovery_budget = 0;
    assert(ps5_zero_prepare(start, (ready + 1) * p) && ps5_in == ps5_out && live[0]);
    assert(!failures);
    puts("Wine slow recovery passed measured R100 progress, competing allocations and deadline stops");
}

/* R101 recorded total physical deltas, not individual CPU publications.
 * One possible interleaving has two short bursts and concurrent frees.
 * Charge every first touch to zero_filled, only the net loss to the pool. */
static unsigned burst_case, burst_stage;
static SIZE_T burst_peak;
static void cpu_burst_at_handoff(void)
{
    const SIZE_T p = host_page_size;
    if (!ps5_foreground || budget == recovery_budget) return;
    unsigned moved = budget - recovery_budget;
    if (burst_case == 0) {
        if (moved >= 64) batch_ns = 4673000; /* One fast double batch. */
        if (!burst_stage && moved >= 288) {
            zero_filled += 224 * p;
            recovery_budget += 192;
            burst_peak = physical_free();
            ++burst_stage;
        } else if (burst_stage == 1 && moved + 192 >= 329) {
            zero_filled += 104 * p;
            recovery_budget += 72;
            assert(physical_free() > recount_base && physical_free() < burst_peak);
            ++burst_stage;
        }
    } else if (burst_case == 1) {
        if (!burst_stage && moved >= 251) {
            zero_filled += 685 * p;
            recount_base -= 685 * p;
            assert(physical_free() < 50577408);
            ++burst_stage;
        }
    } else {
        zero_filled += moved * p;
        recovery_budget = budget;
        ++burst_stage;
    }
}

/* A burst arrives every time the VM is dropped. The CPU can use all
 * newly freed pages, plus pages whose offsets it owns privately. */
static unsigned pair_next, pair_stop, pair_turns;
static void race_pending_at_handoff(void)
{
    if (!ps5_foreground) return;
    const SIZE_T p = host_page_size;
    unsigned due = 32;
    ++pair_turns;
    if (!ps5_contended && due > physical_free() / p) due = physical_free() / p;
    while (due--) {
        assert(pair_next < pair_stop);
        char *v = start + pair_next++ * p;
        SIZE_T before = physical_free();
        assert(ps5_zero_pending(v) && !ps5_fault_fill(v, p * 16));
        assert(contents[index_for(v)] == 0);
        if (ps5_contended) assert(before == physical_free());
    }
}

static void test_paired_recovery(void)
{
    enum { cold = 12288, fresh = 4096 };
    const SIZE_T p = host_page_size;
    const unsigned old_budget = budget;
    const SIZE_T requests[] = {160 * p, 288 * p, 544 * p};
    for (unsigned i = 0; i < sizeof(requests) / sizeof(requests[0]); ++i) {
        ps5_head = ps5_depth = ps5_recent_count = ps5_recent_head = 0;
        ps5_fault_errors = ps5_urgent_out = ps5_out = ps5_in = 0;
        ps5_transfer = paired_draws = paired_credits = pair_turns = 0;
        model_clock = 82000000000ULL + 2000000000ULL * i;
        force_recount = pairing_model = 1;
        clean_pool = reclaim_spent = stolen_clean = recount_base = 0;
        /* Slow completion prevents the normal fast-batch ramp.
         * Simulated times are input conditions, not PS5 timings. */
        batch_ns = 4900000;
        capture_ns = 14000;
        pair_next = cold;
        pair_stop = cold + fresh;
        host_prot_record(start, cold * p, PS5_ZERO_READY);
        host_prot_record(start, p, PS5_ZERO_PINNED);
        for (unsigned j = 0; j < cold; ++j) {
            assert(live[j] && !was_saved[j]);
            contents[j] = (unsigned char)(j ^ 173);
            ps5_queue_page(start + j * p);
        }
        host_prot_record(start + cold * p, fresh * p, PS5_ZERO_PENDING);
        memset(live + cold, 0, fresh);
        memset(contents + cold, 0xaa, fresh);
        budget = recovery_budget = fresh;
        unsigned single = ps5_paired_single;
        on_release = race_pending_at_handoff;
        int ticket = __wine_ps5_gpu_recover(requests[i]);
        on_release = NULL;
        assert(ticket > 1 && !ps5_foreground && !ps5_contended && !recycling);
        assert(physical_free() >= requests[i] && pair_turns > 1 && paired_draws > 32);
        assert(pair_turns == 9 + (requests[i] / p - 160) / 32);
        assert(ps5_transfer_active());
        SIZE_T before = physical_free();
        assert(paired_credits == 32);
        while (paired_credits) assert(!ps5_fault_fill(start + pair_next++ * p, 16 * p));
        assert(!ps5_fault_fill(start + pair_next++ * p, 16 * p));
        assert(before == physical_free() && ps5_zero_pending(start + pair_next * p));
        assert(ps5_paired_single > single);
        unsigned newer = ps5_transfer_begin(model_clock);
        __wine_ps5_gpu_retry_done(ticket);
        assert(ps5_transfer_active());
        __wine_ps5_gpu_retry_done(newer);
        assert(!ps5_transfer_active());
        ps5_transfer_begin(model_clock);
        model_clock += 250000000;
        assert(!ps5_transfer_active() && !ps5_transfer);
        assert(!ps5_fault_errors && !ps5_urgent_out && !batch_open);
        printf("Wine paired GPU demand %zu KiB: %u first touches, %u prepaid/exchanged, %zu KiB free\n",
               requests[i] >> 10, pair_next - cold, paired_draws, physical_free() >> 10);
        force_recount = pairing_model = paired_credits = recovery_budget = 0;
        assert(ps5_zero_prepare(start, pair_stop * p) && ps5_out == ps5_in);
        for (unsigned j = 0; j < pair_stop; ++j) {
            assert(live[j] && !was_saved[j]);
            assert(contents[j] == (j < cold ? (unsigned char)(j ^ 173) : 0));
        }
        assert(!budget);
    }
    budget = old_budget;
    ps5_head = ps5_depth = ps5_recent_head = ps5_recent_count = 0;
    model_clock = batch_ns = capture_ns = 0;
}

static void test_recovery_cpu_bursts(void)
{
    enum { ready = 8192 };
    const SIZE_T p = host_page_size;
    unsigned failures = 0;
    force_recount = 1;
    clean_pool = reclaim_spent = stolen_clean = 0;
    for (burst_case = 0; burst_case < 3; ++burst_case) {
        SIZE_T request = (burst_case == 1 ? 64u : 8u) << 20;
        unsigned prefix = burst_case == 1 ? 1621 : 1103;
        unsigned split = burst_case == 1 ? 251 : 329;
        ps5_head = ps5_depth = ps5_recent_head = ps5_recent_count = 0;
        ps5_fault_errors = ps5_urgent_out = ps5_cooldown = 0;
        host_prot_record(start, p, PS5_ZERO_PINNED);
        host_prot_record(start + p, ready * p, PS5_ZERO_READY);
        for (unsigned i = 0; i < prefix; ++i) ps5_queue_page(start);
        for (unsigned i = 1; i <= ready; ++i) {
            ps5_queue_page(start + i * p);
            /* End the last observed batch at the stale scan limit. */
            if (i == split)
                for (unsigned j = split % 32; j < 256; ++j) ps5_queue_page(start);
        }
        model_clock = 60000000000ULL + burst_case * 3000000000ULL;
        batch_ns = burst_case == 1 ? 7241875 : 3000000;
        batch_stop = model_clock + (burst_case == 2 ? 192000000 : 1500000000);
        recovery_budget = budget;
        recount_base = burst_case == 1 ? 50577408 : 1409024;
        recount_extent = burst_case == 0 ? 753664 : 65536;
        recount_calls = burst_stage = 0;
        on_release = cpu_burst_at_handoff;
        int retry = recover_complete(request);
        on_release = NULL;
        assert(!ps5_foreground && !ps5_walking && !batch_open && !ps5_fault_errors && live[0]);
        assert(burst_stage && recount_calls >= 2 && ps5_depth > 512);
        if (burst_case == 2) {
            assert(!retry && physical_free() == recount_base);
        } else {
            assert(burst_stage == (burst_case ? 1u : 2u));
            assert(!retry || physical_free() >= request);
            assert(!retry || physical_free() >= request + PS5_CLUSTER * p);
            if (!retry) ++failures;
        }
        assert(ps5_zero_prepare(start, (ready + 1) * p) && ps5_in == ps5_out);
    }
    batch_ns = batch_stop = model_clock = 0;
    force_recount = recovery_budget = 0;
    assert(!failures);
    puts("Wine recovery passed R101 transient CPU bursts and stopped on sustained drain");
}

static void test_capture_budget(void)
{
    unsigned scanned;
    ULONG64 before = ps5_age_yields;
    model_clock = 30000000000ULL;
    ps5_head = ps5_depth = ps5_recent_head = ps5_recent_count = 0;
    for (unsigned i = 0; i < 16; ++i) {
        char *addr = start + i * (SIZE_T)host_page_size;
        assert(live[i] && !was_saved[i]);
        host_prot_record(addr, host_page_size, PS5_ZERO_READY);
        ps5_queue_page(addr);
    }
    capture_ns = 84037000;
    assert(ps5_age_batch(16, 0, &scanned, model_clock) == 1 && scanned == 1);
    assert(!batch_open && !ps5_walking && ps5_depth == 15 && was_saved[0] && live[1]);
    capture_ns = 500000;
    assert(ps5_age_batch(8, 0, &scanned, model_clock) == 4 && scanned == 4);
    /* A prior pool walk consumes the same service window. */
    assert(ps5_age_batch(8, 0, &scanned, model_clock - 1500000) == 1);
    assert(ps5_take_batch(8, 0, &scanned, TRUE) == 8);
    assert(ps5_age_yields == before + 3 && !ps5_walking && !batch_open);
    capture_ns = 0;
    assert(ps5_age_batch(2, 0, &scanned, model_clock) == 2);
    assert(ps5_zero_prepare(start, 16 * (SIZE_T)host_page_size));
    /* A pulse may walk stale hints but only opens one useful batch.
     * A slow search must stop at the end of its first group. */
    ps5_head = ps5_depth = 0;
    host_prot_record(start, host_page_size, PS5_ZERO_PINNED);
    for (unsigned i = 0; i < 5000; ++i) ps5_queue_page(start);
    host_prot_record(start + host_page_size, host_page_size, PS5_ZERO_READY);
    ps5_queue_page(start + host_page_size);
    assert(!pthread_mutex_lock(&ps5_pulse_gate));
    assert(!pthread_mutex_lock(&virtual_mutex));
    before = idle_batches;
    assert(!ps5_idle_batch(4, 0, model_clock - 500000) && ps5_depth == 5001 - 256);
    assert(!ps5_idle_batch(4, 0, model_clock) && ps5_depth == 5001 - 256 - 4096);
    assert(ps5_idle_batch(4, 0, model_clock) == 1 && !ps5_depth);
    assert(idle_batches == before + 1 && !ps5_pulse_io && !ps5_walking && !batch_open);
    assert(!pthread_mutex_unlock(&virtual_mutex));
    assert(!pthread_mutex_unlock(&ps5_pulse_gate));
    assert(ps5_zero_prepare(start, 2 * (SIZE_T)host_page_size));
    ps5_head = ps5_depth = 0;
    host_prot_record(start, 8 * (SIZE_T)host_page_size, PS5_ZERO_READY);
    for (unsigned i = 0; i < 8; ++i) ps5_queue_page(start + i * (SIZE_T)host_page_size);
    ps5_pulse_io = 1;
    assert(ps5_take_batch(8, 0, &scanned, TRUE) == 1 && scanned == 1);
    ps5_pulse_io = 0;
    assert(ps5_take_batch(8, 0, &scanned, TRUE) == 7);
    assert(ps5_zero_prepare(start, 8 * (SIZE_T)host_page_size));
    model_clock = 0;
    puts("Wine slow batch stopped between captures and preserved mandatory progress");
}

static void test_vm_service_time(void)
{
    const SIZE_T mib = 1u << 20, pool = 12288 * mib;
    const ULONG64 now = 10000000000ULL;
    ps5_in = 0;
    ps5_gpu_seen = now;
    assert(ps5_pressure_target(pool, 32 * mib, 1499 * mib, now) == 1499 * mib);
    ps5_in = 512;
    ps5_slow_streak = 0;
    assert(ps5_pressure_target(pool, 32 * mib, 1499 * mib, now) == 96 * mib);
    ps5_slow_streak = 2;
    assert(ps5_pressure_target(pool, 32 * mib, 1499 * mib, now) == 48 * mib);
    assert(ps5_pressure_target(pool, 32 * mib, 1499 * mib, now + 3000000000ULL) == 16 * mib);
    ps5_pressure_charge(now, now + 2000000, 48 * mib);
    assert(!ps5_pressure_due(now + 23999999));
    assert(ps5_pressure_due(now + 24000000));
    ps5_pressure_charge(now, now + 2000000, 16 * mib);
    assert(!ps5_pressure_due(now + 13999999));
    assert(ps5_pressure_due(now + 14000000));
    ps5_pressure_next = ps5_gpu_seen = ps5_pressure_ns = ps5_pressure_skips = 0;
    ps5_slow_streak = ps5_in = 0;
    puts("Wine pressure: shared service budget, active and idle ceilings passed");
}

static void test_small_burst(void)
{
    const SIZE_T mib = 1u << 20;
    const ULONG64 now = 41234000000000ULL;
    static const SIZE_T burst[] = {2359296, 9322496, 7372800, 7340032, 7340032, 14680064, 4194304};
    ULONG64 total = 0, out = ps5_out;
    unsigned calls = pressure_callbacks;
    ps5_idle_available = 5 * mib;
    ps5_small_sample = now - 100000000;
    /* No allocation thread may touch the VM, run a query or start a batch. */
    assert(!pthread_mutex_lock(&virtual_mutex));
    for (unsigned i = 0; i < sizeof(burst) / sizeof(*burst); ++i) {
        __wine_ps5_gpu_budget(burst[i]);
        total += burst[i];
    }
    assert(!pthread_mutex_unlock(&virtual_mutex));
    assert(ps5_small_traffic == total && !ps5_small_checks && pressure_callbacks == calls && ps5_out == out);
    ps5_backoff_ns = now + 1000000000;
    ps5_pressure_next = ps5_deadline_ns = ps5_check_ns = 0;
    ps5_peak_gpu = 0;
    model_clock = now;
    free_pool = 5 * mib;
    clean_credit = 2 * mib;
    __wine_ps5_private_pulse();
    assert(ps5_small_checks == 1 && ps5_small_peak == total && ps5_small_cursor == total);
    assert(ps5_small_clean == clean_credit && ps5_idle_available == 7 * mib && ps5_out == out);
    assert(pressure_callbacks == calls + 1);
    __wine_ps5_gpu_budget(8 * mib);
    assert(!ps5_small_pressure(now + 31000000) && ps5_small_pressure(now + 32000000));
    assert(!ps5_small_pressure(now + 300000000) && !ps5_small_peak);
    model_clock = ps5_gpu_seen = ps5_small_traffic = ps5_small_cursor = 0;
    ps5_small_next = ps5_small_sample = ps5_small_until = ps5_small_clean = ps5_small_checks = 0;
    ps5_deadline_ns = ps5_check_ns = ps5_idle_debt = ps5_backoff_ns = clean_credit = 0;
    free_pool = 10ull << 30;
    puts("R97 small GPU burst: callback coalescing, clean credit, refault protection and expiry passed");
}

static void test_fault_replacement(void)
{
    const size_t p = host_page_size;
    char *fresh = start + (PAGES - 1) * p;
    ps5_head = ps5_depth = ps5_recent_head = ps5_recent_count = 0;
    ps5_slow_streak = 0;
    set_page_vprot(start, LENGTH, PS5_ZERO_RW);
    host_prot_record(start, LENGTH, PS5_ZERO_READY);
    assert(ps5_prepare_io(start, p));
    host_prot_record(fresh, p, PS5_ZERO_PENDING);
    live[PAGES - 1] = 0;
    budget = 0;
    clean_pool = 0;
    model_clock = 1000000000;
    for (unsigned i = 0; i < 4097; ++i) ps5_queue_page(start);
    for (unsigned i = 1; i < PAGES - 1; ++i) {
        contents[i] = (unsigned char)(i * 7);
        ps5_queue_page(start + i * p);
    }
    /* Host range preparation must never recycle its own prefix. */
    unsigned depth = ps5_depth;
    assert(!__wine_ps5_prepare_host_access(fresh, p) && ps5_depth == depth);
    assert(!ps5_fault_fill(fresh, p) && live[PAGES - 1] && !contents[PAGES - 1]);
    assert(ps5_exchange_zero == 1 && ps5_exchange_pages == 4 && budget == 3);
    assert(live[0] && !was_saved[0] && was_saved[1] && was_saved[4] && live[5]);
    budget = 0;
    depth = ps5_depth;
    io_error = 1;
    assert(ps5_fault_fill(start + p, p) == -1 && was_saved[1] && ps5_depth == depth);
    io_error = 0;
    assert(!ps5_fault_fill(start + p, p) && live[1] && contents[1] == 7);
    assert(ps5_exchange_restore == 1 && ps5_exchange_pages == 5 && was_saved[5] && !budget);
    ps5_head = ps5_depth = 0;
    for (unsigned i = 0; i < 70000; ++i) ps5_queue_page(start);
    assert(ps5_fault_fill(start + 2 * p, p) == -ENOMEM && was_saved[2]);
    assert(ps5_exchange_failed == 1 && ps5_depth == 70000 - 65536);
    assert(!recycling && !batch_open && !ps5_walking);
    budget = PAGES;
    for (unsigned i = 1; i < PAGES - 1; ++i) {
        if (was_saved[i]) assert(!ps5_fault_fill(start + i * p, p));
        assert(live[i] && contents[i] == (unsigned char)(i * 7));
    }
    model_clock = 0;
    puts("Fault replacement passed pinned hints, zero, restore, I/O failure and bounded stale scans");
}

static void test_exchange_stream(void)
{
    const SIZE_T p = host_page_size;
    unsigned prev = budget, old_groups = ps5_exchange_groups, old_extra = ps5_exchange_extra;
    ps5_depth = ps5_head = ps5_recent_head = ps5_recent_count = 0;
    ps5_in = ps5_out = ps5_fault_errors = ps5_exchange_last = 0;
    ps5_slow_streak = 1;
    budget = clean_pool = paired_credits = paired_draws = 0;
    pairing_model = 1;
    model_clock = 180000000000ULL;
    host_prot_record(start, 8192 * p, PS5_ZERO_READY);
    for (unsigned i = 0; i < 8192; ++i) {
        assert(live[i] && !was_saved[i]);
        contents[i] = (unsigned char)(i ^ 93);
        ps5_queue_page(start + i * p);
    }
    /* A mandatory restore has no physical offset. Prime one donor
     * without treating its offset as free or recording a burst. */
    char *v = start + 8191 * p;
    assert(!__wine_ps5_save_rw(v));
    ++ps5_out;
    host_prot_record(v, p, PS5_ZERO_SAVED);
    budget = 0;
    unsigned old = batches;
    assert(!ps5_fault_fill(v, p) && !paired_credits && !budget);
    for (unsigned i = 0; i < 16; ++i) {
        model_clock += 1000000;
        assert(was_saved[i] && !ps5_fault_fill(start + i * p, p));
        assert(contents[i] == (unsigned char)(i ^ 93) && budget == paired_credits);
    }
    assert(!recycling && !paired_credits && !budget && batches == old + 3);
    assert(ps5_exchange_groups == old_groups + 2 && ps5_exchange_extra == old_extra + 14);
    assert(ps5_recent_count == 17 && ps5_depth == 8192 - 17);
    model_clock += 17000000;
    assert(!ps5_fault_fill(start + 16 * p, p) && !paired_credits);
    assert(ps5_exchange_groups == old_groups + 2 && !ps5_fault_errors);
    model_clock += 1000000;
    batch_ns = 5000000;
    for (unsigned i = 17; i <= 25; ++i)
        assert(!ps5_fault_fill(start + i * p, p) && contents[i] == (unsigned char)(i ^ 93));
    assert(!paired_credits && ps5_exchange_groups == old_groups + 3 && model_clock < ps5_exchange_pause);
    pairing_model = ps5_slow_streak = ps5_exchange_last = ps5_exchange_pause = 0;
    batch_ns = model_clock = paired_draws = 0;
    budget = 1;
    assert(ps5_zero_prepare(start, 8192 * p) && ps5_out == ps5_in && !budget);
    budget = prev;
    puts("Wine exchange stream: 17 mandatory restores, three batches, protected HOT pages and expiry passed");
}

static void test_adjacent_spill(struct file_view *view)
{
    const size_t p = host_page_size;
    model_len = view->size = LENGTH;
    view->base = start;
    view->protect = VPROT_READ | VPROT_WRITE;
    view->private = TRUE;
    ps5_recent_count = ps5_foreground = ps5_pulse_io = ps5_contended = 0;
    io_error = batch_error = 0;
    subpage_guard = -1;
    set_page_vprot(start, LENGTH, PS5_ZERO_RW);
    for (unsigned mode = 0; mode < 4; ++mode) {
        ps5_head = PS5_HISTORY - 5;
        ps5_depth = model_groups = model_span_pages = model_span_refused = 0;
        model_spans = mode == 1 ? 2 : 1;
        budget = 0;
        host_prot_record(start, LENGTH, PS5_ZERO_READY);
        for (unsigned i = 0; i < PAGES; ++i) {
            live[i] = 1;
            was_saved[i] = 0;
            contents[i] = i ^ 0xd5;
            ps5_queue_page(start + i * p);
        }
        host_prot_record(start + 7 * p, p, PS5_ZERO_PINNED);
        host_prot_record(start + 21 * p, p, PS5_ZERO_HOT);
        subpages(start + 33 * p)[3] = VPROT_GUARD;
        unsigned scanned;
        mutex_lock(&virtual_mutex);
        ps5_foreground = mode != 3;
        unsigned moved = ps5_capture_batch(64, 57, &scanned, FALSE, 0,
                           mode == 2 ? PS5_CAPTURE_LOCKED : mode == 3 ? PS5_CAPTURE_IDLE : PS5_CAPTURE_GPU);
        ps5_foreground = 0;
        mutex_unlock(&virtual_mutex);
        assert(moved == 64 && scanned == 67 && ps5_depth == PAGES - scanned);
        assert(live[7] && live[21] && live[33] && live[67]);
        assert(budget == 64 && !batch_open && !ps5_walking);
        if (mode == 0 || mode == 3) assert(model_groups && model_span_pages >= 60);
        else assert(!model_groups && (mode == 1 ? model_span_refused <= 14 && model_span_refused : !model_span_refused));
        for (unsigned i = 0; i < PAGES; ++i) {
            if (!live[i]) {
                assert(*host_prot_entry((UINT_PTR)(start + i * p) >> 14, 0) == PS5_ZERO_SAVED);
                assert(!__wine_ps5_load_rw(start + i * p));
            }
            assert(contents[i] == (i ^ 0xd5));
        }
        assert(!budget);
    }
    model_spans = 0;
    puts("Wine VM cold spans: ring wrap, protection leaf, pin, HOT, guard, fragmented and fault isolation passed");
}

int main(void)
{
    struct file_view view = {VPROT_READ | VPROT_WRITE, TRUE, start, LENGTH};
    owner = &view;
    const size_t page = host_page_size;
    assert(sizeof(ps5_private_regions) == 65536);
    ps5_mark_regions(63ull << 21, 67ull << 21);
    assert(ps5_private_regions[0] == 1ull << 63 && ps5_private_regions[1] == UINT64_MAX);
    assert(ps5_private_regions[2] == 3);
    ps5_mark_regions((1ull << 40) - 1, 2);
    assert(ps5_private_regions[8191] == 1ull << 63);
    ps5_mark_regions(1ull << 40, 1);
    memset(ps5_private_regions, 0, sizeof(ps5_private_regions));
    memset(contents, 0xa5, sizeof(contents));
    assert(!ps5_zero_mark(&view, start, LENGTH));
    host_prot_record(start, LENGTH, HOST_PROT_KNOWN | PROT_NONE);
    assert(!ps5_zero_mark(&view, start + 1, LENGTH));
    assert(!ps5_zero_mark(&view, start, page));
    view.private = FALSE;
    assert(!ps5_zero_mark(&view, start, LENGTH));
    view.private = TRUE;
    view.protect |= VPROT_GUARD;
    assert(!ps5_zero_mark(&view, start, LENGTH));
    view.protect &= ~VPROT_GUARD;
    reserved = 0;
    assert(!ps5_zero_mark(&view, start, LENGTH));
    reserved = 1;
    pressure = 2;
    assert(!ps5_defer_commit(LENGTH));
    loader = 1;
    pressure = 0;
    assert(!ps5_defer_commit(LENGTH));
    pressure = 1;
    assert(ps5_defer_commit(65536) && ps5_zero_mark(&view, start, 65536));
    assert(!attempts && ps5_zero_pending(start + 3 * page));
    assert(!ps5_zero_mark(&view, start, 65536) && ps5_denied >= 65536);
    host_prot_record(start, 65536, HOST_PROT_KNOWN | PROT_NONE);
    pressure = 2;
    assert(!ps5_defer_commit(49152) && ps5_defer_commit(65536));
    assert(!ps5_zero_mark(&view, start, 65536 - page));
    assert(ps5_zero_mark(&view, start, 65536) && zero_small == 2 * 65536);
    assert(!ps5_zero_mark(&view, start, 65536));
    host_prot_record(start, 65536, HOST_PROT_KNOWN | PROT_NONE);
    pressure = 1;
    assert(ps5_defer_commit(LENGTH));
    can_defer = 0;
    assert(!ps5_zero_mark(&view, start, LENGTH));
    can_defer = 1;
    assert(ps5_zero_mark(&view, start, LENGTH));
    assert(!ps5_zero_mark(&view, start, LENGTH));
    assert(!attempts && ps5_zero_pending(start) && ps5_zero_pending(start + LENGTH - page));
    assert(__wine_ps5_prepare_host_access(start, 0) && !attempts);
    assert(!__wine_ps5_prepare_host_access((void *)(UINTPTR_MAX - 3), page));
    assert(!__wine_ps5_prepare_host_access((void *)(user_space_limit - 3), page));
    assert(__wine_ps5_prepare_host_access((void *)user_space_limit, page) && !attempts);
    /* Crossing a protection-cache leaf at the very last byte needs two pages. */
    assert(__wine_ps5_prepare_host_access(start + LENGTH / 2 - 1, 2));
    assert(live[63] && live[64] && !live[62] && !live[65]);
    const void *retry_page = NULL, *retry_pc = NULL;
    const void *published = start + 63 * page;
    assert(ps5_zero_peer(published, start, &retry_page, &retry_pc));
    assert(!ps5_zero_peer(published, start, &retry_page, &retry_pc));
    assert(!ps5_zero_peer(start, start, &retry_page, &retry_pc));
    assert(ps5_zero_peer(published, start + 1, &retry_page, &retry_pc));
    contents[63] = 0x5a;
    assert(__wine_ps5_prepare_host_access(start + 62 * page, 4 * page));
    assert(live[62] && live[65] && contents[63] == 0x5a);
    unsigned before = attempts;
    assert(!ps5_zero_fill(start + 63 * page, page) && attempts == before);
    /* A full pool fails immediately, with a bounded fallback to one page. */
    budget = 0;
    assert(!__wine_ps5_prepare_host_access(start, 4 * page));
    assert(attempts - before <= 2 && !live[0] && ps5_zero_pending(start));
    budget = 1;
    assert(!__wine_ps5_prepare_host_access(start, 4 * page));
    assert(live[0] && !live[1]);
    contents[0] = 0x7f;
    budget = PAGES;
    max_pages = 1;
    assert(__wine_ps5_prepare_host_access(start, 4 * page));
    assert(contents[0] == 0x7f && live[3] && !live[4]);
    max_pages = 16;
    /* A union of 0x23 can still hide an uncommitted 4 KiB neighbour. */
    subpages(start + 5 * page)[3] = 0;
    assert(get_host_page_vprot(start + 5 * page) == PS5_ZERO_RW);
    assert(!ps5_first_touch_rw(start + 5 * page));
    subpages(start + 5 * page)[3] = VPROT_GUARD;
    guest[5] |= VPROT_GUARD;
    assert(!__wine_ps5_prepare_host_access(start + 4 * page, 3 * page));
    assert(live[4] && !live[5] && !live[6]);
    guest[5] = PS5_ZERO_RW;
    subpages(start + 5 * page)[3] = PS5_ZERO_RW;
    test_adaptive_touch();
    {
        const void *last = NULL, *pc = NULL;
        unsigned depth = ps5_depth, old_budget = budget;
        ULONG64 filled = zero_filled;
        char *at = start + 16 * page;
        budget = 0;
        flex_pages = 2;
        assert(!ps5_zero_fill(at, 4 * page));
        assert(ps5_zero_peer(at, start, &last, &pc));
        assert(!ps5_zero_peer(at, start, &last, &pc));
        assert(!ps5_zero_fill(at + page, page));
        assert(!flex_pages && ps5_depth == depth && zero_filled == filled);
        assert(*host_prot_entry((UINT_PTR)at >> 14, 0) == PS5_ZERO_PINNED);
        assert(!ps5_candidates(&view, at, 2 * page, 1));
        live[16] = live[17] = 0;
        host_prot_record(at, 2 * page, PS5_ZERO_PENDING);
        ps5_touch_left = 0;
        ps5_touch_pages = 16;
        budget = old_budget;
    }
    pthread_t threads[16];
    before = attempts;
    for (unsigned i = 0; i < 16; ++i) assert(!pthread_create(&threads[i], NULL, prepare, start + 80 * page));
    for (unsigned i = 0; i < 16; ++i) assert(!pthread_join(threads[i], NULL));
    assert(attempts == before + 1 && live[80] && live[95] && !live[96]);
    pressure = 2;
    assert(ps5_defer_commit(LENGTH));
    char *cold = start + 96 * page;
    assert(!ps5_zero_fill(cold, 16 * page));
    assert(live[99] && !live[100]);
    assert(!ps5_has_backing_fault(cold));
    assert(ps5_has_backing_fault(cold + 4 * page));
    assert(ps5_prepare_io(cold - page, 1));
    assert(ps5_candidates(&view, cold - page, 5 * page, 2) == 30);
    assert(ps5_pin_io(cold + page - 1, 2));
    assert(ps5_candidates(&view, cold, 4 * page, 2) == 12);
    subpage_guard = 98 * 4 + 2;
    assert(ps5_candidates(&view, cold, 4 * page, 2) == 8);
    subpage_guard = -1;
    contents[98] = 42;
    assert(ps5_zero_peer(cold + 2 * page, start, &retry_page, &retry_pc));
    assert(!ps5_zero_peer(cold + 2 * page, start, &retry_page, &retry_pc));
    ps5_discard_pages(cold, 4);
    assert(!live[98] && ps5_zero_pending(cold + 2 * page));
    assert(!ps5_zero_fill(cold + 2 * page, page) && !contents[98]);
    assert(ps5_zero_peer(cold + 2 * page, start, &retry_page, &retry_pc));
    assert(!ps5_zero_peer(cold + 2 * page, start, &retry_page, &retry_pc));
    ps5_save_pages(cold, 8);
    assert(saved_page == -1);
    guest[99] = VPROT_COMMITTED;
    host_prot_record(cold + 3 * page, page, HOST_PROT_KNOWN | PROT_NONE);
    ps5_save_pages(cold, 8);
    assert(saved_page == 99 && !ps5_pin_io(cold + 3 * page, 1));
    saved_page = -1;
    guest[99] = PS5_ZERO_RW;
    host_prot_record(cold + 3 * page, page, HOST_PROT_KNOWN | PROT_READ | PROT_WRITE);
    assert(__wine_ps5_prepare_host_access(start + LENGTH - 1, 1));
    assert(live[PAGES - 1] && !live[PAGES - 2]);
    assert(__wine_ps5_prepare_host_access(start, LENGTH));
    for (unsigned i = 0; i < PAGES; ++i) assert(live[i] && !ps5_zero_pending(start + i * page));
    assert(contents[63] == 0x5a && contents[0] == 0x7f);
    /* Model ordinary CPU publications adjacent to an externally pinned
     * page. Reclaim a prefix, fault one page, pin another and retry. */
    ps5_head = ps5_depth = 0;
    for (unsigned i = 6; i < 12; ++i) {
        contents[i] = 0xc0 + i;
        host_prot_record(start + i * page, page, PS5_ZERO_READY);
        ps5_queue_page(start + i * page);
    }
    assert(ps5_prepare_io(start + 7 * page, 1));
    unsigned scanned;
    assert(ps5_age_batch(3, 0, &scanned, 0) == 3 && scanned == 4);
    assert(was_saved[6] && live[7] && was_saved[8] && was_saved[9]);
    io_error = 1;
    assert(ps5_zero_fill(start + 6 * page, page) < 0 && was_saved[6] && !live[6]);
    io_error = 0;
    assert(!ps5_zero_fill(start + 6 * page, page) && live[6] && contents[6] == 0xc6);
    assert(ps5_prepare_io(start + 8 * page, 2 * page));
    assert(contents[8] == 0xc8 && contents[9] == 0xc9);
    assert(ps5_age_batch(2, 0, &scanned, 0) == 2 && was_saved[10] && was_saved[11]);
    assert(!ps5_age_batch(1, 2, &scanned, 0) && !scanned && live[6]);
    /* Stale hints and repeated full turns cannot evict this refault. */
    for (unsigned i = 0; i < 4097; ++i) ps5_queue_page(start + 6 * page);
    for (unsigned i = 0; i < 64; ++i) assert(!ps5_age_batch(32, 0, &scanned, 0));
    assert(live[6] && !ps5_depth);
    assert(*host_prot_entry((UINT_PTR)(start + 6 * page) >> 14, 0) == PS5_ZERO_HOT);
    assert(ps5_prepare_io(start + 10 * page, 2 * page));
    assert(!ps5_age_batch(1, ps5_depth, &scanned, 0));
    assert(ps5_working_target(12ull << 30, 1ull << 30) > (1ull << 30));
    assert(ps5_working_target(12ull << 30, 2ull << 30) > (2ull << 30));
    ps5_private_commit_pressure(page);
    __wine_ps5_gpu_budget(16u << 20);
    /* The same controller must recover different deficits. The 4096
     * newest hints are retained across a burst. Pinned spans stay live. */
    for (unsigned wanted = 1; wanted <= 3; ++wanted) {
        ps5_head = ps5_depth = 0;
        ps5_peak_gpu = ps5_cooldown = 0;
        SIZE_T request = ((SIZE_T)wanted * 256 + 17) << 20;
        SIZE_T goal = ps5_working_target(12ull << 30, request);
        free_pool = goal - wanted * 32 * page;
        for (unsigned i = 0; i < PAGES; ++i) {
            assert(live[i] && !was_saved[i]);
            contents[i] = i ^ 0x42;
            host_prot_record(start + i * page, page, PS5_ZERO_READY);
            ps5_queue_page(start + i * page);
        }
        for (unsigned i = 0; i < 4096; ++i) ps5_queue_page(start + 7 * page);
        assert(ps5_prepare_io(start + 7 * page, 1));
        ULONG64 out_before = ps5_out;
        unsigned previous = pressure_callbacks;
        __wine_ps5_gpu_budget(request);
        assert(ps5_out == out_before && live[7] && pressure_callbacks == previous);
        ps5_cpu_window = ps5_goal = ps5_cooldown = 0;
        ps5_private_commit_pressure(32u << 20);
        assert(ps5_out == out_before);
        free_pool = request - page;
        ps5_recent_count = ps5_recent_head = 0;
        __wine_ps5_gpu_budget(request);
        assert(ps5_out == out_before + PAGES - 1 && live[7] && pressure_callbacks == previous + 1);
        assert(ps5_prepare_io(start, LENGTH));
        for (unsigned i = 0; i < PAGES; ++i) {
            assert(live[i] && !was_saved[i] && contents[i] == (i ^ 0x42));
        }
    }
    ps5_out += 1024;
    ps5_in += 900;
    ps5_refault_feedback();
    assert(ps5_cooldown);
    SIZE_T cool = ps5_cooldown;
    for (unsigned i = 0; i < 4097; ++i) ps5_queue_page(start + 7 * page);
    ps5_private_commit_pressure(page);
    assert(ps5_cooldown == cool - page);
    test_fault_replacement();
    test_shared_pool_bursts(&view);
    test_sparse_commit_streams();
    test_wide_pool();
    test_exchange_stream();
    test_cold_controller();
    test_refault_isolation();
    test_verified_recovery();
    test_uma_accounting();
    test_first_turn_and_rebound();
    test_concurrent_leader();
    test_recovery_shutdown_and_clock();
    test_recovery_queue_metadata();
    test_recovery_fifo();
    test_recovery_limits();
    test_recovery_after_stale_hints();
    test_empty_pool_recovery();
    test_recovery_progress_deadline();
    test_recovery_cpu_bursts();
    test_paired_recovery();
    test_capture_budget();
    test_vm_service_time();
    test_small_burst();
    test_quiet_interval(&view);
    test_adjacent_spill(&view);
    puts("Wine demand-zero passed cross-leaf preparation, budgets, retry, guard and 16 concurrent imports");
    return 0;
}
