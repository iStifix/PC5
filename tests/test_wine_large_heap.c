/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

typedef size_t SIZE_T;
typedef uint32_t DWORD, ULONG;
typedef int NTSTATUS;
#define _WIN64
struct block { uint32_t type, flags; };
struct list { struct list *next, *prev; };
struct heap { ULONG flags; struct list large_list; };
enum {
    HEAP_GROWABLE = 1, HEAP_ZERO_MEMORY = 2, HEAP_FREE_CHECKING_ENABLED = 4,
    MEM_RESERVE = 1, MEM_COMMIT, MEM_DECOMMIT, MEM_RELEASE, REGION_ALIGN = 65536,
    STATUS_SUCCESS = 0, STATUS_NO_MEMORY = -1, VER_PLATFORM_WIN32_WINDOWS = 1,
    BLOCK_TYPE_LARGE = 42, BLOCK_FLAG_LARGE = 0x100, BLOCK_FILL_USED = 0xbaadf00du
};
static struct { int OSPlatformId; } peb;
static struct { typeof(peb) *Peb; } teb = {&peb};
#define NtCurrentTeb() (&teb)
#define NtCurrentProcess() 0
#define WARN(...) ((void)0)
#define ROUND_SIZE(n, mask) (((n) + (mask)) & ~(SIZE_T)(mask))
#define max(a,b) ((a)>(b)?(a):(b))
#define min(a,b) ((a)<(b)?(a):(b))
#define CONTAINING_RECORD(p,t,f) ((t *)((char *)(p) - offsetof(t,f)))
#define BLOCK_USER_FLAGS(x) ((x) & 0x80)
#define get_protection_type(x) ((x) & 0x40)
#define block_set_type(b,t) ((b)->type=(t))
#define block_set_flags(b,m,f) ((b)->flags=(f))
#define block_set_base(b,a) ((void)0)
#define block_set_size(b,s) ((void)0)
#define heap_lock(h,f) ((void)0)
#define heap_unlock(h,f) ((void)0)
#define list_add_tail(h,e) ((h)->prev = (e))
#define valgrind_make_writable(...) ((void)0)
#define valgrind_make_noaccess(...) ((void)0)
#define valgrind_notify_resize(...) ((void)0)

static char *base;
static size_t reserved, resident;
static int fail, releases;
static NTSTATUS NtAllocateVirtualMemory(int proc, void **addr, int bits, size_t *n, int mode, ULONG prot)
{
    assert(!proc && !bits && prot == 0x40 && *n && !(*n % 16384));
    if (mode == MEM_RESERVE) {
        assert(!base && !*addr && !(*n % REGION_ALIGN));
        base = mmap(NULL, *n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        assert(base != MAP_FAILED);
        *addr = base;
        reserved = *n;
        return 0;
    }
    assert(mode == MEM_COMMIT && *addr == base + resident && *n <= reserved - resident);
    if (fail == mode) return -1;
    assert(!mprotect(*addr, *n, PROT_READ | PROT_WRITE));
    resident += *n;
    return 0;
}
static NTSTATUS NtFreeVirtualMemory(int proc, void **addr, size_t *n, int mode)
{
    assert(!proc);
    if (mode == MEM_RELEASE) {
        assert(*addr == base && !*n && !munmap(base, reserved));
        base = NULL;
        reserved = resident = 0;
        ++releases;
        return 0;
    }
    assert(mode == MEM_DECOMMIT && *n && !(*n % 16384) && *n < resident);
    assert(*addr == base + resident - *n);
    if (fail == mode) return -1;
    assert(!mprotect(*addr, *n, PROT_NONE));
    assert(!madvise(*addr, *n, MADV_DONTNEED));
    resident -= *n;
    return 0;
}
#include "large.inc"
_Static_assert(sizeof(ARENA_LARGE) == 64 && offsetof(ARENA_LARGE, block) == 56, "Win64 layout");
_Static_assert(offsetof(ARENA_LARGE, user_value) == 48, "user value offset");

int main(void)
{
    const SIZE_T big = 8u << 20, small = 1u << 20;
    struct heap heap = {.flags = HEAP_GROWABLE | 0xc0};
    void *p = NULL, *out = NULL;
    size_t old, zero = 0;
    assert(!large_commit_size(SIZE_MAX, 8) && !large_commit_size(8, SIZE_MAX));
    for (size_t i = 0; i < REGION_ALIGN; ++i) {
        size_t n = big + i, span = large_commit_size(n, n + 64);
        assert(span >= sizeof(ARENA_LARGE) + n + 4096 && !(span % 16384));
        assert(span <= ROUND_SIZE(sizeof(ARENA_LARGE) + n + 4096, REGION_ALIGN - 1));
    }
    fail = MEM_COMMIT;
    assert(heap_allocate_large(&heap, heap.flags, big + 64, big, &p) == STATUS_NO_MEMORY);
    assert(!base && !p && releases == 1);
    fail = 0;
    assert(!heap_allocate_large(&heap, heap.flags, big + 64, big, &p));
    ARENA_LARGE *a = (void *)base;
    assert(p == a + 1 && resident == big + 16384 && reserved == big + REGION_ALIGN);
    assert(a->committed == resident && a->data_size == big && a->block.flags == 0x180);
    assert(heap.large_list.prev == &a->entry);
    a->user_value = &heap;
    memset(p, 0x5a, big + 4096);
    fail = MEM_DECOMMIT;
    assert(!heap_resize_large(&heap, heap.flags, &a->block, small + 64, small, &old, &out));
    assert(old == big && out == p && a->committed == resident && resident == big + 16384);
    fail = 0;
    assert(!heap_resize_large(&heap, heap.flags, &a->block, small + 64, small, &old, &out));
    assert(resident == small + 16384 && a->committed == resident && a->user_value == &heap);
    assert(((char *)p)[small + 4095] == 0x5a);
    fail = MEM_COMMIT;
    out = NULL;
    assert(heap_resize_large(&heap, heap.flags, &a->block, big + 64, big, &old, &out) == STATUS_NO_MEMORY);
    assert(!out && old == small && a->data_size == small && a->committed == resident);
    fail = 0;
    assert(!heap_resize_large(&heap, HEAP_ZERO_MEMORY, &a->block, big + 64, big, &old, &out));
    assert(resident == big + 16384 && out == p && a->user_value == &heap);
    for (size_t i = 0; i < big; ++i) assert(((char *)p)[i] == (i < small ? 0x5a : 0));
    assert(!heap_resize_large(&heap, HEAP_FREE_CHECKING_ENABLED, &a->block,
                              a->block_size, reserved - sizeof(*a), &old, &out));
    assert(resident == reserved && ((DWORD *)p)[big / 4] == BLOCK_FILL_USED);
    assert(heap_resize_large(&heap, heap.flags, &a->block, reserved, reserved, &old, &out) == STATUS_NO_MEMORY);
    assert(!NtFreeVirtualMemory(0, (void **)&base, &zero, MEM_RELEASE));
    puts("Wine large heap passed 65536 sizes, reserve cleanup, shrink, failed regrow, debug fill and user data");
}
