/* SPDX-License-Identifier: GPL-3.0-or-later
 * Build as test_wine_zero_commit.c, linking the matching DMEM owner.
 * One memfd stands in for the physical pool. A store immediately before
 * revocation checks that the snapshot comes from the surviving alias. */
#define _GNU_SOURCE
#include <assert.h>
#define __real_open open
#define __real_close close
#define __real_unlink unlink
#define PC5_TEST_FLEX 1
#define PC5_TEST_SPANS 1
#include "pw_wine_dmem_ps5.c"

enum { BANK_PAGES = 64, PAGES = BANK_PAGES + 8, RAW_BYTES = (PAGES + 1) * PAGE };
enum { OK = 0, ALIAS_FAIL, RESERVE_FAIL, UNMAP_FAIL, RELEASE_FAIL, TARGET_FAIL };
static unsigned char occupied[PAGES], snapshot[PAGE], *base, *alias;
static int physical, fault, pages, late_store, discard, allocation_error;
static unsigned closed_maps, probes, allocation_calls;
static size_t flex_available;
static int flex_query_error;
static unsigned map_calls, revoke_calls, detach_calls, return_calls;
static size_t alias_bytes;
static int deny_alias_unmap;

int sceKernelAvailableFlexibleMemorySize(size_t *bytes)
{
    assert(dmem.lock);
    *bytes = flex_available;
    return flex_query_error;
}

int sceKernelReserveVirtualRange(void **p, size_t bytes, int flags, size_t alignment)
{
    assert(dmem.lock && alignment == PAGE && (flags & KERNEL_FIXED));
    if (flags == KERNEL_FIXED) {
        assert((alias && bytes == alias_bytes) || (discard && bytes == PAGE));
        ++revoke_calls;
        if (fault == RESERVE_FAIL) return -1;
        if (late_store == 2) memcpy(*p, snapshot, PAGE);
        else if (late_store)
            for (size_t i = PAGE; i <= bytes; i += PAGE) ((unsigned char *)*p)[i - 1] = 0xa7;
    }
    return mmap(*p, bytes, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) != *p;
}

int sceKernelAllocateMainDirectMemory(size_t bytes, size_t alignment, int type, int64_t *offset)
{
    assert((dmem.lock || bytes == PC5_RAM_BYTES) && alignment == PAGE && type == MEMORY_TYPE && !alias);
    ++allocation_calls;
    if (allocation_error) return allocation_error;
    unsigned n = bytes / PAGE;
    for (unsigned i = 0, run = 0; i < PAGES; ++i) {
        run = occupied[i] ? 0 : run + 1;
        if (run < n) continue;
        memset(occupied + i + 1 - n, 1, n);
        *offset = (i + 1 - n) * PAGE;
        pages += n;
        return 0;
    }
    return -1;
}

int sceKernelMapDirectMemory(void **p, size_t bytes, int prot, int flags, int64_t offset, size_t alignment)
{
    if (!dmem.lock && bytes == PC5_RAM_BYTES) {
        assert(!flags && occupied[offset / PAGE] && !alias);
        if (fault == ALIAS_FAIL) return -1;
        void *at = NULL;
        assert(!posix_memalign(&at, PAGE, bytes));
        *p = at;
        return 0;
    }
    assert(dmem.lock && alignment == PAGE && occupied[offset / PAGE]);
    assert(!alias || (flags == KERNEL_FIXED && alias == *p && !prot));
    assert(prot == CPU_READ_WRITE || (flags == KERNEL_FIXED && !prot));
    if (!flags && fault == ALIAS_FAIL) return -1;
    if (flags && fault == TARGET_FAIL) return -1;
    if (!prot) {
        if (alias) ++probes;
        else ++closed_maps;
    }
    *p = mmap(*p, bytes, prot, MAP_SHARED | (flags ? MAP_FIXED : 0), physical, offset);
    assert(*p != MAP_FAILED);
    if (!flags) {
        alias = *p;
        alias_bytes = bytes;
        ++map_calls;
    }
    return 0;
}

int sceKernelMprotect(const void *p, size_t bytes, int prot) { return mprotect((void *)p, bytes, prot); }
int sceKernelMunmap(void *p, size_t bytes)
{
    if (!dmem.lock && bytes == PC5_RAM_BYTES) {
        free(p);
        return 0;
    }
    assert(dmem.lock);
    if (p == alias) {
        assert(bytes == alias_bytes);
        if (fault == UNMAP_FAIL || deny_alias_unmap) return -1;
        ++detach_calls;
        alias = NULL;
    }
    return munmap(p, bytes);
}
int sceKernelReleaseDirectMemory(int64_t offset, size_t bytes)
{
    assert((dmem.lock || bytes == PC5_RAM_BYTES) && !alias);
    if (fault == RELEASE_FAIL) return -1;
    ++return_calls;
    for (size_t i = 0; i < bytes; i += PAGE) {
        assert(occupied[(offset + i) / PAGE]);
        occupied[(offset + i) / PAGE] = 0;
        --pages;
    }
    return 0;
}
size_t sceKernelGetDirectMemorySize(void) { return PAGES * PAGE; }
int sceKernelAvailableDirectMemorySize(int64_t start, int64_t end, size_t alignment, int64_t *at, size_t *bytes)
{
    (void)start; (void)end; (void)alignment; (void)at; (void)bytes;
    return -1;
}

static void cycle(unsigned index, int cleanup_error)
{
    unsigned char *page = base + index * PAGE;
    fault = cleanup_error;
    late_store = 1;
    errno = EDOM;
    assert(!__wine_ps5_spill_commit(page, snapshot));
    assert(errno == EDOM && snapshot[PAGE-1] == 0xa7);
    for (unsigned i = 0; i < PAGE-1; ++i) assert(snapshot[i] == index + 1);
    assert(dmem.stats.backed_bytes == 4 * PAGE);
    assert(!pw_wine_dmem_backed(&dmem, (uintptr_t)page, PAGE));
    assert(dmem.run_count == (index && index < 4 ? 2u : 1u));
    for (unsigned i = 0; i < 5; ++i)
        if (i != index) assert(base[i * PAGE] == i + 1);
    if (cleanup_error) {
        assert(pages == 5 && zero_pending.bytes == PAGE);
        assert(__wine_ps5_restore_commit(page, snapshot, PAGE) == -1);
        assert(snapshot[PAGE-1] == 0xa7 && pages == 5);
    } else assert(pages == 4);
    late_store = 0;
    fault = TARGET_FAIL;
    assert(__wine_ps5_restore_commit(page, snapshot, PAGE) == -1);
    assert(snapshot[PAGE-1] == 0xa7 && pages == 4);
    fault = OK;
    assert(!__wine_ps5_restore_commit(page, snapshot, PAGE));
    assert(!memcmp(page, snapshot, PAGE) && pages == 5);
    assert(dmem.run_count == 1 && dmem.stats.backed_bytes == 5 * PAGE);
}

static int reject_gap(uintptr_t address, size_t bytes, unsigned protection)
{
    assert(dmem.lock && address == (uintptr_t)base && bytes == PAGE && protection == CPU_READ_WRITE);
    return -1;
}

static void test_flex_gates(void)
{
    const size_t minimum = (96u << 20) + PAGE;
    assert(!fault_bank.count && !pages && !dmem.run_count);
    allocation_error = (int)0x8002000c;
    flex_available = minimum;
    assert(!dmem.map_gap && __wine_ps5_zero_commit(base, PAGE) == -ENOMEM);
    dmem.map_gap = reject_gap;
    assert(__wine_ps5_zero_commit(base, PAGE) == -ENOMEM);
    dmem.map_gap = map_flexible_gap;
    flex_query_error = -1;
    assert(__wine_ps5_zero_commit(base, PAGE) == -ENOMEM);
    flex_query_error = 0;
    flex_available = minimum - 1;
    assert(__wine_ps5_zero_commit(base, PAGE) == -ENOMEM);
    flex_available = minimum;
    assert(__wine_ps5_zero_commit(base, 2 * PAGE) == -1);
    assert(__wine_ps5_closed_restore(base, snapshot) == -1);
    assert(__wine_ps5_restore_commit(base, snapshot, PAGE) == -ENOMEM);
    allocation_error = (int)0x8002000d;
    assert(__wine_ps5_zero_commit(base, PAGE) == -1);
    assert(!dmem.run_count && !dmem.stats.backed_bytes && !pages && !alias && !zero_pending.bytes);
    allocation_error = 0;
    flex_available = 0;
}

static void test_flex_burst(void)
{
    enum { COUNT = BANK_PAGES + 3, MID = COUNT / 2 };
    unsigned char *first = base + PAGE, *last = first + COUNT * PAGE;
    assert(fault_bank.count == BANK_PAGES && pages == BANK_PAGES && !dmem.run_count);
    dmem.map_gap = map_flexible_gap;
    /* Consecutive zero pages between two independent direct allocations. */
    assert(!__wine_ps5_zero_commit(base, PAGE) && !__wine_ps5_zero_commit(last, PAGE));
    memset(base, 0xca, PAGE);
    memset(last, 0xfe, PAGE);
    flex_available = (96u << 20) + COUNT * PAGE;
    PwWineDmemStats before = dmem.stats;
    for (unsigned i = 0; i < COUNT; ++i) {
        unsigned char *p = first + i * PAGE;
        allocation_error = (int)((i & 1) ? 0x8002000cu : 0x80020023u);
        errno = EDOM;
        assert(__wine_ps5_zero_commit(p, PAGE) == 1 && errno == EDOM);
        for (unsigned j = 0; j < PAGE; ++j) assert(!p[j]);
        memset(p, i + 1, PAGE);
        flex_available -= PAGE;
    }
    assert(fault_bank.count == BANK_PAGES && pages == BANK_PAGES + 2);
    assert(dmem.stats.allocations == before.allocations && dmem.stats.releases == before.releases);
    assert(dmem.stats.failures == before.failures && dmem.stats.maps == before.maps + COUNT);
    assert(dmem.stats.backed_bytes == 2 * PAGE && dmem.run_count == 3);
    assert(dmem.runs[1].offset == PW_WINE_DMEM_CALLER && dmem.runs[1].bytes == COUNT * PAGE);
    assert(!pw_wine_dmem_backed(&dmem, (uintptr_t)first, COUNT * PAGE));
    assert(!__wine_ps5_can_defer(first, COUNT * PAGE));
    flex_available += PAGE;
    assert(__wine_ps5_zero_commit(first, PAGE) == -1);
    assert(__wine_ps5_spill_commit(first, snapshot) == -1);
    assert(__wine_ps5_discard_private(first) == -1);
    assert(!pw_wine_dmem_protect(&dmem, (uintptr_t)first, COUNT * PAGE, PROT_READ));
    assert(!pw_wine_dmem_protect(&dmem, (uintptr_t)first, COUNT * PAGE, CPU_READ_WRITE));
    unsigned char *mid = first + MID * PAGE;
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)mid, PAGE, 0) && dmem.run_count == 4);
    assert(__wine_ps5_zero_commit(mid, PAGE) == 1 && dmem.run_count == 3);
    for (unsigned i = 0; i < COUNT; ++i)
        for (unsigned j = 0; j < PAGE; ++j)
            assert(first[i * PAGE + j] == (i == MID ? 0 : i + 1));
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)first, COUNT * PAGE, 0));
    assert(dmem.stats.releases == before.releases && dmem.run_count == 2);
    for (unsigned j = 0; j < PAGE; ++j) assert(base[j] == 0xca && last[j] == 0xfe);
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)base, PAGES * PAGE, 0));
    assert(!dmem.run_count && !dmem.stats.backed_bytes && pages == BANK_PAGES);
    assert(fault_bank.count == BANK_PAGES && !alias && !zero_pending.bytes);
    allocation_error = 0;
    flex_available = 0;
    puts("Wine first touch: 67 flexible pages, direct boundaries, partial release and intact reserve passed");
}

static void test_offset_exchange(void)
{
    assert(!fault_bank.count && !pages && !dmem.run_count && !pc5_store_active());
    assert(!__wine_ps5_zero_commit(base, PAGE));
    unsigned char *old = base, *next = base + PAGE;
    memset(old, 0x6a, PAGE);
    allocation_error = (int)0x80020023;
    assert(__wine_ps5_zero_commit(next, PAGE) == -ENOMEM);
    const unsigned before = allocation_calls;
    for (unsigned pass = 0; pass < 1025; ++pass) {
        __wine_ps5_fault_recycle(1);
        assert(!__wine_ps5_save_rw(old));
        __wine_ps5_fault_recycle(0);
        assert(!alias && !zero_pending.bytes && !dmem.run_count);
        assert(pages == 1 && fault_bank.count == 1 && fault_bank.credit == 1);
        if (!pass) {
            assert(!__wine_ps5_zero_commit(next, PAGE));
            for (int i = 0; i < PAGE; ++i) assert(!next[i]);
            memset(next, 0x53, PAGE);
        } else {
            assert(!__wine_ps5_load_rw(next));
            for (int i = 0; i < PAGE; ++i) assert(next[i] == (next == base ? 0x6a : 0x53));
        }
        assert(pc5_store_active() == 1 && pages == 1 && dmem.stats.backed_bytes == PAGE);
        assert(!fault_bank.count && !fault_bank.credit && allocation_calls == before);
        unsigned char *tmp = next;
        next = old;
        old = tmp;
    }
    assert(!__wine_ps5_drop_rw(next));
    allocation_error = 0;
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)base, 2 * PAGE, 0));
    assert(!pc5_store_active() && !dmem.run_count && !pages && !alias);
    puts("1025 page exchanges with a single physical page and no new kernel allocations passed");
}

/* Simulate sixteen single-page demand faults while the GPU owner has
 * dropped virtual_mutex for a real 32-page write. The kernel allocator
 * must never run on this path, even with an empty ordinary reserve. */
enum { GPU_CREDIT = 16, GPU_BATCH = 2 * GPU_CREDIT };
static unsigned gpu_callbacks;

static void gpu_credit_unlock(void)
{
    const unsigned calls = allocation_calls, draws = fault_bank.used_zero;
    assert(!gpu_callbacks && !dmem.lock && !fault_recycling && !pc5_batch.active);
    assert(pc5_batch.mask == UINT32_MAX && pc5_batch.writing == UINT32_MAX);
    assert(fault_bank.count == GPU_CREDIT && fault_bank.credit == GPU_CREDIT);
    assert(pages == GPU_CREDIT && !dmem.stats.backed_bytes);
    allocation_error = (int)0x8002000d;
    for (unsigned i = 0; i < GPU_CREDIT; ++i) {
        unsigned char *dst = base + (GPU_BATCH + i) * PAGE;
        const unsigned left = GPU_CREDIT - i - 1;
        assert(fault_bank.offsets[left] == (int64_t)left * PAGE);
        assert(!__wine_ps5_zero_commit(dst, PAGE));
        assert(allocation_calls == calls && fault_bank.used_zero == draws + i + 1);
        assert(fault_bank.count == left && fault_bank.credit == left);
        assert(pages == GPU_CREDIT && dmem.stats.backed_bytes == (i + 1) * PAGE);
        for (unsigned j = 0; j < PAGE; ++j) assert(!dst[j]);
        memset(dst, 0x80 + i, PAGE);
        assert(pread(physical, snapshot, PAGE, (off_t)left * PAGE) == PAGE);
        assert(!memcmp(snapshot, dst, PAGE));
    }
    allocation_error = 0;
    ++gpu_callbacks;
}

static void gpu_credit_lock(void)
{
    assert(gpu_callbacks == 1 && !dmem.lock && !fault_bank.count && !fault_bank.credit);
    assert(pc5_batch.writing == UINT32_MAX && pc5_batch.mask == UINT32_MAX);
    assert(!alias && !zero_pending.bytes && pages == GPU_CREDIT);
    ++gpu_callbacks;
}

static void test_gpu_credit(void)
{
    assert(!pages && !dmem.run_count && !pc5_store_active() && pc5_swap_fd == -1);
    assert(!fault_bank.count && !fault_bank.credit && !allocation_error);
    pc5_swap_fd = memfd_create("pc5-gpu-credit", 0);
    assert(pc5_swap_fd >= 0);
    for (unsigned i = 0; i < GPU_BATCH; ++i) {
        unsigned char *p = base + i * PAGE;
        assert(!__wine_ps5_zero_commit(p, PAGE));
        for (unsigned j = 0; j < PAGE; ++j) p[j] = (unsigned char)(j * 31 + 17 + i);
    }
    const unsigned calls = allocation_calls;
    const uint64_t releases = dmem.stats.releases, writes = private_write_calls;
    __wine_ps5_batch_begin();
    __wine_ps5_fault_recycle(1);
    for (unsigned i = 0; i < GPU_CREDIT; ++i) assert(!__wine_ps5_save_rw(base + i * PAGE));
    assert(fault_bank.credit == GPU_CREDIT && pages == GPU_BATCH && dmem.stats.releases == releases);
    __wine_ps5_fault_recycle(0);
    for (unsigned i = GPU_CREDIT; i < GPU_BATCH; ++i) assert(!__wine_ps5_save_rw(base + i * PAGE));
    assert(dmem.stats.releases == releases + GPU_CREDIT && private_write_calls == writes);
    assert(pc5_batch.active && pc5_batch.mask == UINT32_MAX && !pc5_store.pending);
    assert(!__wine_ps5_batch_gpu(gpu_credit_unlock, gpu_credit_lock));
    assert(gpu_callbacks == 2 && private_write_calls == writes + 1 && allocation_calls == calls);
    assert(!pc5_batch.writing && !pc5_batch.mask && !pc5_batch.failed);
    for (unsigned i = 0; i < GPU_BATCH; ++i) {
        unsigned char *p = base + i * PAGE;
        assert(!__wine_ps5_load_rw(p));
        for (unsigned j = 0; j < PAGE; ++j) assert(p[j] == (unsigned char)(j * 31 + 17 + i));
    }
    for (unsigned i = 0; i < GPU_CREDIT; ++i)
        for (unsigned j = 0; j < PAGE; ++j) assert(base[(GPU_BATCH + i) * PAGE + j] == 0x80 + i);
    assert(!pc5_store_active() && pc5_swap_fd == -1 && pages == GPU_BATCH + GPU_CREDIT);
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)base, (GPU_BATCH + GPU_CREDIT) * PAGE, 0));
    assert(!pages && !dmem.run_count && !dmem.stats.backed_bytes && !alias && !zero_pending.bytes);
    puts("GPU writeback: 16 recycled faults, 16 pages released, one write and 32 intact restores");
}

static void test_fault_bank(void)
{
    const int again = (int)0x80020023, no_memory = (int)0x8002000c;
    unsigned char *last = base + BANK_PAGES * PAGE;
    /* Physical offsets can contain data from a previous owner, including offset zero. */
    memset(snapshot, 0xa5, PAGE);
    for (int i = 0; i < PAGES; ++i)
        assert(pwrite(physical, snapshot, PAGE, i * PAGE) == PAGE);
    for (int i = 8; i <= BANK_PAGES; i += 8) {
        __wine_ps5_fault_refill();
        assert((int)fault_bank.count == i && pages == i && !dmem.stats.backed_bytes);
    }
    __wine_ps5_fault_refill();
    test_flex_burst();
    assert(!__wine_ps5_zero_commit(last, PAGE));
    assert(fault_bank.count == BANK_PAGES && pages == BANK_PAGES + 1);
    /* A full CPU reserve must not prevent a GPU writer from retaining
     * an additional donor offset. Do not grow the refill target. */
    pc5_swap_fd = memfd_create("pc5-full-bank", 0);
    assert(pc5_swap_fd >= 0);
    memset(last, 0xd7, PAGE);
    const unsigned calls_before = allocation_calls, draws_before = __wine_ps5_fault_draws();
    __wine_ps5_fault_recycle(1);
    assert(!__wine_ps5_save_rw(last));
    __wine_ps5_fault_recycle(0);
    assert(__wine_ps5_fault_credits() == 1 && fault_bank.count == BANK_PAGES + 1);
    __wine_ps5_fault_refill();
    assert(!__wine_ps5_load_rw(last) && !__wine_ps5_fault_credits());
    assert(fault_bank.count == BANK_PAGES && allocation_calls == calls_before);
    assert(__wine_ps5_fault_draws() == draws_before + 1);
    for (int j = 0; j < PAGE; ++j) assert(last[j] == 0xd7);
    assert(pc5_swap_fd == -1 && !pc5_store_active());
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)last, PAGE, 0));

    /* Neither an unrelated failure, a speculative cluster nor a closed
     * mapping may take the last resort for a single RW page. */
    allocation_error = (int)0x8002000d;
    assert(__wine_ps5_zero_commit(base, PAGE) == -1);
    allocation_error = no_memory;
    assert(__wine_ps5_zero_commit(base, 4 * PAGE) == -1);
    assert(__wine_ps5_closed_restore(base, snapshot) == -1);
    assert(fault_bank.count == BANK_PAGES && pages == BANK_PAGES && !dmem.run_count);

    for (int i = 0; i < BANK_PAGES; ++i) {
        unsigned char *p = base + i * PAGE;
        allocation_error = (i & 1) ? again : no_memory;
        assert(!__wine_ps5_zero_commit(p, PAGE));
        assert((int)fault_bank.count == BANK_PAGES - i - 1 && pages == BANK_PAGES);
        for (int j = 0; j < PAGE; ++j) assert(!p[j]);
        memset(p, i + 1, PAGE);
    }
    assert(__wine_ps5_zero_commit(last, PAGE) == -ENOMEM);
    assert(!pw_wine_dmem_backed(&dmem, (uintptr_t)last, PAGE));
    __wine_ps5_fault_refill();
    assert(!fault_bank.count && pages == BANK_PAGES && dmem.stats.backed_bytes == BANK_PAGES * PAGE);

    /* Both exhaustion and a failed fixed map must retain the only copy
     * of the saved page. Retry from the replenished bank. */
    char tmp[] = "/tmp/pc5-bank-XXXXXX";
    pc5_swap_fd = mkstemp(tmp);
    assert(pc5_swap_fd >= 0 && !unlink(tmp));
    for (int j = 0; j < PAGE; ++j) snapshot[j] = (unsigned char)(j * 31 + 17);
    memcpy(base, snapshot, PAGE);
    assert(!__wine_ps5_save_rw(base));
    assert(__wine_ps5_load_rw(base) == -ENOMEM && pc5_store_active() == 1);
    allocation_error = 0;
    __wine_ps5_fault_refill();
    assert(fault_bank.count == 8 && pages == BANK_PAGES - 1 + 8);
    allocation_error = no_memory;
    fault = TARGET_FAIL;
    assert(__wine_ps5_load_rw(base) == -1 && pc5_store_active() == 1);
    assert(!alias && !zero_pending.bytes && !pw_wine_dmem_backed(&dmem, (uintptr_t)base, PAGE));
    assert(pages == BANK_PAGES - 1 + (int)fault_bank.count);
    fault = OK;
    allocation_error = again;
    assert(!__wine_ps5_load_rw(base) && !pc5_store_active() && pc5_swap_fd == -1);
    assert(!memcmp(base, snapshot, PAGE));
    assert(!__wine_ps5_zero_commit(last, PAGE));
    allocation_error = 0;
    unsigned held = fault_bank.count;
    assert(held && !dmem.lock);
    dmem.lock = 1;
    __wine_ps5_fault_drain();
    assert(fault_bank.closing && fault_bank.count == held);
    dmem.lock = 0;
    fault = RELEASE_FAIL;
    __wine_ps5_fault_drain();
    assert(fault_bank.count == held);
    fault = OK;
    __wine_ps5_fault_drain();
    __wine_ps5_fault_drain();
    __wine_ps5_fault_refill();
    assert(!fault_bank.count && pages == BANK_PAGES + 1);
    assert(dmem.stats.backed_bytes == (BANK_PAGES + 1) * PAGE);
    assert(!memcmp(base, snapshot, PAGE));
    for (int i = 1; i <= BANK_PAGES; ++i)
        for (int j = 0; j < PAGE; ++j)
            assert(base[i * PAGE + j] == (i == BANK_PAGES ? 0 : i + 1));
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)base, PAGES * PAGE, 0));
    assert(!pages && !alias && !dmem.run_count && !dmem.stats.backed_bytes);
}

/* The fixture maps one shared physical object twice. Writes issued
 * immediately before the fixed reservation must survive on every page. */
static void test_spill_spans(void)
{
    enum { N = 16 };
    static unsigned char packed[N * PAGE + 2];
    unsigned char *buffer = packed + 1;
    assert(!__wine_ps5_zero_commit(base, N * PAGE));
    assert(!__wine_ps5_zero_commit(base + N * PAGE, 2 * PAGE));
    assert(dmem.run_count == 1 && pages == N + 2);
    for (unsigned i = 0; i < N + 2; ++i) memset(base + i * PAGE, i + 1, PAGE);
    unsigned old = map_calls;
    assert(__wine_ps5_spill_span(NULL, buffer, 2));
    assert(__wine_ps5_spill_span(base, NULL, 2));
    assert(__wine_ps5_spill_span(base, buffer, 1));
    assert(__wine_ps5_spill_span(base, buffer, 17));
    assert(__wine_ps5_spill_span(base + 1, buffer, 2));
    assert(__wine_ps5_spill_span(base, (void *)(UINTPTR_MAX - PAGE), 2));
    assert(__wine_ps5_spill_span(base, base + 2 * PAGE - 1, 2));
    assert(__wine_ps5_spill_span(base + 17 * PAGE, buffer, 2));
    fault_recycling = 1;
    assert(__wine_ps5_spill_span(base, buffer, 2));
    fault_recycling = 0;
    dmem.run_capacity = N + 1; /* two surviving sides plus N restorations */
    assert(__wine_ps5_spill_span(base + PAGE, buffer, N));
    dmem.run_capacity = RUNS;
    assert(old == map_calls && pages == N + 2);
    for (fault = ALIAS_FAIL; fault <= RESERVE_FAIL; ++fault) {
        assert(__wine_ps5_spill_span(base, buffer, N));
        assert(!alias && !zero_pending.bytes && dmem.run_count == 1 && pages == N + 2);
        for (unsigned i = 0; i < N + 2; ++i) assert(base[i * PAGE] == i + 1);
    }
    for (unsigned n = 2; n <= N; ++n) {
        unsigned first = n == 2 ? 0 : n == 3 ? N + 2 - n : 1;
        unsigned char *start = base + first * PAGE;
        packed[0] = packed[1 + n * PAGE] = 0x73;
        map_calls = revoke_calls = detach_calls = return_calls = 0;
        late_store = 1;
        fault = n == 4 ? UNMAP_FAIL : n == 5 ? RELEASE_FAIL : OK;
        errno = EDOM;
        assert(!__wine_ps5_spill_span(start, buffer, n) && errno == EDOM);
        assert(map_calls == 1 && revoke_calls == 1 && !dmem.lock);
        assert(dmem.stats.backed_bytes == (N + 2 - n) * PAGE);
        assert(!pw_wine_dmem_backed(&dmem, (uintptr_t)start, n * PAGE));
        assert(packed[0] == 0x73 && packed[1 + n * PAGE] == 0x73);
        for (unsigned i = 0; i < n; ++i) {
            for (size_t j = 0; j < PAGE - 1; ++j)
                assert(buffer[i * PAGE + j] == first + i + 1);
            assert(buffer[(i + 1) * PAGE - 1] == 0xa7);
        }
        if (fault) {
            assert(zero_pending.bytes == n * PAGE && !return_calls && pages == N + 2);
            assert(__wine_ps5_restore_commit(start, buffer, n * PAGE));
            assert(zero_pending.bytes == n * PAGE && pages == N + 2);
        } else {
            assert(detach_calls == 1 && return_calls == 1 && !alias && !zero_pending.bytes);
            assert(pages == (int)(N + 2 - n));
        }
        fault = OK;
        late_store = 0;
        assert(!__wine_ps5_restore_commit(start, buffer, n * PAGE));
        assert(!memcmp(start, buffer, n * PAGE));
        assert(dmem.run_count == 1 && pages == N + 2);
    }
    /* Failure before revocation followed by a partial decommit. Keep
     * dropped offsets out of the pool until the alias really detaches. */
    fault = RESERVE_FAIL;
    deny_alias_unmap = 1;
    assert(__wine_ps5_spill_span(base, buffer, N) && spill_pending.bytes == N * PAGE);
    assert(__wine_ps5_spill_commit(base, snapshot) && pages == N + 2);
    fault = OK;
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)base + 4 * PAGE, 2 * PAGE, 0));
    assert(pages == N + 2 && spill_pending.dropped == 0x30);
    deny_alias_unmap = 0;
    fault = RELEASE_FAIL;
    assert(__wine_ps5_spill_commit(base, snapshot));
    assert(!alias && spill_pending.dropped == 0x30 && pages == N + 2);
    fault = OK;
    assert(!__wine_ps5_spill_commit(base, snapshot));
    assert(!spill_pending.bytes && !spill_pending.dropped && pages == N - 1);
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)base, (N + 2) * PAGE, 0));
    assert(!pages && !alias && !dmem.run_count);
    /* Adjacent VA from two physically non-adjacent runs, then CALLER. */
    assert(!__wine_ps5_zero_commit(base, PAGE));
    assert(!__wine_ps5_zero_commit(base + 2 * PAGE, PAGE));
    assert(!__wine_ps5_zero_commit(base + PAGE, PAGE));
    assert(!pw_wine_dmem_adopt(&dmem, (uintptr_t)base + 3 * PAGE, 2 * PAGE));
    old = map_calls;
    assert(__wine_ps5_spill_span(base, buffer, 2));
    assert(__wine_ps5_spill_span(base + 3 * PAGE, buffer, 2));
    assert(old == map_calls && pages == 3);
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)base, 5 * PAGE, 0));
    assert(!pages && !alias && !dmem.run_count && !dmem.stats.backed_bytes);
    puts("Wine span spill: 2..16 pages, four native operations, late stores, split and deferred cleanup passed");
}


static void test_resident_compression(void)
{
    const unsigned n = 40;
    const unsigned bank = PC5_RAM_BYTES / PAGE;
    const unsigned before = pc5_store.disk.high;
    assert(!pages && !pc5_store_active() && pc5_swap_fd < 0);
    for (unsigned k = 0; k < n; ++k) assert(!__wine_ps5_zero_commit(base + k * PAGE, PAGE));
    for (unsigned i = 0; i < n; ++i) memset(base + i * PAGE, 1 + i, PAGE);
    assert(__wine_ps5_ram_compress(base) < 0);
    fault = ALIAS_FAIL;
    assert(!__wine_ps5_ram_window(1, 2) && pages == (int)n && !pc5_ram.count);
    fault = OK;
    assert(__wine_ps5_ram_window(300000000, 2) && pc5_ram.count == 1);
    for (unsigned i = 0; i < n; ++i) {
        late_store = i & 1;
        assert(__wine_ps5_ram_compress(base + i * PAGE) == 1);
        assert(!alias && !pc5_store.pending && !pc5_store.disk.used && pc5_swap_fd < 0);
        assert(pc5_ram.pages == i + 1 && pc5_ram.cells == i + 1);
    }
    assert(pc5_ram.changed == n / 2 && pc5_ram.count == 1 && pages == (int)bank);
    assert(pc5_store.disk.high == before && !private_writes && !private_reads);
    assert(!dmem.stats.backed_bytes && !dmem.run_count);
    late_store = 0;
    fault = TARGET_FAIL;
    assert(__wine_ps5_load_rw(base) && pc5_ram.pages == n && pc5_store.active == n);
    fault = OK;
    for (unsigned i = 0; i < n; ++i) {
        unsigned char *p = base + PAGE * i;
        assert(!__wine_ps5_load_rw(p));
        assert(p[PAGE - 1] == (i & 1 ? 0xa7 : i + 1));
        for (unsigned j = 0; j < PAGE - 1; ++j) assert(p[j] == i + 1);
    }
    assert(!pc5_ram.pages && !pc5_ram.cells && !pc5_store_active());
    unsigned old = revoke_calls;
    uint32_t x = 2026;
    for (unsigned j = 0; j < PAGE; ++j) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        snapshot[j] = (unsigned char)x;
    }
    memcpy(base, snapshot, PAGE);
    assert(!__wine_ps5_ram_compress(base) && old == revoke_calls && !memcmp(base, snapshot, PAGE));
    assert(!pc5_store_active() && !pc5_store.pending && pc5_store.disk.high == before);
    /* In a fragmented pool, filling a bank must not need another PA. */
    unsigned allocations_before = allocation_calls;
    assert(__wine_ps5_ram_window(330000000, 1));
    assert(allocation_calls == allocations_before);
    memset(base, 0x7a, PAGE);
    late_store = 2;
    assert(__wine_ps5_ram_compress(base) == 1 && pc5_ram.raw == 1 && pc5_ram.cells == 64);
    assert(!pc5_store.disk.used && private_writes == 0 && pc5_swap_fd < 0);
    late_store = 0;
    allocation_error = (int)0x8002000c;
    assert(__wine_ps5_load_rw(base) == -ENOMEM && pc5_ram.raw == 1);
    allocation_error = 0;
    assert(!__wine_ps5_load_rw(base) && !pc5_ram.raw && !memcmp(base, snapshot, PAGE));
    memset(base, 0, PAGE);
    fault = RESERVE_FAIL;
    assert(!__wine_ps5_ram_compress(base) && !pc5_store_active() && !alias);
    fault = OK;
    assert(__wine_ps5_ram_compress(base) == 1 && pc5_live_zeros == 1 && !pc5_ram.pages);
    assert(!__wine_ps5_load_rw(base) && !pc5_live_zeros && !pc5_ram.pages);
    assert(!private_writes && !private_reads && pc5_swap_fd == -1 && !pc5_store.disk.used);
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)base, n * PAGE, 0));
    fault = RELEASE_FAIL;
    assert(!__wine_ps5_ram_window(600000000, 0) && pc5_ram_retired.pending && !pc5_ram.count);
    fault = OK;
    assert(!__wine_ps5_ram_window(900000000, 0) && !pc5_ram_retired.pending && !pages);
    assert(!__wine_ps5_ram_window(910000000, 1) && !pc5_ram.count);
    assert(__wine_ps5_ram_window(2000000000, 2));
    assert(!__wine_ps5_zero_commit(base, 8 * PAGE));
    for (unsigned j = 0; j < 8; ++j) memset(base + PAGE * j, 0xa0 + j, PAGE);
    __wine_ps5_batch_begin();
    assert(!__wine_ps5_save_span(base, 8));
    assert(!pc5_batch.mask && pc5_ram.direct == 8 && !pc5_store.disk.used);
    assert(!__wine_ps5_batch_end());
    for (unsigned j = 0; j < 8; ++j) {
        assert(!__wine_ps5_load_rw(base + PAGE * j));
        for (unsigned k = 0; k < PAGE; ++k) assert(base[PAGE * j + k] == 0xa0 + j);
    }
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)base, 8 * PAGE, 0));
    assert(!__wine_ps5_ram_window(3000000000ULL, 0) && !pages && !pc5_ram.count);
    assert(!private_writes && !private_reads && !pc5_store_active() && pc5_swap_fd < 0);
    puts("Wine resident RAM: 40 direct pages to 16, 20 racing writes, no disk, retry and retirement passed");
}

int main(int argc, char **argv)
{
    unsigned char *raw = mmap(NULL, RAW_BYTES, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(raw != MAP_FAILED);
    base = (void *)page_down(raw + PAGE);
    physical = memfd_create("spill", 0);
    assert(physical >= 0 && !ftruncate(physical, PAGES * PAGE));
    assert(!pw_wine_dmem_init(&dmem, &ops, runs, RUNS, 1));
    assert(!pw_wine_dmem_add_region(&dmem, (uintptr_t)base, PAGES * PAGE, 1));
    state = 1;
    test_spill_spans();
    test_resident_compression();
    assert(!__wine_ps5_zero_commit(base, 5 * PAGE));
    for (unsigned i = 0; i < 5; ++i) memset(base + i * PAGE, i + 1, PAGE);
    assert(__wine_ps5_spill_commit(base, base + 1) == -1);
    assert(__wine_ps5_spill_commit(base + 1, snapshot) == -1);
    assert(__wine_ps5_spill_commit(base + 5 * PAGE, snapshot) == -1);
    assert(!pw_wine_dmem_adopt(&dmem, (uintptr_t)base + 6 * PAGE, PAGE));
    assert(__wine_ps5_spill_commit(base + 6 * PAGE, snapshot) == -1);
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)base + 6 * PAGE, PAGE, 0));
    dmem.run_capacity = 1;
    assert(__wine_ps5_spill_commit(base + PAGE, snapshot) == -1);
    dmem.run_capacity = 2;
    assert(__wine_ps5_spill_commit(base + PAGE, snapshot) == -1);
    dmem.run_capacity = 3;
    for (fault = ALIAS_FAIL; fault <= RESERVE_FAIL; ++fault) {
        assert(__wine_ps5_spill_commit(base + PAGE, snapshot) == -1);
        assert(!alias && !zero_pending.bytes && pages == 5 && dmem.run_count == 1);
        assert(base[PAGE] == 2 && base[2 * PAGE - 1] == 2);
    }
    cycle(2, UNMAP_FAIL);
    cycle(3, RELEASE_FAIL);
    for (unsigned i = 0; i < 100; ++i) cycle(i % 5, OK);
    /* Exercise the production store, page owner and real host protection
     * together. The first independent probe cannot affect the guest VA. */
    dmem.run_capacity = RUNS;
    assert(!mprotect(base + PAGE, 2 * PAGE, PROT_NONE));
    if (argc > 1) {
        assert(argc == 2 && !strcmp(argv[1], "--deny-probe"));
        fault = TARGET_FAIL;
        assert(__wine_ps5_save_closed(base + PAGE) == -1);
        assert(!pc5_store_active() && !alias && !zero_pending.bytes && pages == 5);
        fault = OK;
        assert(__wine_ps5_save_closed(base + PAGE) == -1);
        assert(!pc5_store_active() && !alias && !zero_pending.bytes && pages == 5);
        assert(!mprotect(base + PAGE, 2 * PAGE, PROT_READ | PROT_WRITE));
        assert(base[PAGE] == 2 && base[2 * PAGE - 1] == 0xa7);
        assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)base, 8 * PAGE, 0));
        assert(!munmap(raw, RAW_BYTES) && !close(physical));
        puts("Wine private spill: unsupported closed mappings preserve the original and stop further probes");
        return 0;
    }
    assert(!__wine_ps5_save_closed(base + PAGE));
    assert(!__wine_ps5_save_closed(base + 2 * PAGE));
    assert(probes == 1 && !closed_maps && pages == 3 && pc5_store_active() == 2);
    fault = TARGET_FAIL;
    assert(__wine_ps5_closed_range(base, 5 * PAGE, 1) == -1);
    assert(pc5_store_active() == 2 && pages == 3 && !closed_maps);
    fault = OK;
    assert(!__wine_ps5_closed_range(base, 5 * PAGE, 1));
    assert(closed_maps == 2 && pages == 5 && !pc5_store_active());
    assert(!mprotect(base + PAGE, 2 * PAGE, PROT_READ | PROT_WRITE));
    assert(base[PAGE] == 2 && base[2 * PAGE] == 3);
    assert(base[2 * PAGE - 1] == 0xa7 && base[3 * PAGE - 1] == 0xa7);
    discard = 1;
    assert(!__wine_ps5_discard_private(base + 2 * PAGE) && pages == 4);
    assert(!__wine_ps5_zero_commit(base + 2 * PAGE, PAGE));
    assert(!base[2 * PAGE] && !base[3 * PAGE - 1] && base[PAGE] == 2);
    /* Model backing pressure with a real unlinked file. Reuse the
     * displaced page for a different VA and verify a later readback
     * cannot overwrite the new owner, even after a failed publication. */
    discard = 0;
    for (unsigned i = 0; i < PAGE; ++i) snapshot[i] = (unsigned char)(i * 31 + 17);
    memcpy(base + PAGE, snapshot, PAGE);
    char tmp[] = "/tmp/pc5-rw-XXXXXX";
    pc5_swap_fd = mkstemp(tmp);
    assert(pc5_swap_fd >= 0 && !unlink(tmp));
    assert(!__wine_ps5_save_rw(base + PAGE) && pages == 4 && private_writes == 1);
    assert(!__wine_ps5_zero_commit(base + 5 * PAGE, PAGE));
    memset(base + 5 * PAGE, 0xc9, PAGE);
    assert(!__wine_ps5_save_rw(base + 2 * PAGE) && private_writes == 1);
    assert(pc5_store_active() == 2 && pages == 4);
    fault = TARGET_FAIL;
    assert(__wine_ps5_load_rw(base + PAGE) == -1 && pages == 4);
    assert(pc5_store_active() == 2 && private_reads == 1);
    fault = OK;
    assert(!__wine_ps5_load_rw(base + PAGE) && private_reads == 2);
    assert(!__wine_ps5_load_rw(base + 2 * PAGE) && pages == 6);
    assert(!pc5_store_active() && pc5_swap_fd == -1);
    assert(!memcmp(base + PAGE, snapshot, PAGE));
    for (unsigned i = 0; i < PAGE; ++i)
        assert(!base[2 * PAGE + i] && base[5 * PAGE + i] == 0xc9);
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)base, 8 * PAGE, 0));
    assert(!pages && !alias && !dmem.run_count && !dmem.stats.backed_bytes);
    test_flex_gates();
    test_offset_exchange();
    test_gpu_credit();
    test_fault_bank();
    assert(!munmap(raw, RAW_BYTES) && !close(physical));
    puts("Wine private spill passed final store, split, delayed cleanup, 100 cycles and fault bank recovery");
}
