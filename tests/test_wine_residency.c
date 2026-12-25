/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static int vm_owned;
static unsigned reports;
static char line[1024], resident[1024];
static int report(FILE *file, const char *format, ...)
{
    assert(!vm_owned && file == stderr);
    va_list args;
    va_start(args, format);
    int len = vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    assert(len > 0 && len < (int)sizeof(line) && line[len - 1] == '\n');
    if (strstr(line, "wine-ps5: resident_ram ") == line)
        memcpy(resident, line, (unsigned)len + 1);
    ++reports;
    errno = EIO;
    return len;
}
#define fprintf report
#include "kernel.inc"
#undef fprintf

static uint64_t tick = 1;
static const uint64_t interval = UINT64_C(5000000000);
static void sample(unsigned disk, unsigned packed, unsigned zero, unsigned staged, unsigned held)
{
    assert(!pc5_usage_ready && !dmem.lock);
    vm_owned = 1;
    pc5_usage_sample_at(tick);
    assert(pc5_usage_ready == 1 && !dmem.lock);
    assert(pc5_usage.direct == dmem.stats.backed_bytes);
    assert(pc5_usage.runs == dmem.run_count && pc5_usage.peak == dmem.stats.peak_runs);
    assert(pc5_usage.limit == dmem.run_capacity && pc5_usage.full == dmem.stats.table_full);
    assert(pc5_usage.saved == disk + packed + zero + staged + held);
    assert(pc5_usage.disk == disk && pc5_usage.packed == packed && pc5_usage.zero == zero);
    assert(pc5_usage.staged == staged && pc5_usage.held == held);
    assert(pc5_usage.cells == (pc5_store.ram.used + pc5_ram.cells) * (uint64_t)PC5_STORE_CELL);
    assert(pc5_usage.ram_banks == pc5_ram.count + pc5_ram_retired.pending);
    assert(pc5_usage.store == sizeof(pc5_ram) + (uint64_t)pc5_usage.ram_banks * PC5_RAM_BYTES +
           sizeof(pc5_store) + sizeof(pc5_batch) + sizeof(pc5_read_pages) +
           pc5_store.bank_count * (uint64_t)PC5_STORE_BANK * sizeof(struct pc5_page_record));
    /* A queued sample cannot be overwritten even after five seconds. */
    pc5_usage_sample_at(tick + interval);
    vm_owned = 0;
    unsigned n = reports;
    errno = EDOM;
    __wine_ps5_usage_report();
    __wine_ps5_usage_report();
    assert(errno == EDOM && !pc5_usage_ready && reports == n + 1 + !!(pc5_ram.windows || pc5_usage.ram_banks));
    assert(strstr(line, "wine-ps5: residency ") == line);
    pc5_usage_sample_at(tick + interval - 1);
    assert(!pc5_usage_ready);
    tick += interval;
}

static void unlock_writer(void)
{
    assert(pc5_batch.writing == 3);
    sample(1, 1, 1, 2, 0);
    assert(!__wine_ps5_load_rw(base + 3 * PAGE));
    assert(!memcmp(base + 3 * PAGE, snapshot, PAGE));
    assert(pc5_batch.mask == 2 && pc5_store.disk.used == 3);
    sample(1, 1, 1, 1, 0);
    assert(!__wine_ps5_drop_rw(base + 4 * PAGE));
    assert(!pc5_batch.mask && pc5_store.disk.used == 3);
    sample(1, 1, 1, 0, 0);
}
static void lock_writer(void)
{
    assert(pc5_batch.writing == 3 && pc5_store.disk.used == 3);
}

int main(void)
{
    unsigned char *raw = mmap(NULL, RAW_BYTES, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(raw != MAP_FAILED);
    base = (void *)page_down(raw + PAGE);
    physical = memfd_create("residency", 0);
    assert(physical >= 0 && !ftruncate(physical, PAGES * PAGE));
    assert(!pw_wine_dmem_init(&dmem, &ops, runs, RUNS, 1));
    assert(!pw_wine_dmem_add_region(&dmem, (uintptr_t)base, PAGES * PAGE, 1));
    pc5_usage_sample_at(tick);
    assert(!pc5_usage_ready);
    state = 1;
    dmem.lock = 1;
    __wine_ps5_usage_sample();
    assert(dmem.lock == 1 && !pc5_usage_ready); /* Never queue behind a publisher. */
    dmem.lock = 0;
    assert(!__wine_ps5_zero_commit(base, 6 * PAGE));
    assert(!pw_wine_dmem_adopt(&dmem, (uintptr_t)base + 6 * PAGE, PAGE));
    cache_bytes = 2 * FILE_BLOCK;
    file_inflight = 1;
    file_gates = 2;
    file_requests[0].refs = 4;
    file_requests[0].load.bytes = FILE_BLOCK;
    file_requests[1].refs = 1;
    file_requests[1].published = 1;
    file_requests[1].load.bytes = FILE_BLOCK;
    heap_direct_bytes = 8 * PAGE;
    heap_index_bytes = 640u << 10;
    heap_spilled_bytes = 10 * PAGE;
    fault_bank.count = 2;
    sample(0, 0, 0, 0, 0);
    assert(strstr(line, "direct_kib=96 file_kib=768 inflight_kib=256 heap_kib=128"));
    assert(strstr(line, "heap_index_kib=640 heap_spill_kib=160 reserve_kib=32 pending_kib=0 owned_kib=1664"));
    assert(strstr(line, "relief_kib=0 net_kib=-"));
    fault_bank.count = 0;
    char tmp[] = "/tmp/pc5-live-XXXXXX";
    pc5_swap_fd = mkstemp(tmp);
    assert(pc5_swap_fd >= 0 && !unlink(tmp));
    for (unsigned i = 0; i < PAGE; ++i) snapshot[i] = (unsigned char)(i * 31 + 17);
    memset(base + PAGE, 0x55, PAGE);
    for (unsigned i = 2; i < 6; ++i) memcpy(base + i * PAGE, snapshot, PAGE);
    assert(!__wine_ps5_save_rw(base)); /* Implicit zero. */
    assert(!__wine_ps5_save_rw(base + PAGE)); /* Compressed. */
    /* The last two captures kept no disk slot and the private descriptor
     * remains open until a visit or explicit idle close. */
    assert(!__wine_ps5_save_rw(base + 2 * PAGE));
    sample(1, 1, 1, 0, 0);
    assert(strstr(line, "direct_kib=48 ") && strstr(line, " relief_kib=47 "));
    assert(pc5_usage.cells == PC5_STORE_CELL);
    __wine_ps5_batch_begin();
    assert(!__wine_ps5_save_rw(base + 3 * PAGE));
    assert(!__wine_ps5_save_rw(base + 4 * PAGE));
    assert(!__wine_ps5_batch_gpu(unlock_writer, lock_writer));
    assert(!pc5_batch.writing && pc5_store.disk.used == 1);
    assert(!__wine_ps5_load_rw(base + 2 * PAGE));
    assert(pc5_swap_fd < 0 && !memcmp(base + 2 * PAGE, snapshot, PAGE));
    /* A failed direct write leaves the only good copy in capture[]. */
    pc5_swap_fd = open("/dev/null", O_RDONLY);
    assert(pc5_swap_fd >= 0 && !__wine_ps5_save_rw(base + 5 * PAGE));
    assert(pc5_store.pending && pc5_record(pc5_store.pending)->length == PC5_STORE_HELD);
    sample(0, 1, 1, 0, 1);
    assert(strstr(line, " relief_kib=31 "));
    assert(!__wine_ps5_load_rw(base + 5 * PAGE) && !memcmp(base + 5 * PAGE, snapshot, PAGE));
    fault = TARGET_FAIL;
    assert(__wine_ps5_load_rw(base) == -1);
    fault = OK;
    sample(0, 1, 1, 0, 0);
    assert(!__wine_ps5_closed_range(base, 2 * PAGE, 2));
    assert(!pc5_live_zeros && !pc5_store_active());
    sample(0, 0, 0, 0, 0);
    /* Use 64-bit byte counts for the entire logical extent without any
     * file growth, metadata scan or token backed by a guest mapping. */
    pc5_store.active = pc5_store.disk.used = PC5_STORE_DISK;
    pc5_store.bank_count = PC5_STORE_BANKS;
    sample(PC5_STORE_DISK, 0, 0, 0, 0);
    assert(strstr(line, " relief_kib=33554432 net_kib=334"));
    pc5_store.active = pc5_store.disk.used = pc5_store.bank_count = 0;
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)base, 7 * PAGE, 0));
    assert(__wine_ps5_ram_window(tick, 2));
    for (unsigned j = 0; j < 40; ++j) {
        unsigned char *p = base + j * PAGE;
        assert(!__wine_ps5_zero_commit(p, PAGE));
        memset(p, j + 1, PAGE);
        assert(__wine_ps5_ram_compress(p) == 1);
        if (!j) {
            sample(0, 1, 0, 0, 0);
            assert(strstr(resident, "gross_kib=16 ") && strstr(resident, "net_kib=-"));
        }
    }
    sample(0, 40, 0, 0, 0);
    assert(pc5_usage.ram_pages == 40 && pc5_usage.ram_banks == 1 && pc5_usage.ram_cells == 40);
    assert(strstr(resident, "gross_kib=640 ") && !strstr(resident, "net_kib=-"));
    assert(strstr(resident, "used_kib=10 ") && strstr(resident, "bins=40/0/0/0 "));
    assert(!__wine_ps5_closed_range(base, 40 * PAGE, 2) && !pc5_ram.pages);
    assert(!__wine_ps5_ram_window(tick, 0) && !pc5_ram.count && !pages);
    sample(0, 0, 0, 0, 0);
    assert(!munmap(raw, RAW_BYTES) && !close(physical));
    puts("Wine residency: aliases, live disk, zero, packed, staged, held, 32 GiB and nonblocking reports passed");
}
