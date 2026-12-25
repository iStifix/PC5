/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "pw_wine_dmem.h"

typedef int BOOL, NTSTATUS;
typedef uintptr_t UINT_PTR;
typedef size_t SIZE_T;
typedef uint64_t ULONG64;
typedef unsigned long ULONG;
typedef unsigned char BYTE;
enum { FALSE, TRUE, VPROT_READ = 1, VPROT_WRITE = 2, VPROT_WRITECOPY = 8,
       VPROT_GUARD = 16, VPROT_COMMITTED = 32, PAGE_NOACCESS = 1, PAGE_READWRITE = 4, PAGE_WRITECOPY = 8,
       STATUS_SUCCESS = 0, STATUS_NO_MEMORY, STATUS_ACCESS_DENIED, STATUS_COMMITMENT_LIMIT, FALLBACK,
       host_page_size = 16384, host_page_mask = 16383, P = host_page_size, SUB = 4096, page_size = SUB };
/* Keep all size expressions wide, including the 3 GiB stress run. */
#ifdef PC5_RECOMMIT_STRESS
#define N 196608ul
#else
#define N 2304ul
#endif
#define __PROSPERO__ 1
#define ARRAY_SIZE(a) (sizeof(a) / sizeof(*(a)))
#define ROUND_SIZE(p,n,m) (((uintptr_t)(p) + (uintptr_t)(n) + (m)) & ~(uintptr_t)(m))
#define ROUND_ADDR(p,m) ((char *)((uintptr_t)(p) & ~(uintptr_t)(m)))
#define WARN(...) ((void)0)
#define ERR(...) ((void)0)
#define kernel_writewatch_register_range(a,b,c) ((void)0)
static void *anon_mmap_fixed(void *, SIZE_T, int, int);
static int mprotect_range(void *, SIZE_T, BYTE, BYTE);

/* Cross a protection-cache leaf at the centre. No guest data are mapped. */
static char *const base = (char *)(uintptr_t)(0x240000000ull - N / 2 * P);
struct file_view { unsigned protect; int private; void *base; SIZE_T size; };
static struct file_view view = { 3, 1, NULL, N * P };
static BYTE guest[4 * N];
static int force_exec_prot, use_kernel_writewatch, ps5_demand_mode = -1, wow64;
static int ps5_saved_pages = 1, loader = 1, reserved = 1, fallback, allocations;
static const void *deny, *closed;
static BOOL server_private_ready(void) { return loader; }
static BOOL is_wow64(void) { return wow64; }
static BOOL is_view_valloc(struct file_view *v) { return v->private; }
static int mmap_is_in_reserved_area(void *p, SIZE_T n) { assert(p && n); return reserved; }
static void __wine_ps5_file_commit_pressure(SIZE_T n) { assert(n); }
static void ps5_private_commit_pressure(SIZE_T n) { assert(n); }
static int pressure = 2;
int __wine_ps5_private_pressure(SIZE_T n) { assert(n); return pressure; }
static PwWineDmem dmem;
static unsigned queries;
extern int pw_wine_dmem_can_defer_total(PwWineDmem *, uintptr_t, size_t, size_t);
int __wine_ps5_can_defer_total(void *p, SIZE_T n, SIZE_T total)
{
    ++queries;
    return p != deny && pw_wine_dmem_can_defer_total(&dmem, (uintptr_t)p, n, total);
}
int __wine_ps5_can_defer(void *p, SIZE_T n) { return __wine_ps5_can_defer_total(p, n, n); }
static int __wine_ps5_closed_range(void *p, SIZE_T n, int op)
{
    assert(n && op == 3);
    return (uintptr_t)closed - (uintptr_t)p < n;
}
static SIZE_T get_vprot_range_size(char *p, SIZE_T n, BYTE mask, BYTE *prot)
{
    SIZE_T off = (p - base) / SUB, bytes = SUB;
    assert(off + n / SUB <= sizeof(guest) && mask == 255);
    *prot = guest[off];
    while (bytes < n && guest[off + bytes / SUB] == *prot) bytes += SUB;
    return bytes;
}
static void set_page_vprot(void *p, SIZE_T n, BYTE prot)
{
    memset(guest + ((char *)p - base) / SUB, prot, n / SUB);
}
static NTSTATUS set_protection(struct file_view *, void *, SIZE_T, ULONG);
static unsigned ps5_prepare_refused, inject_phase, inject_failures, inject_calls, inject_refusal;
static int ps5_closing, restored_case;
static unsigned rescues, deny_rescue, bad_reservation;
static char *rescue_base;
static SIZE_T rescue_bytes, rescue_fresh;
static int reject_after_rescue;
static BOOL ps5_commit_reclaim(void *p, SIZE_T n, SIZE_T fresh, unsigned phase)
{
    if (rescue_base) {
        assert(p == rescue_base && n == rescue_bytes && fresh == rescue_fresh && !phase && !rescues);
        ++rescues;
        if (reject_after_rescue) reserved = 0;
        return !deny_rescue;
    }
    assert(p == base && n == 257 * P && fresh == (phase ? 0 : n) && phase == inject_phase);
    assert(!rescues && inject_calls == 1 && !bad_reservation);
    ++rescues;
    return !deny_rescue;
}
static void *acquire(SIZE_T n) { ++allocations; return malloc(n); }
static void release(void *p) { assert(allocations > 0); --allocations; free(p); }
#define malloc acquire
#define free release
#include "recommit.inc"
#undef malloc
#undef free

static BYTE *entry(unsigned i) { return host_prot_entry((UINT_PTR)base / P + i, 0); }
static unsigned edges, fail_edge, remaps, fail_remap, restores, fail_again;
static int edge_errno;
static char *edge_at[2], *attempts[4];
static unsigned edge_count;
static SIZE_T edge_len[2];

static NTSTATUS set_protection(struct file_view *v, void *p, SIZE_T n, ULONG prot)
{
    assert(v == &view && p && n && prot);
    if (n >= P || !edge_at[0]) {
        ++fallback;
        if (inject_failures) {
            ++inject_calls;
            if (inject_calls > inject_failures) {
                set_page_vprot(p, n, PS5_ZERO_RW);
                return STATUS_SUCCESS;
            }
            if (!inject_phase) set_page_vprot(p, n, PS5_ZERO_RW);
            ps5_prepare_refused = inject_phase;
            errno = inject_refusal ? EACCES : ENOMEM;
            return STATUS_ACCESS_DENIED;
        }
        return FALLBACK;
    }
    unsigned index = rescues && !restored_case ? edges - fail_edge : edges;
    assert(prot == PAGE_READWRITE && edges < 4 && index < edge_count);
    assert(edge_at[index] == p && edge_len[index] == n);
    assert(host_prot_matches(host_prot_pages(p, n), PROT_NONE));
    attempts[edges] = ROUND_ADDR(p, P - 1);
    set_page_vprot(p, n, PS5_ZERO_RW);
    ++edges;
    if (edges == fail_edge || edges == fail_again) {
        host_prot_record(p, n, 0);
        errno = edge_errno;
        return STATUS_ACCESS_DENIED;
    }
    host_prot_record(p, n, HOST_PROT_KNOWN | PROT_READ | PROT_WRITE);
    return STATUS_SUCCESS;
}

static void *anon_mmap_fixed(void *p, SIZE_T n, int prot, int flags)
{
    assert(prot == PROT_NONE && !flags && !(((uintptr_t)p | n) & (P - 1)));
    if (bad_reservation) return MAP_FAILED;
    if (edge_at[0] && !restored_case) {
        unsigned first = rescues ? fail_edge : 0;
        assert(n == P && remaps < edges && p == attempts[edges - 1 - (remaps - first)]);
        for (unsigned i = 0; i < 4; ++i)
            assert(!(guest[((char *)p - base) / SUB + i] & VPROT_COMMITTED));
        ++remaps;
        if (remaps == fail_remap) { errno = EIO; return MAP_FAILED; }
    }
    host_prot_record(p, n, HOST_PROT_KNOWN | PROT_NONE);
    return p;
}

static int mprotect_range(void *p, SIZE_T n, BYTE set, BYTE clear)
{
    assert(p && n && !set && !clear);
    ++restores;
    host_prot_record(p, n, HOST_PROT_KNOWN | PROT_NONE);
    return 0;
}

static void layout(void)
{
    const BYTE kinds[] = { PS5_ZERO_PENDING, PS5_ZERO_READY, PS5_ZERO_HOT, PS5_ZERO_SAVED,
                           PS5_ZERO_PINNED, HOST_PROT_KNOWN | PROT_READ | PROT_WRITE };
    host_prot_record(base, N * P, HOST_PROT_KNOWN | PROT_NONE);
    memset(guest, 3, sizeof(guest));
    for (unsigned i = 0; i < N; i += 2)
    {
        set_page_vprot(base + i * P, P, PS5_ZERO_RW);
        *entry(i) = kinds[(i / 2) % ARRAY_SIZE(kinds)];
    }
}

static void rejected(char *p, SIZE_T n, ULONG prot)
{
    BYTE hosts[N], before[sizeof(guest)];
    ULONG64 issued = zero_deferred, mixed = ps5_mixed_bytes, kept = ps5_kept_bytes;
    int calls = fallback;
    memcpy(before, guest, sizeof(guest));
    for (unsigned i = 0; i < N; i++) hosts[i] = *entry(i);
    assert(commit_pages(&view, p, n, prot) == FALLBACK && fallback == calls + 1);
    assert(!allocations && !memcmp(before, guest, sizeof(guest)));
    for (unsigned i = 0; i < N; i++) assert(*entry(i) == hosts[i]);
    assert(issued == zero_deferred && kept == ps5_kept_bytes && mixed == ps5_mixed_bytes);
}

static void test_budget(void)
{
    /* Two four-page holes separated by an existing four-page run.
     * The split reserve occupies 32 entries, charged exactly once. */
    PwWineDmemRun table[41] = {{ (uintptr_t)base + 4 * P, 4 * P, P }};
    dmem.runs = table;
    dmem.run_count = 1;
    dmem.run_capacity = 37;
    set_page_vprot(base, 12 * P, VPROT_READ | VPROT_WRITE);
    set_page_vprot(base + 4 * P, 4 * P, PS5_ZERO_RW);
    host_prot_record(base, 12 * P, HOST_PROT_KNOWN | PROT_NONE);
    host_prot_record(base + 4 * P, 4 * P, PS5_ZERO_PINNED);
    queries = 0;
    rejected(base, 12 * P, PAGE_READWRITE);
    assert(queries == 2 && !dmem.lock);
    queries = 0;
    assert(commit_pages(&view, base, 8 * P, PAGE_READWRITE) == STATUS_SUCCESS);
    assert(queries == 1 && !dmem.lock);
    set_page_vprot(base, 4 * P, VPROT_READ | VPROT_WRITE);
    host_prot_record(base, 4 * P, HOST_PROT_KNOWN | PROT_NONE);
    dmem.run_capacity = 41;
    queries = 0;
    assert(commit_pages(&view, base, 12 * P, PAGE_READWRITE) == STATUS_SUCCESS);
    assert(queries == 2 && !dmem.lock);
    for (unsigned i = 0; i < 12; ++i)
        assert(*entry(i) == (i >= 4 && i < 8 ? PS5_ZERO_PINNED : PS5_ZERO_PENDING));
    assert(!__wine_ps5_can_defer_total(base, 4 * P, 3 * P));
    assert(!__wine_ps5_can_defer_total(base, 4 * P, 4 * P + 1));
    assert(!__wine_ps5_can_defer_total(base + 3 * P, 2 * P, 2 * P));
    dmem.runs = NULL;
    dmem.run_count = 0;
}

/* Exercise a 4 MiB boundary in both directions. The full native extent
 * crosses the protection cache leaf. Only the requested guest subpages
 * on either edge are allowed to acquire PS5_ZERO_RW. */
static char *edge_layout(unsigned left, unsigned pages, unsigned right, SIZE_T *bytes)
{
    char *low = base + (N / 2 - pages / 2) * P;
    char *from = low + left * SUB;
    char *first = low + !!left * P;
    char *last = first + pages * P;
    char *end = last + right * SUB;
    unsigned count = 0;
    assert(pages && pages <= 1954 && left < 4 && right < 4 && (left || right));
    assert(end <= base + N * P);
    edges = remaps = restores = fail_edge = fail_remap = 0;
    rescues = deny_rescue = reject_after_rescue = fail_again = 0;
    rescue_base = NULL;
    edge_count = !!left + !!right;
    edge_errno = ENOMEM;
    edge_at[0] = edge_at[1] = NULL;
    if (left) {
        edge_at[count] = from;
        edge_len[count++] = first - from;
    }
    if (right) {
        edge_at[count] = last;
        edge_len[count] = end - last;
    }
    host_prot_record(low, (2 + pages) * P, HOST_PROT_KNOWN | PROT_NONE);
    set_page_vprot(low, (2 + pages) * P, VPROT_READ | VPROT_WRITE);
    *bytes = end - from;
    return from;
}

static void test_edges(void)
{
    unsigned cases = 0;
    SIZE_T n;
    for (unsigned pages = 255; pages <= 257; ++pages)
        for (unsigned left = 0; left < 4; ++left)
            for (unsigned right = 0; right < 4; ++right) {
                if (!left && !right) continue;
                char *from = edge_layout(left, pages, right, &n);
                char *first = (char *)ROUND_SIZE(0, from, P - 1);
                char *last = first + pages * P;
                char *low = ROUND_ADDR(from, P - 1);
                char *high = last + !!right * P;
                int before = fallback;
                ULONG64 issued = zero_deferred;
                assert(commit_pages(&view, from, n, PAGE_READWRITE) == STATUS_SUCCESS);
                assert(zero_deferred == issued + pages * P && !zero_filled);
                assert(edges == (unsigned)!!left + !!right && !remaps && before == fallback);
                for (char *p = low; p < high; p += P) {
                    BYTE expected = p < first || p >= last
                        ? HOST_PROT_KNOWN | PROT_READ | PROT_WRITE : PS5_ZERO_PENDING;
                    assert(*entry((unsigned)((p - base) / P)) == expected);
                    for (char *q = p; q < p + P; q += SUB) {
                        BYTE want = q >= from && q < from + n ? PS5_ZERO_RW : VPROT_READ | VPROT_WRITE;
                        assert(guest[(q - base) / SUB] == want);
                    }
                }
                if (pages == 256 && left && left == right) assert(n == 4210688);
                ++cases;
            }

    char *from = edge_layout(1, 256, 1, &n);
    char *low = from - SUB, *high = low + 258 * P;
    /* A committed neighbour cannot be reconciled with a NONE cache. */
    set_page_vprot(low, SUB, PS5_ZERO_RW);
    rejected(from, n, PAGE_READWRITE);
    set_page_vprot(low, SUB, 3);
    set_page_vprot(high - SUB, SUB, PS5_ZERO_RW);
    rejected(from, n, PAGE_READWRITE);
    set_page_vprot(high - SUB, SUB, 3);
    view.size = high - base - SUB;
    rejected(from, n, PAGE_READWRITE);
    view.size = N * P;
    view.base = from;
    rejected(from, n, PAGE_READWRITE);
    view.base = base;
    closed = high - P;
    rejected(from, n, PAGE_READWRITE);
    closed = NULL;
    *entry((unsigned)((low - base) / P) + 132) = PS5_ZERO_PINNED;
    rejected(from, n, PAGE_READWRITE);
    from = edge_layout(1, 256, 1, &n);
    PwWineDmemRun owned = { (uintptr_t)high - P, P, PW_WINE_DMEM_CALLER };
    dmem.runs = &owned;
    dmem.run_count = 1;
    rejected(from, n, PAGE_READWRITE);
    dmem.runs = NULL;
    dmem.run_count = 0;
    dmem.run_capacity = 32 + 257;
    rejected(from, n, PAGE_READWRITE);
    dmem.run_capacity = 1048576;
    assert(!edges && !remaps);

    for (unsigned fail = 1; fail <= 2; ++fail)
        for (unsigned mode = 0; mode <= 2; ++mode) {
            from = edge_layout(1, 256, 1, &n);
            ULONG64 issued = zero_deferred;
            int before = fallback;
            fail_edge = fail;
            rescue_base = from;
            rescue_bytes = n;
            rescue_fresh = 2 * P;
            deny_rescue = 1;
            if (mode == 1) edge_errno = EINVAL;
            if (mode == 2) fail_remap = fail;
            NTSTATUS want = mode == 1 ? STATUS_ACCESS_DENIED : STATUS_COMMITMENT_LIMIT;
            assert(commit_pages(&view, from, n, PAGE_READWRITE) == want);
            assert(rescues == (mode == 0) && fallback == before && edges == fail && remaps == fail);
            assert(restores == (mode == 2) && issued == zero_deferred);
            for (char *q = low; q < high; q += SUB) assert(guest[(q - base) / SUB] == 3);
            assert(host_prot_matches(host_prot_pages(low, high - low), PROT_NONE));
        }
    edge_at[0] = NULL;
    rescue_base = NULL;
    deny_rescue = rescues = 0;
    fail_edge = fail_remap = 0;
    assert(cases == 45);
    puts("Fresh commit: 45 layouts incl. 4210688 bytes, shared edges, ownership and rollback passed");
}

/* Resident edge pages hold private data outside this request. The
 * fixture rejects *any* native mapping call on such a page. The first
 * and last guest slices can independently be reserved or live RW. */
static void shared_edges(void)
{
    SIZE_T n;
    PwWineDmemRun runs[2];
    unsigned layouts = 0;
    for (unsigned left = 0; left < 4; ++left)
        for (unsigned right = 0; right < 4; ++right) {
            if (!left && !right) continue;
            for (unsigned mask = 1; mask < 16; ++mask) {
                char *from = edge_layout(left, 1121, right, &n);
                char *low = ROUND_ADDR(from, P - 1);
                char *end = from + n;
                char *last = ROUND_ADDR(end, P - 1);
                char *high = last + !!right * P;
                BYTE prior[sizeof(guest)];
                unsigned active = 0;
                int before = fallback;
                ULONG64 issued = zero_deferred;
                dmem.runs = runs;
                dmem.run_count = 0;
                for (unsigned i = 0; i < edge_count; ++i) {
                    char *edge = ROUND_ADDR(edge_at[i], P - 1);
                    unsigned live = 0;
                    for (unsigned j = 0; j < 4; ++j) {
                        char *part = edge + j * SUB;
                        if (part >= from && part < end) continue;
                        if (!(mask & (1u << j))) continue;
                        set_page_vprot(part, SUB, PS5_ZERO_RW);
                        ++live;
                    }
                    if (live) {
                        runs[dmem.run_count++] = (PwWineDmemRun){(uintptr_t)edge, P, P * (int64_t)(i + 1)};
                        host_prot_record(edge, P, HOST_PROT_KNOWN | PROT_READ | PROT_WRITE);
                    } else {
                        edge_at[active] = edge_at[i];
                        edge_len[active++] = edge_len[i];
                    }
                }
                edge_count = active;
                /* Allow exactly one run per fresh page plus the native
                 * split reserve. A live edge must not be charged twice. */
                dmem.run_capacity = dmem.run_count + 32 + 1121 + active;
                memcpy(prior, guest, sizeof(prior));
                assert(commit_pages(&view, from, n, PAGE_READWRITE) == STATUS_SUCCESS);
                assert(edges == active && !remaps && !restores && !rescues && before == fallback);
                assert(zero_deferred == issued + 1121 * P);
                for (char *p = low; p < high; p += SUB) {
                    unsigned off = (unsigned)((p - base) / SUB);
                    assert(guest[off] == (p >= from && p < end ? PS5_ZERO_RW : prior[off]));
                    BYTE host = p < low + !!left * P || p >= last ?
                        HOST_PROT_KNOWN | PROT_READ | PROT_WRITE : PS5_ZERO_PENDING;
                    assert(*entry(off / 4) == host);
                }
                if (!left && right == 2) assert(n == 18374656);
                ++layouts;
            }
        }
    assert(layouts == 225);
    dmem.runs = NULL;
    dmem.run_count = 0;
    dmem.run_capacity = 1048576;
    /* Reject conflicts even when the *last* unrequested guest slice
     * alone has a different permission, guard, pending or pinned state. */
    char *from = edge_layout(0, 1121, 2, &n), *end = from + n;
    assert(n == 18374656);
    set_page_vprot(end, 2 * SUB, PS5_ZERO_RW);
    host_prot_record(end, SUB, HOST_PROT_KNOWN | PROT_READ | PROT_WRITE);
    set_page_vprot(end + SUB, SUB, VPROT_COMMITTED | VPROT_READ);
    rejected(from, n, PAGE_READWRITE);
    set_page_vprot(end + SUB, SUB, PS5_ZERO_RW | VPROT_GUARD);
    rejected(from, n, PAGE_READWRITE);
    set_page_vprot(end + SUB, SUB, PS5_ZERO_RW);
    const BYTE states[] = {0, PS5_ZERO_PENDING, PS5_ZERO_READY, PS5_ZERO_PINNED, PS5_ZERO_HOT, PS5_ZERO_SAVED,
                           HOST_PROT_KNOWN, HOST_PROT_KNOWN | PROT_READ};
    for (unsigned i = 0; i < ARRAY_SIZE(states); ++i) {
        host_prot_record(end, SUB, states[i]);
        rejected(from, n, PAGE_READWRITE);
    }
    host_prot_record(end, SUB, HOST_PROT_KNOWN | PROT_READ | PROT_WRITE);
    closed = end + SUB;
    rejected(from, n, PAGE_READWRITE);
    closed = NULL;
    assert(!edges && !remaps);
    puts("Private mixed edges passed 225 layouts, 18374656 bytes, live neighbours, cached permissions and guards");
}

static void retry_edges(void)
{
    /* A single failure can request exactly one recovery. A second
     * refusal or changed reservation cannot trigger a full-range retry. */
    for (unsigned config = 0; config < 4; ++config)
        for (unsigned trial = 0; trial < 4; ++trial) {
            SIZE_T n;
            char *from = edge_layout(config == 0 ? 0 : 1, 1121, 2, &n);
            char *low = ROUND_ADDR(from, P - 1), *end = from + n;
            char *last = end - 2 * SUB;
            char *resident = config == 2 ? low : config == 3 ? last : NULL;
            BYTE prior[sizeof(guest)];
            int before = fallback;
            ULONG64 issued = zero_deferred;
            if (resident) {
                set_page_vprot(resident == low ? low : end, SUB, PS5_ZERO_RW);
                host_prot_record(resident, P, HOST_PROT_KNOWN | PROT_READ | PROT_WRITE);
                edge_count = 1;
                if (resident == low) {
                    edge_at[0] = edge_at[1];
                    edge_len[0] = edge_len[1];
                }
            }
            if (!config) assert(n == 18374656);
            memcpy(prior, guest, sizeof(prior));
            rescue_base = from;
            rescue_bytes = n;
            rescue_fresh = edge_count * P;
            fail_edge = edge_count;
            fail_again = trial == 1 ? fail_edge * 2 : 0;
            deny_rescue = trial == 2;
            reject_after_rescue = trial == 3;
            NTSTATUS status = commit_pages(&view, from, n, PAGE_READWRITE);
            assert(status == (trial ? STATUS_COMMITMENT_LIMIT : STATUS_SUCCESS));
            assert(rescues == 1 && fallback == before && !restores);
            assert(edges == edge_count * (trial < 2 ? 2 : 1));
            assert(remaps == edge_count * (trial == 1 ? 2 : 1));
            assert(zero_deferred == issued + (trial ? 0 : 1121 * P));
            if (trial) assert(!memcmp(guest, prior, sizeof(guest)));
            if (resident) {
                assert(host_prot_matches(host_prot_pages(resident, P), PROT_READ | PROT_WRITE));
                assert(guest[((resident == low ? low : end) - base) / SUB] == PS5_ZERO_RW);
            }
            assert(*entry((unsigned)((last - P - base) / P)) ==
                   (trial ? HOST_PROT_KNOWN : PS5_ZERO_PENDING));
            reserved = 1;
        }
    rescue_base = edge_at[0] = NULL;
    fail_edge = fail_again = reject_after_rescue = deny_rescue = rescues = 0;
    puts("Private edge recovery passed one retry, repeated OOM, failed admission and changed reservation");
}

static void restored_interior(void)
{
    restored_case = 1;
    for (unsigned left = 0; left < 4; ++left)
        for (unsigned fail = 0; fail < 3; ++fail) {
            SIZE_T n;
            char *from = edge_layout(left, 1121, 2, &n);
            char *first = (char *)ROUND_SIZE(0, from, P - 1);
            char *end = from + n;
            unsigned orig = fallback;
            ULONG64 issued = zero_deferred;
            if (!left) assert(n == 18374656);
            /* The final 8 KiB lie at the very end of the view.
             * Unknown interior cache entries become reliable only
             * after a real fixed remap of the fresh pages. */
            view.size = end - base;
            host_prot_record(first + 43 * P, P, 0);
            set_page_vprot(end, SUB, PS5_ZERO_RW | VPROT_GUARD);
            inject_phase = inject_calls = inject_refusal = 0;
            inject_failures = 1;
            fail_edge = fail == 1 ? edge_count : 0;
            ps5_closing = fail == 2;
            rescue_base = from;
            rescue_bytes = n;
            rescue_fresh = edge_count * P;
            NTSTATUS rc = commit_pages(&view, from, n, PAGE_READWRITE);
            assert(rc == (fail ? STATUS_COMMITMENT_LIMIT : STATUS_SUCCESS));
            assert(inject_calls == 1 && fallback == (int)orig + 1 && rescues == 1);
            assert(edges == (fail == 2 ? 0 : edge_count));
            assert(guest[(end - base) / SUB] == (PS5_ZERO_RW | VPROT_GUARD));
            assert(zero_deferred == issued + (fail ? 0 : 1121 * P));
            for (char *q = from; q < end; q += SUB)
                assert(guest[(q - base) / SUB] == (fail ? 3 : PS5_ZERO_RW));
            for (char *q = first; q < end - 2 * SUB; q += P)
                assert(*entry((q - base) / P) == (fail ? HOST_PROT_KNOWN : PS5_ZERO_PENDING));
            view.size = N * P;
        }
    ps5_closing = restored_case = inject_failures = 0;
    rescue_base = edge_at[0] = NULL;
    fail_edge = rescues = 0;
    puts("Restored interior: 1121 fresh pages, 8 KiB final slice, rollback and shutdown passed");
}

static void fresh_vectors(void)
{
    const unsigned pages = 1954;
    const SIZE_T request = 32026624;
    const unsigned splits[] = {1, 3, 4, 5, 127, 4095, 7816, 7817, 7818};
    /* The reported 30.54 MiB RW commit contains 7819 guest pages.
     * Previous uncommitted protections may change inside either a full
     * host page or the last requested 12 KiB. Never touch its neighbour. */
    for (unsigned mode = 0; mode < 3; ++mode)
        for (unsigned k = 0; k < ARRAY_SIZE(splits); ++k) {
            SIZE_T bytes;
            char *p = edge_layout(0, pages, 3, &bytes);
            char *end = p + bytes, *last = end - 3*SUB;
            unsigned off = (p - base) / SUB;
            int ordinary = fallback;
            ULONG64 issued = zero_deferred;
            assert(bytes == request);
            set_page_vprot(p, splits[k] * SUB, k & 1 ? VPROT_READ : 0);
            if (mode == 1) {
                set_page_vprot(end, SUB, PS5_ZERO_RW);
                host_prot_record(last, P, HOST_PROT_KNOWN | PROT_READ | PROT_WRITE);
                edge_at[0] = NULL;
            }
            if (mode == 2) {
                view.size = end - base;
                set_page_vprot(end, SUB, VPROT_GUARD | PS5_ZERO_RW);
            }
            BYTE neighbour = guest[(end - base) / SUB];
            queries = 0;
            assert(commit_pages(&view, p, bytes, PAGE_READWRITE) == STATUS_SUCCESS);
            assert(fallback == ordinary && edges == (mode != 1) && !rescues && !allocations);
            assert(zero_deferred == issued + pages * P && !remaps && queries == 1);
            for (unsigned i = 0; i < pages; ++i) assert(*entry(off/4 + i) == PS5_ZERO_PENDING);
            for (unsigned i = 0; i < bytes/SUB; ++i) assert(guest[off + i] == PS5_ZERO_RW);
            assert(guest[off + bytes/SUB] == neighbour && *entry(off/4 + pages) != PS5_ZERO_PENDING);
            view.size = N * P;
        }

    /* Cross the dynamic run-array threshold and make every requested
     * guest slice on both edges carry a distinct old protection. */
    for (unsigned trial = 0; trial < 4; ++trial) {
        SIZE_T bytes;
        char *p = edge_layout(1, pages, 3, &bytes);
        unsigned off = (p - base) / SUB;
        BYTE old[4 * 1956];
        ULONG64 issued = zero_deferred;
        int ordinary = fallback;
        for (unsigned i = 0; i < bytes/SUB; ++i) guest[off+i] = i%3 == 2 ? 3 : i%3;
        memcpy(old, guest + off - 1, bytes/SUB + 2);
        if (trial == 0 || trial == 1) {
            fail_edge = trial + 1;
            edge_errno = EACCES;
            assert(commit_pages(&view,p,bytes,PAGE_READWRITE) == STATUS_ACCESS_DENIED);
            assert(edges == trial + 1 && remaps == edges && fallback == ordinary && !allocations);
            assert(!memcmp(old,guest + off - 1,bytes/SUB + 2));
            assert(issued == zero_deferred);
        } else if (trial == 2) {
            fail_edge = 2;
            rescue_base = p;
            rescue_bytes = bytes;
            rescue_fresh = 2 * P;
            assert(commit_pages(&view,p,bytes,PAGE_READWRITE) == STATUS_SUCCESS);
            assert(edges == 4 && remaps == 2 && rescues == 1 && fallback == ordinary);
            assert(zero_deferred == issued + pages * P && !allocations);
        } else {
            closed = p + 879 * P;
            rejected(p,bytes,PAGE_READWRITE);
            closed = NULL;
            guest[off+21] = VPROT_WRITECOPY;
            rejected(p,bytes,PAGE_READWRITE);
        }
    }

    /* Unknown host state is only established by a successful real
     * compensation. Repeat the refusal at the edge and verify the
     * entire old guest vector, including its final split. */
    for (unsigned fail = 0; fail < 2; ++fail) {
        SIZE_T bytes;
        char *p = edge_layout(0,pages,3,&bytes);
        char *end = p + bytes;
        int ordinary = fallback;
        ULONG64 issued = zero_deferred;
        set_page_vprot(p,bytes - SUB,VPROT_READ);
        host_prot_record(p + 27*P,P,0);
        restored_case = 1;
        inject_failures = 1;
        inject_phase = inject_calls = inject_refusal = 0;
        rescue_base = p;
        rescue_bytes = bytes;
        rescue_fresh = P;
        fail_edge = fail;
        assert(commit_pages(&view,p,bytes,PAGE_READWRITE) == (fail ? STATUS_COMMITMENT_LIMIT : STATUS_SUCCESS));
        assert(fallback == ordinary + 1 && inject_calls == 1 && edges == 1 && rescues == 1 && !allocations);
        assert(zero_deferred == issued + (fail ? 0 : pages*P));
        for (char *q=p; q<end; q+=SUB)
            assert(guest[(q-base)/SUB] == (fail ? q==end-SUB ? 3 : VPROT_READ : PS5_ZERO_RW));
    }
    restored_case = inject_failures = fail_edge = rescues = 0;
    edge_at[0] = rescue_base = NULL;
    puts("Fresh RW vectors: 32026624 bytes, 1954 deferred pages, split guest flags, both rollbacks and shared edges passed");
}

static void tiny_commits(void)
{
    unsigned first = N/2 - 1;
    char *from = base + first*P;
    edge_at[0] = NULL;
    assert(!ps5_tiny_admit(SUB) && !ps5_tiny_admit(3*SUB) &&
           !ps5_tiny_admit(3*P+SUB) && !ps5_tiny_admit(4*P));
    for (unsigned pages = 1; pages <= 3; ++pages) {
        SIZE_T bytes = pages*P;
        for (unsigned multi = 0; multi < 2; ++multi) {
            memset(guest + 4*first, 3, bytes/SUB);
            if (multi) set_page_vprot(from,SUB,VPROT_READ);
            host_prot_record(from,bytes,HOST_PROT_KNOWN);
            *entry(first-1) = PS5_ZERO_HOT;
            *entry(first+pages) = PS5_ZERO_SAVED;
            for (pressure=0; pressure<2; ++pressure) {
                assert(!ps5_tiny_admit(bytes));
                rejected(from,bytes,PAGE_READWRITE);
            }
            assert(ps5_tiny_admit(bytes));
            ps5_zero_level = 1;
            unsigned long long issued = zero_deferred;
            int before = fallback;
            queries = 0;
            assert(commit_pages(&view,from,bytes,PAGE_READWRITE) == STATUS_SUCCESS);
            assert(fallback == before && !allocations && queries == 1);
            assert(ps5_zero_level == 2 && zero_deferred == issued+bytes);
            assert(*entry(first-1)==PS5_ZERO_HOT && *entry(first+pages)==PS5_ZERO_SAVED);
            for (unsigned i=0; i<pages; ++i) assert(*entry(first+i)==PS5_ZERO_PENDING);
            for (unsigned i=0; i<bytes/SUB; ++i) assert(guest[4*first+i]==PS5_ZERO_RW);
        }
    }
    set_page_vprot(from,3*P,3);
    host_prot_record(from,3*P,HOST_PROT_KNOWN);
    rejected(from,3*P-SUB,PAGE_READWRITE);
    rejected(from+SUB,2*P,PAGE_READWRITE);
    rejected(from+SUB,SUB,PAGE_READWRITE);
    rejected(from,3*P,PAGE_NOACCESS);
    rejected(from,3*P,PAGE_WRITECOPY);
    deny=from; rejected(from,3*P,PAGE_READWRITE); deny=NULL;
    closed=from+P; rejected(from,3*P,PAGE_READWRITE); closed=NULL;
    reserved=0; rejected(from,3*P,PAGE_READWRITE); reserved=1;
    ps5_closing=1; rejected(from,3*P,PAGE_READWRITE); ps5_closing=0;
    loader=0; rejected(from,3*P,PAGE_READWRITE); loader=1;
    wow64=1; rejected(from,3*P,PAGE_READWRITE); wow64=0;
    ps5_demand_mode=0; rejected(from,3*P,PAGE_READWRITE); ps5_demand_mode=-1;
    force_exec_prot=1; rejected(from,3*P,PAGE_READWRITE); force_exec_prot=0;
    use_kernel_writewatch=1; rejected(from,3*P,PAGE_READWRITE); use_kernel_writewatch=0;
    *entry(first+2)=PS5_ZERO_PINNED;
    rejected(from,3*P,PAGE_READWRITE);
    *entry(first+2)=HOST_PROT_KNOWN;
    set_page_vprot(from+SUB,SUB,VPROT_GUARD);
    rejected(from,3*P,PAGE_READWRITE);
    set_page_vprot(from+SUB,SUB,PS5_ZERO_RW);
    rejected(from,3*P,PAGE_READWRITE);
    set_page_vprot(from+SUB,SUB,3);
    PwWineDmemRun foreign = {(uintptr_t)from+P, P, PW_WINE_DMEM_CALLER};
    dmem.runs=&foreign;
    dmem.run_count=1;
    rejected(from,3*P,PAGE_READWRITE);
    dmem.runs=NULL;
    dmem.run_count=0;
    dmem.run_capacity=34;
    rejected(from,3*P,PAGE_READWRITE);
    dmem.run_capacity=1048576;
    puts("Tiny RW commits passed 16/32/48 KiB, pressure, mixed flags, pins, shared edges, DMEM and shutdown");
}

static void commit_shortage(void)
{
    const SIZE_T bytes = 257 * P;
    /* Force the ordinary commit path through a physical refusal.
     * A preparation failure must preserve previously saved markers. */
    for (unsigned phase = 0; phase <= 2; ++phase)
        for (unsigned scenario = 0; scenario < 4; ++scenario) {
            inject_phase = phase;
            inject_failures = scenario == 1 ? 2 : 1;
            inject_calls = rescues = restores = 0;
            deny_rescue = scenario == 2;
            bad_reservation = !phase && scenario == 3;
            inject_refusal = phase && scenario == 3;
            BYTE prior = phase ? PS5_ZERO_RW : 3;
            set_page_vprot(base, bytes, prior);
            host_prot_record(base, bytes, phase ? PS5_ZERO_SAVED : HOST_PROT_KNOWN);
            NTSTATUS result = commit_pages(&view, base, bytes, PAGE_READWRITE | 0x100);
            assert(result == (!scenario ? STATUS_SUCCESS : inject_refusal ? STATUS_ACCESS_DENIED : STATUS_COMMITMENT_LIMIT));
            assert(inject_calls == (scenario < 2 ? 2u : 1u) && rescues == (scenario != 3));
            assert(restores == (phase ? 0u : scenario == 1 ? 2u : 1u));
            for (unsigned i = 0; i < bytes / SUB; ++i) assert(guest[i] == (scenario ? prior : PS5_ZERO_RW));
            if (phase) for (unsigned i = 0; i < 257; ++i) assert(*entry(i) == PS5_ZERO_SAVED);
        }
    inject_phase = inject_failures = inject_refusal = bad_reservation = deny_rescue = 0;
    puts("Private commit: verified rollback, one retry, denied recovery and preservation of prepared prefixes passed");
}

int main(void)
{
    BYTE before[N];
    SIZE_T kept = 0;
    dmem.ops.page = P;
    dmem.run_capacity = 1048576;
    dmem.regions = 1;
    dmem.region_low[0] = (uintptr_t)base;
    dmem.region_high[0] = (uintptr_t)base + N * P;
    view.base = base;
    layout();
    for (unsigned i = 0; i < N; i++)
    {
        before[i] = *entry(i);
        if (before[i] == PS5_ZERO_PENDING || before[i] == PS5_ZERO_SAVED) kept += P;
    }
    assert(commit_pages(&view, base, N * P, PAGE_READWRITE) == STATUS_SUCCESS);
    assert(!allocations && !fallback && zero_deferred == N * P / 2 && ps5_mixed_bytes == zero_deferred);
    assert(ps5_kept_bytes == kept);
    for (unsigned i = 0; i < N; i++) assert(*entry(i) == (i % 2 ? PS5_ZERO_PENDING : before[i]));
    for (unsigned i = 0; i < sizeof(guest); ++i) assert(guest[i] == PS5_ZERO_RW);
    for (unsigned i = 0; i < N; ++i)
        assert(commit_pages(&view, base + i * P, P, PAGE_READWRITE) == STATUS_SUCCESS);
    assert(commit_pages(&view, base, N * P, PAGE_READWRITE) == STATUS_SUCCESS);
    assert(!allocations && !fallback && ps5_kept_bytes == 3 * kept + N * P && zero_deferred == N * P / 2);
    for (unsigned i = 0; i < N; i++) assert(*entry(i) == (i % 2 ? PS5_ZERO_PENDING : before[i]));

    layout();
    deny = base + (N - 1) * P;
    rejected(base, N * P, PAGE_READWRITE);
    closed = deny;
    deny = NULL;
    rejected(base, N * P, PAGE_READWRITE);
    closed = NULL;
    *entry(N - 1) = HOST_PROT_KNOWN | PROT_READ;
    rejected(base, N * P, PAGE_READWRITE);
    layout();
    *entry(N - 2) = 0;
    rejected(base, N * P, PAGE_READWRITE);
    layout();
    guest[sizeof(guest) - 1] = PS5_ZERO_RW;
    rejected(base, N * P, PAGE_READWRITE);
    layout();
    set_page_vprot(base + (N - 2) * P, P, PS5_ZERO_RW | VPROT_GUARD);
    rejected(base, N * P, PAGE_READWRITE);
    layout();
    set_page_vprot(base + (N - 1) * P, P, VPROT_WRITECOPY);
    rejected(base, N * P, PAGE_READWRITE);
    layout();
    rejected(base + SUB, N * P - SUB, PAGE_READWRITE);
    rejected(base, N * P - SUB, PAGE_READWRITE);
    rejected(base, N * P, PAGE_WRITECOPY);
    rejected(base, N * P, PAGE_NOACCESS);
    view.private = 0; rejected(base, N * P, PAGE_READWRITE); view.private = 1;
    view.protect = VPROT_WRITECOPY; rejected(base, N * P, PAGE_READWRITE); view.protect = 3;
    force_exec_prot = 1; rejected(base, N * P, PAGE_READWRITE); force_exec_prot = 0;
    use_kernel_writewatch = 1; rejected(base, N * P, PAGE_READWRITE); use_kernel_writewatch = 0;
    loader = 0; rejected(base, N * P, PAGE_READWRITE); loader = 1;
    wow64 = 1; rejected(base, N * P, PAGE_READWRITE); wow64 = 0;
    reserved = 0; rejected(base, N * P, PAGE_READWRITE); reserved = 1;
    ps5_demand_mode = 0; rejected(base, N * P, PAGE_READWRITE); ps5_demand_mode = -1;
    test_edges();
    shared_edges();
    retry_edges();
    restored_interior();
    fresh_vectors();
    tiny_commits();
    commit_shortage();
    test_budget();
    assert(!allocations && !zero_filled);
    printf("Wine recommit: %lu mixed runs, %zu KiB fresh, %zu KiB previously saved or pending, intact pins and cumulative DMEM budget\n",
           N, N * P / 2048, kept / 1024);
}
