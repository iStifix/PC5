/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#include "radv_ps5_platform.h"

#define MIN2(a,b) ((a) < (b) ? (a) : (b))
#define RADV_PS5_PROTECTION 0x33
#define PS5_KERNEL_MAP_FIXED 16
#define P RADV_PS5_PAGE_BYTES
#define VA ((uintptr_t)UINT64_C(0x41b8c00000))
enum { BLOCKS = 32768 };
#define POOL (2 * BLOCKS * P)

/* Keep the observed 64 KiB tile address out of the host's address space.
 * Translate it to a private test arena. Its second tile catches misplaced maps. */
static int fd;
static uint8_t *arena, *direct;
static unsigned calls, deny, move, mapped, dropped, misplaced;
static int sceKernelMapDirectMemory(void **at, size_t bytes, int prot, int flags,
                                    int64_t physical, size_t alignment)
{
    uintptr_t offset = (uintptr_t)*at - VA;
    assert(prot == RADV_PS5_PROTECTION && flags == PS5_KERNEL_MAP_FIXED && alignment == P);
    assert(offset == mapped && bytes && !((offset | bytes) % P) && bytes <= 4 * P - offset);
    assert(physical >= 0 && !(physical % P) && (uint64_t)physical <= POOL - bytes);
    if (++calls == deny) return (int32_t)0x8002000c;
    if (calls == move) {
        offset = 4 * P;
        *at = (void *)(VA + offset);
        misplaced = bytes;
    } else {
        mapped += bytes;
    }
    assert(mmap(arena + offset, bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED,
                fd, physical) == arena + offset);
    return 0;
}

static int sceKernelMunmap(void *at, size_t bytes)
{
    const uintptr_t offset = (uintptr_t)at - VA;
    if (offset == 4 * P) {
        assert(bytes && bytes == misplaced);
        misplaced = 0;
    } else {
        assert(!offset && bytes && bytes == mapped && !dropped);
        dropped = bytes;
        mapped = 0;
    }
    assert(mmap(arena + offset, bytes, PROT_NONE, MAP_ANONYMOUS | MAP_PRIVATE | MAP_FIXED,
                -1, 0) == arena + offset);
    return 0;
}

#include "sparse.inc"

static void bind_ok(const struct radv_ps5_memory *m, uint64_t offset, unsigned n, unsigned pieces,
                    const unsigned pages[])
{
    calls = mapped = dropped = 0;
    assert(radv_ps5_vrange_bind((void *)VA, n * P, m, offset));
    assert(calls == pieces && mapped == n * P && !dropped && !misplaced);
    for (unsigned i = 0; i < n; ++i) {
        uint8_t *src = direct + pages[i] * P, *dst = arena + i * P;
        src[0] = (uint8_t)(i + 1);
        assert(dst[0] == src[0]);
        dst[P - 1] = (uint8_t)(i + 17);
        assert(src[P - 1] == dst[P - 1]);
    }
}

static void failed_map(const struct radv_ps5_memory *m, unsigned fail_at, bool moved, unsigned prefix)
{
    calls = mapped = dropped = 0;
    deny = moved ? 0 : fail_at;
    move = moved ? fail_at : 0;
    assert(!radv_ps5_vrange_bind((void *)VA, 4 * P, m, 4 * P));
    assert(calls == fail_at && !mapped && !misplaced && dropped == prefix);
    deny = move = 0;
}

int main(void)
{
    fd = memfd_create("ps5-sparse", 0);
    assert(fd >= 0 && !ftruncate(fd, POOL));
    direct = mmap(NULL, POOL, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    arena = mmap(NULL, 8 * P, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(direct != MAP_FAILED && arena != MAP_FAILED);

    struct radv_ps5_block blocks[] = {{0, 5 * P}, {32 * P, 7 * P}, {64 * P, 12 * P}};
    struct radv_ps5_memory m = {.physical = 0, .bytes = 12 * P};
    bind_ok(&m, P, 4, 1, (unsigned[]){1, 2, 3, 4});
    /* A 64 KiB bind at the observed VA. The specific split is synthetic. */
    struct radv_ps5_block split[] = {{0x300000, 4 << 20}, {0x2000000, 16 << 20}};
    struct radv_ps5_memory heap = {.physical = -1, .bytes = 16 << 20, .blocks = split, .block_count = 2};
    bind_ok(&heap, 0, 4, 1, (unsigned[]){192, 193, 194, 195});
    m.physical = -1;
    calls = 0;
    assert(!radv_ps5_vrange_bind((void *)VA, P, &m, 0) && !calls);
    m.blocks = blocks;
    m.block_count = 3;
    bind_ok(&m, P, 4, 1, (unsigned[]){1, 2, 3, 4});
    bind_ok(&m, 5 * P, 2, 1, (unsigned[]){32, 33});
    bind_ok(&m, 8 * P, 4, 1, (unsigned[]){65, 66, 67, 68});
    bind_ok(&m, 4 * P, 4, 3, (unsigned[]){4, 32, 33, 64});

    /* Every invalid request must leave the last binding intact. */
    calls = 0;
    assert(!radv_ps5_vrange_bind((void *)VA, 0, &m, 0));
    assert(!radv_ps5_vrange_bind((void *)(VA + 1), P, &m, 0));
    assert(!radv_ps5_vrange_bind((void *)VA, P - 1, &m, 0));
    assert(!radv_ps5_vrange_bind((void *)VA, P, &m, 1));
    assert(!radv_ps5_vrange_bind((void *)VA, P, &m, 13 * P));
    assert(!radv_ps5_vrange_bind((void *)VA, 2 * P, &m, 11 * P));
    assert(!radv_ps5_vrange_bind((void *)VA, UINT64_MAX - P + 1, &m, P));
    assert(!radv_ps5_vrange_bind((void *)(UINTPTR_MAX - P + 1), P, &m, 0));
    m.block_count = 2;
    assert(!radv_ps5_vrange_bind((void *)VA, 4 * P, &m, 4 * P));
    m.block_count = 3;
    blocks[2].physical = INT64_MAX - P + 1;
    assert(!radv_ps5_vrange_bind((void *)VA, 4 * P, &m, 4 * P));
    blocks[2].physical = -1;
    assert(!radv_ps5_vrange_bind((void *)VA, 4 * P, &m, 4 * P));
    assert(!calls && !dropped && mapped == 4 * P);
    direct[64 * P] = 0x42;
    assert(arena[3 * P] == 0x42);
    bind_ok(&m, 5 * P, 2, 1, (unsigned[]){32, 33});
    blocks[2].physical = 64 * P;

    failed_map(&m, 1, false, 0);
    failed_map(&m, 2, false, P);
    failed_map(&m, 3, false, 3 * P);
    failed_map(&m, 2, true, P);
    bind_ok(&m, 4 * P, 4, 3, (unsigned[]){4, 32, 33, 64});

    /* A tile at the far end of a maximally fragmented allocation. */
    m.block_count = BLOCKS;
    m.bytes = BLOCKS * P;
    m.blocks = calloc(BLOCKS, sizeof(*m.blocks));
    assert(m.blocks);
    for (unsigned i = 0; i < BLOCKS; ++i)
        m.blocks[i] = (struct radv_ps5_block){.physical = 2 * i * P, .end = (i + 1) * P};
    bind_ok(&m, m.bytes - 4 * P, 4, 4, (unsigned[]){65528, 65530, 65532, 65534});
    free(m.blocks);
    assert(!munmap(arena, 8 * P) && !munmap(direct, POOL) && !close(fd));
    puts("RADV sparse: direct and split aliases, bounds, flexible suffix, map errors and 32768 blocks passed");
}
