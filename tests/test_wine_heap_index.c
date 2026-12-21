/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pw_wine_heap.h"

enum { PAGE = 16384, map_protection = 3, CAPACITY = 32768 };
static PwWineHeapBacking installed;
static int64_t requested_offset;
static uintptr_t requested_address;
static size_t requested_size, physical, unmapped, releases;
static int deny_map;
static void *table_memory;

void pw_wine_heap_set_backing(const PwWineHeapBacking *value)
{
    assert(value && value->map && value->unmap);
    installed = *value;
}
static size_t sceKernelGetDirectMemorySize(void) { return UINT64_C(12) << 30; }
static int sceKernelAvailableDirectMemorySize(int64_t start, int64_t end, size_t alignment,
                                               int64_t *address, size_t *bytes)
{
    assert(!start && (uint64_t)end == sceKernelGetDirectMemorySize() && alignment == PAGE);
    *address = 0;
    *bytes = (size_t)end;
    return 0;
}
static int allocate(void *context, size_t size, int64_t *offset)
{
    assert(!context && size && !(size % PAGE));
    if (installed.map) assert(size == requested_size);
    *offset = requested_offset;
    physical += size;
    return 0;
}
static int sceKernelMapDirectMemory(void **at, size_t size, int protection, int flags, int64_t offset, size_t alignment)
{
    assert(!*at && offset == requested_offset && protection == map_protection && !flags && alignment == PAGE);
    if (!installed.map) {
        /* Emulate recycled, uninitialized physical storage. */
        table_memory = aligned_alloc(PAGE, size);
        assert(table_memory);
        memset(table_memory, 0xa5, size);
        *at = table_memory;
    } else {
        assert(size == requested_size && requested_address);
        if (deny_map) return -1;
        *at = (void *)requested_address;
    }
    return 0;
}
static int unmap(void *context, uintptr_t address, size_t size)
{
    assert(!context && address == requested_address && size == requested_size);
    ++unmapped;
    return 0;
}
static int release(void *context, int64_t offset, size_t size)
{
    assert(!context && offset == requested_offset && size == requested_size && physical >= size);
    ++releases;
    physical -= size;
    return 0;
}
#include "index.inc"

static void map_block(uintptr_t address, int64_t offset, size_t size)
{
    requested_address = address;
    requested_offset = offset;
    requested_size = size;
    assert(installed.map(NULL, size) == (void *)address);
}
static void free_block(uintptr_t address, int64_t offset, size_t size)
{
    requested_address = address;
    requested_offset = offset;
    requested_size = size;
    size_t before = unmapped;
    assert(!installed.unmap(NULL, (void *)address, size) && unmapped == before + 1);
}
static void collisions(void)
{
    uintptr_t addresses[8];
    unsigned count = 0;
    for (uintptr_t i = 1; count < 8; ++i) {
        uintptr_t at = UINT64_C(0x704000000000) + i * PAGE;
        if (heap_slot(at) == HEAP_SLOTS - 1) addresses[count++] = at;
    }
    for (unsigned i = 0; i < count; ++i) map_block(addresses[i], (int64_t)i * PAGE, PAGE);
    assert(heap_index->slots[HEAP_SLOTS - 1] && heap_index->slots[0]);
    for (unsigned i = 0; i < count; ++i) {
        unsigned j = i * 5 % 8;
        free_block(addresses[j], (int64_t)j * PAGE, PAGE);
    }
    assert(!heap_block_count && !heap_direct_bytes);
}
static void full_capacity(void)
{
    for (unsigned pass = 0; pass < 5; ++pass) {
        uintptr_t base = UINT64_C(0x600000000000) + (uintptr_t)pass * PAGE;
        int64_t physical_start = INT64_C(9) << 30;
        for (unsigned i = 0; i < CAPACITY; ++i)
            map_block(base + i * (size_t)PAGE, physical_start + i * (int64_t)PAGE, PAGE);
        assert(heap_block_count == CAPACITY && heap_direct_bytes == (size_t)CAPACITY * PAGE);
        assert(!installed.map(NULL, PAGE) && heap_spilled_bytes == PAGE);
        assert(installed.unmap(NULL, (void *)UINT64_C(0x780000000000), PAGE) == 1 && !heap_spilled_bytes);
        for (unsigned i = 0; i < CAPACITY; ++i) {
            unsigned j = (i * 6151 + pass) % CAPACITY;
            free_block(base + j * (size_t)PAGE, physical_start + j * (int64_t)PAGE, PAGE);
        }
        assert(!heap_block_count && !heap_direct_bytes && !heap_spilled_bytes);
        for (unsigned i = 0; i < HEAP_SLOTS; ++i) assert(!heap_index->slots[i]);
    }
}

int main(void)
{
    heap_use_direct_memory();
    assert(installed.map && physical == 640u * 1024);
    assert(sizeof(HeapIndex) == physical && sizeof(heap_index->slots) == 128u * 1024);
    for (unsigned i = 0; i < HEAP_SLOTS; ++i) assert(!heap_index->slots[i]);
    assert(*(unsigned char *)heap_index->blocks == 0xa5);
    heap_headroom = heap_spill_cap = 0;
    collisions();
    full_capacity();
    uintptr_t va = UINT64_C(0x780000004000);
    int64_t last = (int64_t)UINT32_MAX * PAGE;
    map_block(va, last, PAGE);
    free_block(va, last, PAGE);
    map_block(va, 0, (size_t)UINT32_MAX * PAGE);
    free_block(va, 0, (size_t)UINT32_MAX * PAGE);
    int64_t invalid[] = {-PAGE, 17, last + PAGE, 0};
    for (unsigned i = 0; i < 4; ++i) {
        size_t n = releases;
        deny_map = i == 3;
        requested_size = PAGE;
        requested_offset = invalid[i];
        assert(!installed.map(NULL, PAGE) && releases == n + 1 && heap_spilled_bytes == PAGE);
        assert(installed.unmap(NULL, (void *)va, PAGE) == 1 && !heap_spilled_bytes);
    }
    size_t too_large = ((size_t)UINT32_MAX + 1) * PAGE;
    assert(!installed.map(NULL, too_large) && heap_spilled_bytes == too_large);
    assert(installed.unmap(NULL, (void *)va, too_large) == 1 && !heap_spilled_bytes);
    assert(physical == sizeof(HeapIndex) && !heap_block_count && !heap_direct_bytes);
    printf("Wine direct heap: %zu KiB allocated, %zu KiB zeroed, %zu exact unmaps, full capacity and wrap passed\n",
           physical >> 10, sizeof(heap_index->slots) >> 10, unmapped);
    free(table_memory);
}
