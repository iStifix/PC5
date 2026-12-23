/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Check the PS5 cursor's allocation ownership before the first display. */
#include <assert.h>
#include <stdint.h>
#include <string.h>

enum { BYTES = 65536, PIXELS = 4096 };
static uint32_t pages[BYTES / 4], image[PIXELS];
static int allocations, maps, releases, displays;
static size_t sceKernelGetDirectMemorySize(void) { return (size_t)12 << 30; }
static int sceKernelAllocateDirectMemory(int64_t lo, int64_t hi, size_t n, size_t alignment,
                                         int type, int64_t *offset)
{
    assert(!lo && hi == (INT64_C(12) << 30) && n == BYTES && alignment == n && type == 3);
    *offset = INT64_C(9) << 30;
    return ++allocations == 1 ? -1 : 0;
}
static int sceKernelMapDirectMemory(void **out, size_t n, int prot, int flags, int64_t offset, size_t align)
{
    assert(!*out && n == BYTES && prot == 0x33 && !flags && offset == (INT64_C(9) << 30) && align == n);
    if (++maps == 1) return -1;
    *out = pages;
    return 0;
}
static int sceKernelReleaseDirectMemory(int64_t offset, size_t n)
{
    assert(offset == (INT64_C(9) << 30) && n == BYTES);
    ++releases;
    return 0;
}
static int display(const void *p)
{
    assert(p == pages + (displays % 2) * PIXELS && !memcmp(p, image, sizeof(image)));
    ++displays;
    return 0;
}
#define _mm_clflush(p) ((void)(p))
#define _mm_mfence() ((void)0)
#define sceVideoOutCursorDisable(v, i) ((void)(v))
#define sceVideoOutCursorSetImageAddress(v, i, p) display(p)
#define sceVideoOutCursorEnable(v, i, p) display(p)
#define sceVideoOutCursorSetPosition(v, i, x, y) ((void)(x), (void)(y), 0)
#include "cursor.inc"

int main(void)
{
    assert(cursor(1, image, 0, 0) == -1 && !maps && !releases);
    cursor_failed = 0;
    assert(cursor(1, image, 0, 0) == -1 && maps == 1 && releases == 1);
    assert(cursor(1, image, 0, 0) == -1 && allocations == 2 && releases == 1);
    cursor_failed = 0;
    for (unsigned i = 0; i < 5; ++i) {
        image[PIXELS - 1] = i + 1;
        assert(!cursor(1, image, 0, 0));
    }
    assert(!cursor(1, NULL, 0, 0));
    assert(allocations == 3 && maps == 2 && displays == 5 && releases == 1);
}
