/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

typedef size_t SIZE_T;
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef uint64_t ULONG64;
typedef int clockid_t;
#define CLOCK_MONOTONIC 4
typedef unsigned char BYTE;
typedef int BOOL, sigset_t;
enum { FALSE, TRUE, VPROT_SYSTEM = 0x200, VPROT_COMMITTED = 0x20,
       SEC_FILE = 0x800000, SEC_RESERVE = 0x4000000, SEC_COMMIT = 0x8000000,
       VM_STAT_FAULTS = 0 };
#include "vm.inc"

#define GIB (UINT64_C(1) << 30)
#define max(a,b) ((a) > (b) ? (a) : (b))
static struct file_view { void *base; SIZE_T size; unsigned protect; } views[] = {
    {NULL, 100 * GIB, SEC_FILE}, {NULL, 100 * GIB, SEC_FILE},
    {NULL, 64 * GIB, SEC_COMMIT}, {NULL, 64 * GIB, SEC_RESERVE},
    {NULL, GIB, VPROT_SYSTEM}, {NULL, 16384, 0},
};
static int virtual_mutex;
static ULONG vm_stats[1];
static ULONGLONG fake_time;
static unsigned scans, pages;
static size_t resident;
static char bytes[16384];

#define WINE_RB_FOR_EACH_ENTRY(v, tree, type, entry) \
    for (v = views; v != views + sizeof(views)/sizeof(*views); v++)
#define server_enter_uninterrupted_section(mutex, sigset) \
    do { assert(!*(mutex)); *(mutex) = 1; *(sigset) = 1; } while (0)
#define server_leave_uninterrupted_section(mutex, sigset) \
    do { assert(*(mutex) && *(sigset)); *(mutex) = 0; } while (0)
int sceKernelClockGettime(clockid_t clock, struct timespec *stamp)
{
    assert(clock == CLOCK_MONOTONIC);
    stamp->tv_sec = fake_time / 1000;
    stamp->tv_nsec = fake_time % 1000 * 1000000;
    return 0;
}
static SIZE_T get_vprot_range_size(char *addr, SIZE_T left, BYTE mask, BYTE *flags)
{
    assert(virtual_mutex && left <= sizeof(bytes) && mask == VPROT_COMMITTED);
    size_t index = (addr - bytes) / 4096;
    *flags = pages & (1u << index) ? VPROT_COMMITTED : 0;
    scans++;
    return 4096;
}

static size_t __wine_ps5_resident_bytes(void) { return resident; }
#include "counts.inc"

int main(void)
{
    VM_COUNTERS_EX vm;
    views[5].base = bytes;
    pages = 5; /* two private commits separated by a reservation */
    resident = 2 * GIB;
    fake_time = 5000;
    virtual_fill_vm_counters(&vm);
    assert(!virtual_mutex && scans == 4);
    assert(vm.VirtualSize == 329 * GIB + sizeof(bytes));
    assert(vm.PagefileUsage == 8192 && vm.PrivateUsage == 8192);
    assert(vm.WorkingSetSize == resident && vm.PeakWorkingSetSize == resident);
    fake_time = 4999; /* another thread sampled the clock before taking the lock */
    pages = 1;
    resident = 0;
    vm_stats[0] = 24;
    virtual_fill_vm_counters(&vm);
    assert(vm.PageFaultCount == 24 && vm.PrivateUsage == 8192 && scans == 4);
    fake_time = 5999;
    virtual_fill_vm_counters(&vm);
    assert(scans == 4);
    for (fake_time = 6000; fake_time <= 20000; fake_time += 1000) {
        virtual_fill_vm_counters(&vm);
        assert(vm.PrivateUsage == 4096 && vm.WorkingSetSize == 4096);
        assert(vm.PeakWorkingSetSize == 2 * GIB && vm.PeakPagefileUsage == 8192);
    }
    assert(scans == 64 && !virtual_mutex);
    puts("Wine process counters passed reservations, shared views, partial commits, stale samples and peaks");
}
