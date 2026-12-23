/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int fault_recycling, pressure, calls, unmaps, spills;
static time_t tick = 1;
static int sample_time(clockid_t id, struct timespec *ts)
{
    assert(id == CLOCK_MONOTONIC);
    *ts = (struct timespec){tick, 0};
    return 0;
}
int sceKernelAvailableFlexibleMemorySize(size_t *n)
{
    ++calls;
    *n = (pressure == 1 || (pressure == 2 && calls > 1)) ? (95u << 20) : (120u << 20);
    return 0;
}
static unsigned maps, refuse_map, refuse_free;
int sceKernelMapFlexibleMemory(void **p, size_t n, int prot, int flags)
{
    assert(!*p && n && !(n & 16383) && prot == (PROT_READ | PROT_WRITE) && !flags);
    ++maps;
    if (refuse_map > 1) {
        *p = refuse_map == 2 ? NULL : refuse_map == 3 ? MAP_FAILED : (void *)0x4001;
        return 0;
    }
    if (refuse_map) {
        *p = (void *)0x4000;
        errno = ENOMEM;
        return -1;
    }
    *p = aligned_alloc(16384, n);
    assert(*p);
    memset(*p, 0x5a, n);
    return 0;
}
int sceKernelReleaseFlexibleMemory(void *p, size_t n)
{
    assert(p && !((uintptr_t)p & 16383) && n && !(n & 16383));
    ++unmaps;
    if (refuse_free) return -1;
    free(p);
    return 0;
}
int __real_open(const char *name, int flags, ...) { (void)name; (void)flags; abort(); }
int __real_close(int fd) { (void)fd; abort(); }
int __real_unlink(const char *name) { (void)name; abort(); }
int __wine_ps5_spill_commit(void *p, void *dst) { (void)p; (void)dst; ++spills; return -1; }
int __wine_ps5_closed_spill(void *p, void *dst) { return __wine_ps5_spill_commit(p, dst); }
int __wine_ps5_restore_commit(void *p, const void *buf, size_t n) { (void)p; (void)buf; (void)n; abort(); }
int __wine_ps5_closed_restore(void *p, const void *buf) { (void)p; (void)buf; abort(); }
#define clock_gettime sample_time
#define PC5_TEST_RECORD_BANKS 1
#include "pw_wine_private_store.h"
#undef clock_gettime

static uintptr_t addr(unsigned i) { return UINT64_C(0x240000000) + (uintptr_t)i * PC5_CODEC_BYTES; }

/* Exercise every actual ID, collision chain and raw slot without issuing
 * 32 GiB of file writes. The adapter test performs actual high-offset I/O. */
static void populate(unsigned i)
{
    assert(pc5_store_begin(addr(i), PC5_KIND_RW));
    uint32_t id = pc5_store.pending;
    struct pc5_page_record *r = pc5_record(id);
    assert(id == i + 1 && r->addr == addr(i));
    if (i < PC5_STORE_CELLS) {
        pc5_disk_put(&pc5_store.disk, r->first);
        r->first = r->length = 0;
    } else {
        assert(r->first == i - PC5_STORE_CELLS + 1);
        r->length = PC5_CODEC_BYTES;
    }
    pc5_store.pending = 0;
}
int main(void)
{
    assert(sizeof(pc5_store) <= (12u << 20));
    for (unsigned i = 0; i < PC5_STORE_RECORDS; ++i) populate(i);
    assert(!pc5_store.bank_count);
    uint32_t before = pc5_store.disk.used;
    pc5_prepare_records();
    pc5_batch.active = 1;
    fault_recycling = 1;
    pc5_prepare_records();
    fault_recycling = 0;
    pc5_batch.writing = 1;
    pc5_prepare_records();
    pc5_batch.writing = 0;
    assert(!calls);
    pressure = 1;
    assert(__wine_ps5_save_rw((void *)addr(PC5_STORE_RECORDS)) == -1);
    pc5_prepare_records();
    assert(calls == 1 && !spills && !pc5_store.bank_count && pc5_store.disk.used == before);
    calls = 0;
    pressure = 2;
    ++tick;
    pc5_prepare_records();
    assert(calls == 2 && unmaps == 1 && !pc5_store.bank_count);
    assert(maps == 1);
    /* No unmap of an untrusted result. Prevent repeated allocations
     * even after the ordinary retry interval has expired. */
    for (unsigned bad = 2; bad <= 4; ++bad) {
        pid_t child = fork();
        assert(child >= 0);
        if (!child) {
            pressure = 0;
            refuse_map = bad;
            ++tick;
            pc5_prepare_records();
            ++tick;
            pc5_prepare_records();
            assert(maps == 2 && unmaps == 1 && !pc5_store.bank_count);
            _exit(0);
        }
        int status;
        assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
    }
    ++tick;
    calls = pressure = 0;
    refuse_map = 1;
    errno = EINTR;
    pc5_prepare_records();
    pc5_prepare_records();
    assert(errno == EINTR && maps == 2 && !pc5_store.bank_count && unmaps == 1);
    assert(pc5_store.disk.used == before && !spills);
    ++tick;
    calls = refuse_map = 0;
    pressure = 2;
    refuse_free = 1;
    pc5_prepare_records();
    assert(calls == 2 && maps == 3 && unmaps == 2 && pc5_store.bank_count == 1);
    refuse_free = 0;
    ++tick;
    pressure = 0;
    for (unsigned i = PC5_STORE_RECORDS; i < PC5_STORE_MAX_RECORDS; ++i) {
        pc5_prepare_records();
        populate(i);
    }
    assert(pc5_store.disk.used == PC5_STORE_DISK && pc5_store.bank_count == PC5_STORE_BANKS);
    assert(pc5_capacity() == PC5_STORE_MAX_RECORDS);
    assert(!pc5_store_begin(addr(PC5_STORE_MAX_RECORDS), PC5_KIND_RW));
    assert(!pc5_disk_take(&pc5_store.disk));
    for (unsigned i = PC5_STORE_RECORDS; i < PC5_STORE_MAX_RECORDS; i += PC5_STORE_BANK) {
        pc5_store_drop(addr(i));
        assert(pc5_store_begin(addr(i), PC5_KIND_RW));
        assert(pc5_store.pending == i + 1);
        pc5_store_cancel(addr(i));
        populate(i);
    }
    for (unsigned i = PC5_STORE_MAX_RECORDS; i-- > 0;) {
        uint32_t *link = pc5_store_find(addr(i));
        assert(link && *link == i + 1);
        pc5_store_drop(addr(i));
    }
    assert(!pc5_store_active() && !pc5_store.disk.used && !spills);
    pc5_swap_report();
    for (unsigned i = 0; i < PC5_STORE_BANKS; ++i)
        assert(!sceKernelReleaseFlexibleMemory(pc5_store.banks[i], PC5_STORE_BANK * sizeof(struct pc5_page_record)));
    assert(maps == PC5_STORE_BANKS + 2 && unmaps == PC5_STORE_BANKS + 2);
    printf("PC5 banks: base BSS %zu, %u IDs, %u banks, rollback before spill and full reuse passed\n",
           sizeof(pc5_store), PC5_STORE_MAX_RECORDS, PC5_STORE_BANKS);
}
