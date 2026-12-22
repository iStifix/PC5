/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

enum { PAGE = 16384, KERNEL_FIXED = 0x10, CPU_READ_WRITE = 3, MEMORY_TYPE = 0x0c };
static int state = 1, fd;
static unsigned reservations, allocated, mappings, submissions, queries, unmaps, releases;
static unsigned char *ranges[2];
static const char *mode;
static uint64_t now = 1;
static int is_case(const char *name) { return !strcmp(mode, name); }
static uint64_t pc5_io_stamp(void) { return now; }
static size_t sceKernelGetDirectMemorySize(void) { return (size_t)12 << 30; }
static int sceKernelReserveVirtualRange(void **address, size_t length, int flags, size_t align);
static int sceKernelAllocateMainDirectMemory(size_t bytes, size_t alignment, int type, int64_t *offset);
static int sceKernelMapDirectMemory(void **address, size_t bytes, int protection, int flags,
                                    int64_t offset, size_t alignment);
static int sceKernelReleaseDirectMemory(int64_t offset, size_t bytes);
static int sceKernelMunmap(void *address, size_t bytes);
#include "pw_wine_batch_probe.h"

static int sceKernelReserveVirtualRange(void **address, size_t length, int flags, size_t align)
{
    assert(!*address && !flags && length == PC5_MAP_SPAN && align == PC5_MAP_UNIT);
    if (reservations == 1 && is_case("reserve")) return -17;
    assert(reservations < 2);
    unsigned char *wide = mmap(NULL, length + align, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(wide != MAP_FAILED);
    uintptr_t shift = (-(uintptr_t)wide) & (align - 1);
    if (shift) assert(!munmap(wide, shift));
    if (shift < align) assert(!munmap(wide + shift + length, align - shift));
    ranges[reservations++] = *address = wide + shift;
    return 0;
}

static int sceKernelAllocateMainDirectMemory(size_t bytes, size_t alignment, int type, int64_t *offset)
{
    assert(bytes == PC5_MAP_SPAN && alignment == PC5_MAP_UNIT && type == MEMORY_TYPE && !allocated);
    if (is_case("allocate")) return -12;
    *offset = is_case("bad_offset") ? -4 : 0;
    ++allocated;
    return 0;
}

static void map_page(void *at, int64_t offset)
{
    assert(mmap(at, PC5_MAP_UNIT, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_SHARED, fd, offset) == at);
}

static int sceKernelMapDirectMemory(void **address, size_t bytes, int protection, int flags,
                                    int64_t offset, size_t alignment)
{
    assert(mappings < 2 && *address == ranges[0] + mappings * PC5_MAP_UNIT);
    assert(bytes == PC5_MAP_UNIT && alignment == bytes && protection == CPU_READ_WRITE && flags == KERNEL_FIXED);
    assert(offset == (int64_t)(mappings * PC5_MAP_UNIT));
    ++mappings;
    now += 100;
    if (mappings == 2 && is_case("map")) return -12;
    if (mappings == 2 && is_case("moved")) { *address = NULL; return 0; }
    if (mappings == 2 && is_case("scalar_prot")) return 0;
    map_page(*address, offset);
    return 0;
}

int sceKernelBatchMap(void *arg, int count, int *processed)
{
    assert(!ranges[0] && ranges[1] && count == 2 && !submissions++);
    struct pc5_map_entry *entries = arg;
    if (is_case("batch_refused")) return -1;
    *processed = 0;
    for (int i = 0; i < count; ++i) {
        struct pc5_map_entry *entry = &entries[i];
        assert(entry->address == ranges[1] + i * PC5_MAP_UNIT && entry->physical == i * PC5_MAP_UNIT);
        assert(entry->length == PC5_MAP_UNIT && entry->protection == CPU_READ_WRITE);
        assert(entry->memory_type == MEMORY_TYPE && !entry->reserved && !entry->operation);
        if (i && is_case("partial")) return 0;
        if (i && is_case("changed")) { entry->address = NULL; *processed = count; return 0; }
        if (!i || !(is_case("read_denied") || is_case("short_range") || is_case("query")))
            map_page(entry->address, entry->physical);
        ++*processed;
    }
    if (is_case("corrupt")) ranges[1][PC5_MAP_SPAN - 1] ^= 1;
    if (!is_case("clock")) now += 130;
    return 0;
}

int32_t sceKernelQueryMemoryProtection(void *address, void **lo, void **hi, uint32_t *prot)
{
    unsigned char *base = ranges[submissions != 0];
    uintptr_t delta = (uintptr_t)address - (uintptr_t)base;
    assert(delta < PC5_MAP_SPAN && !(delta & (PAGE - 1)));
    ++queries;
    *lo = address;
    *hi = (unsigned char *)address + PAGE;
    *prot = CPU_READ_WRITE;
    if (delta >= PC5_MAP_UNIT) {
        if (!submissions && is_case("scalar_prot")) *prot = 1;
        if (submissions && is_case("read_denied")) *prot = 2;
        if (submissions && is_case("short_range")) *hi = address;
        if (submissions && is_case("query")) return -14;
    }
    return 0;
}

static int sceKernelMunmap(void *address, size_t bytes)
{
    assert(bytes == PC5_MAP_SPAN);
    unsigned bank = address == ranges[0] ? 0 : 1;
    assert(address && address == ranges[bank]);
    ++unmaps;
    if (bank ? is_case("unmap") : is_case("scalar_unmap")) return -1;
    assert(!munmap(address, bytes));
    ranges[bank] = NULL;
    return 0;
}

static int sceKernelReleaseDirectMemory(int64_t offset, size_t bytes)
{
    assert(!ranges[0] && !ranges[1] && !offset && bytes == PC5_MAP_SPAN && !releases++);
    return is_case("release") ? -1 : 0;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    mode = argv[1];
    fd = memfd_create("pc5-map-model", 0);
    assert(fd >= 0 && !ftruncate(fd, PC5_MAP_SPAN));
    if (is_case("disabled")) state = 0;
    errno = EDOM;
    pc5_probe_batch();
    assert(errno == EDOM);
    pc5_probe_batch();
    assert(errno == EDOM && submissions <= 1 && reservations <= 2 && allocated <= 1);
    if (is_case("ok")) assert(releases == 1 && submissions == 1 && unmaps == 2 && queries == 16);
    if (is_case("unmap") || is_case("scalar_unmap") || is_case("moved") ||
        is_case("bad_offset") || is_case("changed")) assert(!releases);
    for (unsigned i = 0; i < 2; ++i)
        if (ranges[i]) assert(!munmap(ranges[i], PC5_MAP_SPAN));
    assert(!close(fd));
    return 0;
}
