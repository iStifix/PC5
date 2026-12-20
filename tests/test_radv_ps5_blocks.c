/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _DEFAULT_SOURCE
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "radv_ps5_platform.h"

#define MiB (UINT64_C(1) << 20)
#define MAX2(a,b) ((a) > (b) ? (a) : (b))
#define DIV_ROUND_UP(a,b) (((a) + (b) - 1) / (b))
#define align(a,b) (DIV_ROUND_UP(a,b) * (b))
#define align64 align
#define PS5_KERNEL_DIRECT_ALIGNMENT UINT64_C(0x10000)
static uint64_t util_next_power_of_two64(uint64_t n) { assert(n && !(n & (n-1))); return n; }
enum { PS5_KERNEL_PROT_CPU_READ = 1, PS5_KERNEL_PROT_CPU_WRITE = 2,
       PS5_KERNEL_PROT_GPU_READ = 4, PS5_KERNEL_PROT_GPU_WRITE = 8, PS5_KERNEL_MAP_FIXED = 16 };
typedef bool simple_mtx_t;
#define SIMPLE_MTX_INITIALIZER false
#define simple_mtx_init(m, type) (*(m) = false)
static void simple_mtx_lock(bool *m) { assert(!*m); *m = true; }
static void simple_mtx_unlock(bool *m) { assert(*m); *m = false; }
#include "granules.inc"
static struct radv_ps5_granules radv_ps5_window_replay;
#define sceKernelReserveVirtualRange(...) (abort(), -1)

/* No host pages needed. Every range must be unmapped once at the returned address,
 * and only real physical offsets may be released, including offset zero. */
enum fault { OK, NO_DIRECT, SPLIT_ONLY, MAP_ERROR, MAP_MOVED, QUERY_ERROR, NO_MMAP, WRONG_HINT,
             NO_GPU, PRESSURE, NO_METADATA };
static enum fault fault;
static struct mapping { void *at; size_t bytes; bool direct; } ranges[64];
static unsigned n, attempts, maps, grants;
static size_t direct, flexible, used, largest;
static int64_t sceKernelGetDirectMemorySize(void) { return 12 * 1024 * MiB; }
static int sceKernelAvailableDirectMemorySize(int64_t lo, int64_t hi, size_t alignment,
                                             int64_t *start, size_t *bytes)
{
    assert(!lo && hi == sceKernelGetDirectMemorySize() && alignment >= PS5_KERNEL_DIRECT_ALIGNMENT);
    *start = used;
    *bytes = direct < largest ? direct : largest;
    return 0;
}
static int sceKernelAllocateDirectMemory(int64_t lo, int64_t hi, size_t bytes,
                                        size_t alignment, int type, int64_t *physical)
{
    assert(!lo && hi == sceKernelGetDirectMemorySize() && type == RADV_PS5_DIRECT_TYPE);
    assert(bytes && !(bytes % RADV_PS5_PAGE_BYTES) && alignment >= PS5_KERNEL_DIRECT_ALIGNMENT && n < 64);
    attempts++;
    if (fault == NO_DIRECT || (fault == SPLIT_ONLY && attempts == 1) || bytes > direct || bytes > largest) return -1;
    *physical = n;
    ranges[n++] = (struct mapping){NULL, bytes, true};
    used += bytes;
    direct -= bytes;
    return 0;
}
static int sceKernelMapDirectMemory(void **at, size_t bytes, int prot, int flags,
                                    int64_t physical, size_t alignment)
{
    assert(prot == RADV_PS5_PROTECTION && !flags && !((uintptr_t)*at % alignment));
    assert(ranges[physical].bytes == bytes);
    if ((n == 3 || bytes == 2 * MiB) && fault == MAP_ERROR) return -1;
    if (n == 3 && fault == MAP_MOVED) *at = ranges;
    ranges[physical].at = *at;
    return 0;
}
static int sceKernelReleaseDirectMemory(int64_t physical, size_t bytes)
{
    assert(physical >= 0 && physical < n);
    struct mapping *r = &ranges[physical];
    assert(!r->at && r->direct && r->bytes == bytes);
    r->bytes = 0;
    used -= bytes;
    direct += bytes;
    return 0;
}
int sceKernelAvailableFlexibleMemorySize(size_t *bytes)
{
    *bytes = fault == PRESSURE && grants ? 95 * MiB : flexible;
    return fault == QUERY_ERROR ? -1 : 0;
}
static void *mock_mmap(void *at, size_t bytes, int prot, int flags, int fd, long offset)
{
    assert(prot == (PROT_READ | PROT_WRITE) && flags == (MAP_PRIVATE | MAP_ANON) && fd == -1 && !offset);
    assert(n < 64 && (uintptr_t)at == (n ? (uintptr_t)ranges[n-1].at + ranges[n-1].bytes : RADV_PS5_REGION_BASE));
    assert(flexible >= bytes + 96 * MiB);
    maps++;
    if (fault == NO_MMAP) return MAP_FAILED;
    if (fault == WRONG_HINT) at = ranges;
    ranges[n++] = (struct mapping){at, bytes, false};
    flexible -= bytes;
    return at;
}
static int sceKernelMprotect(void *at, size_t bytes, int prot)
{
    assert(prot == RADV_PS5_PROTECTION && at != ranges && ranges[n-1].at == at && ranges[n-1].bytes == bytes);
    grants++;
    return fault == NO_GPU ? -1 : 0;
}
static int sceKernelMunmap(void *at, size_t bytes)
{
    unsigned i = 0;
    while (i < n && ranges[i].at != at) i++;
    assert(at && i < n && ranges[i].bytes == bytes);
    ranges[i].at = NULL;
    if (!ranges[i].direct) {
        flexible += bytes;
        ranges[i].bytes = 0;
    }
    return 0;
}
#define mmap mock_mmap
#define malloc(bytes) (fault == NO_METADATA ? NULL : malloc(bytes))
#include "blocks.inc"
#undef malloc
#undef mmap

static void check_bytes(size_t bytes, size_t pool, size_t avail, enum fault fail, bool success,
                        unsigned expect_mmap, unsigned expect_gpu, size_t expected_flex)
{
    struct radv_ps5_memory mem = {0};
    n = attempts = maps = grants = 0;
    fault = fail;
    direct = pool;
    flexible = avail;
    /* With 16 MiB fragments, all 32 direct slots are occupied before the tail. */
    largest = pool == 512 * MiB ? 16 * MiB : 274 * MiB;
    assert(radv_ps5_memory_alloc(bytes, PS5_KERNEL_DIRECT_ALIGNMENT, false, &mem) == success);
    assert(attempts && maps == expect_mmap && grants == expect_gpu);
    if (success) {
        assert(mem.bytes == bytes && (uintptr_t)mem.cpu == RADV_PS5_REGION_BASE);
        assert(mem.granules == DIV_ROUND_UP(bytes, RADV_PS5_LARGE_BYTES));
        if (n == 1 && ranges[0].direct) {
            assert(!mem.blocks && mem.physical == 0 && attempts == 1 && !expected_flex);
        } else {
            assert(mem.block_count == n && mem.physical == -1);
            if (bytes == expected_flex) assert(n == 1 && !ranges[0].direct);
        }
        uintptr_t next = RADV_PS5_REGION_BASE;
        for (unsigned i = 0; i < n; i++) {
            assert((uintptr_t)ranges[i].at == next);
            if (mem.blocks) {
                assert(mem.blocks[i].end == next - RADV_PS5_REGION_BASE + ranges[i].bytes);
                assert(mem.blocks[i].physical == (ranges[i].direct ? (int64_t)i : -1));
            }
            next += ranges[i].bytes;
        }
        assert(next == RADV_PS5_REGION_BASE + mem.bytes);
        assert(radv_ps5_flex_bytes == expected_flex && flexible == avail - expected_flex);
        if (pool == 512 * MiB) {
            /* Even if libc releases more memory, two live buffers share the cap. */
            struct radv_ps5_memory second = {0};
            direct += 16 * MiB;
            flexible += 64 * MiB;
            assert(!radv_ps5_memory_alloc_blocks(48 * MiB, 2 * MiB, &second));
            assert(maps == 1 && direct == 16 * MiB && flexible == 160 * MiB);
            direct -= 16 * MiB;
            flexible -= 64 * MiB;
        }
        radv_ps5_memory_free(&mem);
    }
    assert(!mem.cpu && !mem.blocks && !used && !radv_ps5_flex_bytes && !radv_ps5_flex_lock);
    assert(direct == pool && flexible == avail);
    for (unsigned i = 0; i < n; i++) assert(!ranges[i].bytes && !ranges[i].at);
    assert(radv_ps5_granules_free(&radv_ps5_region, 0, radv_ps5_region.count));
}

static void check(unsigned request, unsigned pool, unsigned avail, enum fault fail, bool success,
                  unsigned expect_mmap, unsigned expect_gpu)
{
    check_bytes(request * MiB, pool * MiB, avail * MiB, fail, success,
                expect_mmap, expect_gpu, (request - pool) * MiB);
}

int main(void)
{
    assert(radv_ps5_granules_init(&radv_ps5_region, RADV_PS5_REGION_BASE, 1024 * MiB, 2 * MiB));
    struct radv_ps5_memory mem = {0};
    flexible = 256 * MiB;
    assert(!radv_ps5_memory_alloc_blocks(0, 2 * MiB, &mem));
    assert(!radv_ps5_memory_alloc_blocks(UINT64_MAX, 2 * MiB, &mem));
    assert(!radv_ps5_memory_alloc(65536, 65536, true, &mem)); /* 32-bit address window stays direct. */
    assert(!mem.cpu && !maps && !grants);

    /* A 2.5 MiB request after direct exhaustion, then one smaller than a granule. */
    check_bytes(2621440, 0, 196 * MiB, OK, true, 1, 1, 2621440);
    check_bytes(2621440, 2 * MiB, 196 * MiB, OK, true, 1, 1, 524288);
    check_bytes(2621440, 2621440, 196 * MiB, SPLIT_ONLY, true, 0, 0, 0);
    check_bytes(2621440, 2 * MiB, 196 * MiB, MAP_ERROR, false, 0, 0, 0);
    check_bytes(65536, 0, 96 * MiB + 65536, OK, true, 1, 1, 65536);
    check_bytes(65536, 0, 96 * MiB + 65535, OK, false, 0, 0, 0);
    check_bytes(65536, 65536, 196 * MiB, OK, true, 0, 0, 0);
    check_bytes(8 * MiB, 8 * MiB, 196 * MiB, NO_DIRECT, true, 1, 1, 8 * MiB);
    check_bytes(8 * MiB, MiB, 196 * MiB, OK, true, 1, 1, 8 * MiB);
    check_bytes(128 * MiB + RADV_PS5_PAGE_BYTES, 0, 300 * MiB, OK, false, 0, 0, 0);
    check(128,   0, 224, OK, true, 1, 1);
    check( 64,   0, 196, NO_METADATA, false, 1, 1);
    check(  2,   0, 196, NO_GPU, false, 1, 1);
    check(  2,   0, 196, WRONG_HINT, false, 1, 0);
    check( 32,  30, 196, OK, true, 1, 1);
    check( 30,  20, 196, OK, true, 1, 1);
    check(640, 640,   0, OK, true, 0, 0);
    check(640, 550, 196, OK, true, 1, 1);
    check(640, 512, 224, OK, true, 1, 1);  /* At the cap and exactly 96 MiB left. */
    check(640, 510, 300, OK, false, 0, 0);
    check(640, 550, 185, OK, false, 0, 0);
    check(640, 550,  32, OK, false, 0, 0);
    check(640, 640, 196, MAP_ERROR, false, 0, 0);
    check(640, 640, 196, MAP_MOVED, false, 0, 0);
    check(640, 550, 196, QUERY_ERROR, false, 0, 0);
    check(640, 550, 196, NO_MMAP, false, 1, 0);
    check(640, 550, 196, WRONG_HINT, false, 1, 0);
    check(640, 550, 196, NO_GPU, false, 1, 1);
    check(640, 550, 196, PRESSURE, false, 1, 1);
    check(640, 550, 196, NO_METADATA, false, 1, 1);
    free(radv_ps5_region.used);
    puts("RADV PS5 buffers: direct, split, flexible, reserve and rollback passed");
    return 0;
}
