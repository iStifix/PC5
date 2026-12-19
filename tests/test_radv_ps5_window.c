/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "radv_ps5_platform.h"

#define MAX2(a,b) ((a) > (b) ? (a) : (b))
#define align64(a,b) (((a) + (b) - 1) & ~((b) - 1))
#define PS5_KERNEL_DIRECT_ALIGNMENT UINT64_C(65536)
#define RADV_PS5_DIRECT_TYPE 12
#define RADV_PS5_PROTECTION 0x33
#define PS5_KERNEL_MAP_FIXED 16
#define simple_mtx_lock(p) abort()
#define simple_mtx_unlock(p) abort()
#define p_atomic_read(p) (*(p))
static uint64_t radv_ps5_flex_bytes;
static uint64_t util_next_power_of_two64(uint64_t x) { assert(x && !(x & (x-1))); return x; }
enum { REQUEST = 16777344, BYTES = 16793600, EXTENT = 4833280 };
enum mode { NORMAL, METADATA, RESERVE, OUTSIDE, UNALIGNED, EXHAUSTED, ALLOC, MAP, MOVED, TIMEOUT,
            R90_SPLIT, R90_START, R90_RETRY, R90_RESERVE, R90_SHORT, R90_LATE_MAP };
static enum mode mode;
static unsigned n, live, mapped, reserves, queries, native;
static size_t bound, largest;
static uint64_t start;
static int fd;
static uint8_t *cpu;
static struct { int64_t phys; size_t bytes; void *va; } blocks[2048];

uint64_t radv_ps5_now_ns(void) { return mode == TIMEOUT && n >= 32 ? UINT64_C(125000001) : 0; }
static int64_t sceKernelGetDirectMemorySize(void) { return 12288LL << 20; }
static int sceKernelReserveVirtualRange(void **at, size_t size, int flags, size_t alignment)
{
    assert(!*at && !flags && size == BYTES && alignment == RADV_PS5_LARGE_BYTES);
    if (mode == RESERVE) return -1;
    start = RADV_PS5_WINDOW_BASE + (mode == UNALIGNED ? RADV_PS5_PAGE_BYTES : 0);
    if (mode == OUTSIDE) start += RADV_PS5_WINDOW_BYTES - RADV_PS5_LARGE_BYTES;
    *at = (void *)(uintptr_t)start;
    ++reserves;
    return 0;
}
static int sceKernelAvailableDirectMemorySize(int64_t lo, int64_t hi, size_t alignment,
                                              int64_t *at, size_t *bytes)
{
    ++queries;
    if (bound == BYTES) {
        assert(alignment == RADV_PS5_PAGE_BYTES && !reserves);
        if (lo || hi != sceKernelGetDirectMemorySize()) return -1;
        *at = 0;
        *bytes = (mode == R90_RESERVE ? 31 : 32) * RADV_PS5_PAGE_BYTES;
        return 0;
    }
    assert(!lo && hi == sceKernelGetDirectMemorySize() && reserves == 1);
    assert(alignment == PS5_KERNEL_DIRECT_ALIGNMENT || alignment == RADV_PS5_PAGE_BYTES);
    if (mode == EXHAUSTED && n == 2) return -1;
    if (mode >= R90_SPLIT) {
        if (alignment == PS5_KERNEL_DIRECT_ALIGNMENT &&
            (mode == R90_START || (mode != R90_RETRY && n >= 105)))
            return (int32_t)0x8002000c;
        /* 397 pages in 105 extents mimic the measured 6504448-byte
         * prefix. The remaining 628 slots require 16 KiB alignment. */
        largest = alignment == RADV_PS5_PAGE_BYTES ? RADV_PS5_PAGE_BYTES :
                  n == 0 ? 128 * RADV_PS5_PAGE_BYTES :
                  n <= 61 ? 3 * RADV_PS5_PAGE_BYTES : 2 * RADV_PS5_PAGE_BYTES;
    }
    *at = (int64_t)n << 23;
    *bytes = largest;
    return 0;
}
static int sceKernelAllocateDirectMemory(int64_t lo, int64_t hi, size_t size, size_t alignment,
                                         int type, int64_t *phys)
{
    assert(!lo && hi == sceKernelGetDirectMemorySize() && type == 12);
    if (mode == ALLOC && n == 1) return -1;
    if (mode == R90_RETRY && n == 105 && alignment == PS5_KERNEL_DIRECT_ALIGNMENT) return (int32_t)0x80020023;
    if (mode == R90_SHORT && n == 600) return (int32_t)0x8002000c;
    *phys = (int64_t)n << 23;
    if (alignment == RADV_PS5_PAGE_BYTES) {
        *phys += RADV_PS5_PAGE_BYTES;
        ++native;
    }
    assert(!(*phys % alignment) && size <= largest && !(size % RADV_PS5_PAGE_BYTES));
    blocks[n].phys = *phys;
    blocks[n++].bytes = size;
    ++live;
    return 0;
}
static int sceKernelMapDirectMemory(void **at, size_t size, int prot, int flags,
                                   int64_t phys, size_t alignment)
{
    assert(reserves && (uintptr_t)*at == start + bound && bound + size <= BYTES);
    assert(prot == 0x33 && flags == PS5_KERNEL_MAP_FIXED && alignment == RADV_PS5_PAGE_BYTES);
    assert(blocks[n-1].phys == phys && blocks[n-1].bytes == size);
    if (mode == MAP && n == 2) return -1;
    if (mode == R90_LATE_MAP && n == 550) return -1;
    if (mode == MOVED && n == 2) *at = blocks;
    else {
        /* Keep simulated VA in the exact shader window. Linux aliases
         * use an arbitrary owned host arena, outside ASan shadow memory. */
        assert(mmap(cpu + bound, size, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_SHARED, fd, phys) == cpu + bound);
        bound += size;
        if (bound == BYTES) --reserves;
    }
    blocks[n-1].va = *at;
    ++mapped;
    return 0;
}
static int sceKernelMunmap(void *at, size_t bytes)
{
    if (reserves && (uintptr_t)at == start + bound) {
        assert(bytes == BYTES - bound);
        --reserves;
        return 0;
    }
    for (unsigned i = 0; i < n; ++i) {
        if (blocks[i].va != at) continue;
        assert(blocks[i].bytes == bytes);
        if (at != blocks)
            assert(!munmap(cpu + ((uintptr_t)at - start), bytes));
        blocks[i].va = NULL;
        --mapped;
        return 0;
    }
    abort();
}
static int sceKernelReleaseDirectMemory(int64_t phys, size_t bytes)
{
    unsigned i = (unsigned)(phys >> 23);
    assert(i < n && !blocks[i].va && blocks[i].bytes == bytes);
    blocks[i].bytes = 0;
    --live;
    return 0;
}
#define malloc(size) (mode == METADATA ? NULL : malloc(size))
#include "window.inc"
#undef malloc

static bool request(unsigned flags, bool ordinary, bool lost, struct radv_ps5_memory *result)
{
    struct queue { bool lost; } queue = {lost};
    struct ws { struct queue *queue; } state = {&queue}, *ws = &state;
    struct wrapper { struct radv_ps5_memory memory; } object = {0}, *bo = &object;
    bool allocated = false;
    uint64_t size = REQUEST, alignment = 65536;
#include "gate.inc"
    *result = bo->memory;
    return allocated;
}

static void check(enum mode m, unsigned flags, bool success)
{
    mode = m;
    n = bound = queries = native = 0;
    largest = m == TIMEOUT ? 65536 : EXTENT;
    struct radv_ps5_memory mem;
    cpu = mmap(NULL, BYTES, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(cpu != MAP_FAILED);
    assert(request(flags, true, false, &mem) == success);
    if (success) {
        assert((uintptr_t)mem.cpu >> 32 == 2 && bound == BYTES && mem.bytes == BYTES);
        assert(mem.physical < 0 && mem.block_count == n && !mem.granules);
        if (mode == R90_START) assert(n == 1025 && native == n && queries < 40);
        else if (mode >= R90_SPLIT) assert(n == 733 && native == 628 && queries < 140);
        else assert(n == 4);
        for (size_t i = 0; i < REQUEST; ++i) cpu[i] = (uint8_t)(i ^ (i >> 8));
        for (size_t at = 0, i = 0; i < n; ++i) {
            uint8_t *alias = mmap(NULL, blocks[i].bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, blocks[i].phys);
            assert(alias != MAP_FAILED);
            assert(alias[0] == cpu[at] && alias[31] == cpu[at + 31]);
            alias[9] = 0x42;
            assert(cpu[at + 9] == 0x42);
            assert(!munmap(alias, blocks[i].bytes));
            at += blocks[i].bytes;
        }
        assert(radv_ps5_blocks_give(mem.cpu, mem.blocks, mem.block_count));
        free(mem.blocks);
    } else assert(!mem.cpu && !mem.blocks);
    assert(!reserves && !live && !mapped);
    assert(!munmap(cpu, BYTES));
}
int main(void)
{
    fd = memfd_create("window", 0);
    assert(fd >= 0 && !ftruncate(fd, (off_t)1026 << 23));
    for (unsigned i = 0; i <= TIMEOUT; ++i) check(i, 0x342, !i);
    for (unsigned i = R90_SPLIT; i <= R90_LATE_MAP; ++i) check(i, 0x342, i <= R90_RETRY);
    check(NORMAL, 0x742, true);
    for (unsigned bit = 1; bit <= 0x20000; bit <<= 1)
        if (!(bit & 0x400)) check(NORMAL, 0x342 ^ bit, false);
    struct radv_ps5_memory mem;
    assert(!request(0x342, false, false, &mem) && !request(0x342, true, true, &mem));
    assert(!close(fd));
    puts("RADV 32-bit window: private flags, exact VA, aliases, fragmentation and rollback passed");
}
