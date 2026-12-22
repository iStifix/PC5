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
       host_page_size = 16384, host_page_mask = 16383, P = host_page_size, SUB = 4096 };
/* Keep all size expressions wide, including the 3 GiB stress run. */
#ifdef PC5_RECOMMIT_STRESS
#define N 196608ul
#else
#define N 40ul
#endif
#define __PROSPERO__ 1
#define ARRAY_SIZE(a) (sizeof(a) / sizeof(*(a)))
#define ROUND_SIZE(p,n,m) (((uintptr_t)(p) + (uintptr_t)(n) + (m)) & ~(uintptr_t)(m))
#define ROUND_ADDR(p,m) ((char *)((uintptr_t)(p) & ~(uintptr_t)(m)))
#define WARN(...) ((void)0)
#define ERR(...) ((void)0)
#define anon_mmap_fixed(a,b,c,d) ((void)0)
#define kernel_writewatch_register_range(a,b,c) ((void)0)
#define mprotect_range(a,b,c,d) 0

/* Cross a protection-cache leaf at the centre. No guest data are mapped. */
static char *const base = (char *)(uintptr_t)(0x240000000ull - N / 2 * P);
struct file_view { unsigned protect; int private; };
static struct file_view view = { 3, 1 };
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
int __wine_ps5_private_pressure(SIZE_T n) { assert(n); return 2; }
static PwWineDmem dmem;
static unsigned queries;
extern int pw_wine_dmem_can_defer_total(PwWineDmem *, uintptr_t, size_t, size_t);
int __wine_ps5_can_defer_total(void *p, SIZE_T n, SIZE_T total)
{
    ++queries;
    return p != deny && pw_wine_dmem_can_defer_total(&dmem, (uintptr_t)p, n, total);
}
int __wine_ps5_can_defer(void *p, SIZE_T n) { return __wine_ps5_can_defer_total(p, n, n); }
static int __wine_ps5_closed_range(void *p, SIZE_T n, int op) { assert(n && op == 3); return p == closed; }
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
static NTSTATUS set_protection(struct file_view *v, void *p, SIZE_T n, ULONG prot)
{
    assert(v == &view && p && n && prot);
    ++fallback;
    return FALLBACK;
}
static void *acquire(SIZE_T n) { ++allocations; return malloc(n); }
static void release(void *p) { assert(allocations > 0); --allocations; free(p); }
#define malloc acquire
#define free release
#include "recommit.inc"
#undef malloc
#undef free

static BYTE *entry(unsigned i) { return host_prot_entry((UINT_PTR)base / P + i, 0); }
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

int main(void)
{
    BYTE before[N];
    SIZE_T kept = 0;
    dmem.ops.page = P;
    dmem.run_capacity = 1048576;
    dmem.regions = 1;
    dmem.region_low[0] = (uintptr_t)base;
    dmem.region_high[0] = (uintptr_t)base + N * P;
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
    test_budget();
    assert(!allocations && !zero_filled);
    printf("Wine recommit: %lu mixed runs, %zu KiB fresh, %zu KiB previously saved or pending, intact pins and cumulative DMEM budget\n",
           N, N * P / 2048, kept / 1024);
}
