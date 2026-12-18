/* SPDX-License-Identifier: GPL-3.0-or-later
 * cc -O2 -pthread -I"$PW/wine/ps5" tests/test_wine_heap_classes.c -o heap-classes
 * Run once per mode, passing 'fixed', 'mixed' or no arguments.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pw_wine_heap.c"

static void measure(int mixed)
{
    enum { ITEMS = 8192 };
    unsigned char *items[ITEMS];
    unsigned seed = 27;
    size_t total = 0;
    PwWineHeapStats s;
    for (unsigned i = 0; i < ITEMS; ++i) {
        seed = seed * 1664525u + 1013904223u;
        size_t bytes = mixed ? seed % 65499 + 1 : 32768;
        items[i] = pw_wine_heap_malloc(bytes);
        assert(items[i] && !((uintptr_t)items[i] & 15));
        assert(pw_wine_heap_usable_size(items[i]) >= bytes);
        items[i][0] = (unsigned char)i;
        total += bytes;
    }
    pw_wine_heap_stats(&s);
    assert(s.live_bytes == total);
    printf("Wine internal heap %s live=%zu KiB mapped=%zu KiB\n",
           mixed ? "mixed" : "fixed", total >> 10, (size_t)(s.mapped_bytes >> 10));
    if (CLASSES == 40) assert(s.mapped_bytes <= (size_t)(mixed ? 283 : 328) << 20);
    for (unsigned i = 0; i < ITEMS; ++i) {
        assert(items[i][0] == (unsigned char)i);
        pw_wine_heap_free(items[i]);
    }
    pw_wine_heap_stats(&s);
    assert(!s.live_bytes && s.allocations == s.frees);
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        measure(!strcmp(argv[1], "mixed"));
        return 0;
    }
    unsigned previous = 0;
    for (size_t bytes = 0; bytes <= 65536 - HEADER; ++bytes) {
        unsigned index = class_for(bytes);
        assert(index < CLASSES && index >= previous);
        assert(class_bytes(index) >= bytes + HEADER && !(class_bytes(index) % 16));
        assert(index == 0 || class_bytes(index - 1) < bytes + HEADER);
        if (bytes + HEADER > 128) assert(4 * class_bytes(index) <= 5 * (bytes + HEADER));
        unsigned char *p = pw_wine_heap_malloc(bytes);
        assert(p && pw_wine_heap_usable_size(p) == class_bytes(index) - HEADER);
        if (bytes) p[bytes - 1] = 1;
        pw_wine_heap_free(p);
        previous = index;
    }
    assert(previous == CLASSES - 1);
    unsigned char *p = pw_wine_heap_malloc(70000);
    assert(p);
    memset(p, 0x57, 70000);
    const size_t capacity = pw_wine_heap_usable_size(p);
    PwWineHeapStats before, after;
    pw_wine_heap_stats(&before);
    assert(pw_wine_heap_realloc(p, capacity) == p);
    assert(pw_wine_heap_realloc(p, 69000) == p);
    assert(!pw_wine_heap_realloc(p, SIZE_MAX));
    pw_wine_heap_stats(&after);
    assert(after.live_bytes == 69000 && after.mapped_bytes == before.mapped_bytes);
    assert(after.allocations == before.allocations && after.frees == before.frees);
    unsigned char *moved = pw_wine_heap_realloc(p, capacity + 1);
    assert(moved && moved != p);
    for (unsigned i = 0; i < 69000; ++i) assert(moved[i] == 0x57);
    pw_wine_heap_free(moved);
    pw_wine_heap_stats(&after);
    assert(!after.live_bytes && !after.large_live);
    puts("Wine internal heap covered every small class and same-page realloc");
    return 0;
}
