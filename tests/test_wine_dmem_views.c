/* SPDX-License-Identifier: GPL-3.0-or-later
 * cc -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections -I"$PW/wine/ps5" \
 *    tests/test_wine_dmem_views.c "$PW/wine/ps5/pw_wine_dmem.c" -o /tmp/dmem-views
 * /tmp/dmem-views
 */
#define _GNU_SOURCE
#include <assert.h>
#include "pw_wine_dmem_ps5.c"

/* One file represents physical direct memory. Aliases created by the adapter
 * share real pages. Use the production run table and VM mapping code. */
static int physical, released;
static int64_t next = 4 * PAGE;
int sceKernelReserveVirtualRange(void **p, size_t bytes, int flags, size_t alignment)
{
    assert(alignment == PAGE && (flags & KERNEL_FIXED));
    return mmap(*p, bytes, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) != *p;
}
int sceKernelAllocateMainDirectMemory(size_t bytes, size_t alignment, int type, int64_t *offset)
{
    assert(alignment == PAGE && type == MEMORY_TYPE);
    *offset = next;
    next += bytes;
    return 0;
}
int sceKernelMapDirectMemory(void **p, size_t bytes, int prot, int flags, int64_t offset, size_t alignment)
{
    assert(alignment == PAGE);
    *p = mmap(*p, bytes, prot, MAP_SHARED | ((flags & KERNEL_FIXED) ? MAP_FIXED : 0), physical, offset);
    return *p == MAP_FAILED;
}
int sceKernelMprotect(const void *p, size_t bytes, int prot)
{
    return mprotect((void *)p, bytes, prot);
}
int sceKernelMunmap(void *p, size_t bytes) { return munmap(p, bytes); }
int sceKernelReleaseDirectMemory(int64_t offset, size_t bytes)
{
    assert(offset >= 4 * PAGE);
    released += bytes;
    return 0;
}
size_t sceKernelGetDirectMemorySize(void) { return 16 * PAGE; }
int sceKernelAvailableDirectMemorySize(int64_t start, int64_t end, size_t alignment,
                                      int64_t *address, size_t *bytes)
{
    (void)start; (void)end; (void)alignment; (void)address; (void)bytes;
    return -1;
}

int main(void)
{
    FILE *desc = tmpfile(), *pool = tmpfile();
    struct ps5_dmem_shm_header hdr = {PS5_DMEM_SHM_MAGIC, PAGE, 2 * PAGE, 2 * PAGE};
    int fd, rw = PROT_READ | PROT_WRITE;
    unsigned char *raw, *shared, *copy, *alias;
    assert(desc && pool);
    fd = fileno(desc);
    physical = fileno(pool);
    assert(!ftruncate(physical, 16 * PAGE));
    assert(pwrite(fd, &hdr, sizeof(hdr), 0) == sizeof(hdr));
    raw = mmap(NULL, 6 * PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(raw != MAP_FAILED);
    shared = (void *)page_down(raw + PAGE);
    copy = shared + 2 * PAGE;
    alias = copy + PAGE;
    assert(!pw_wine_dmem_init(&dmem, &ops, runs, RUNS, 1));
    assert(!pw_wine_dmem_add_region(&dmem, (uintptr_t)shared, 4 * PAGE, 1));
    state = 1;

    assert(__wine_ps5_mmap(shared, 2 * PAGE, rw, MAP_SHARED | MAP_FIXED, fd, 0) == shared);
    memset(shared, 0x51, PAGE);
    memset(shared + PAGE, 0xa3, PAGE);
    assert(__wine_ps5_mmap(copy, PAGE, rw, MAP_PRIVATE | MAP_FIXED, fd, PAGE) == copy);
    assert(!memcmp(copy, shared + PAGE, PAGE));
    ((volatile unsigned char *)copy)[0] = 0xb2;
    assert(((volatile unsigned char *)shared)[PAGE] == 0xa3);
    assert(pw_wine_dmem_backed(&dmem, (uintptr_t)copy, PAGE) == PAGE);
    assert(__wine_ps5_mmap(alias, PAGE, rw, MAP_SHARED | MAP_FIXED, fd, PAGE) == alias);
    ((volatile unsigned char *)alias)[0] = 0x98;
    assert(((volatile unsigned char *)shared)[PAGE] == 0x98 && copy[0] == 0xb2);
    assert(__wine_ps5_mmap(copy, PAGE, PROT_READ, MAP_PRIVATE | MAP_FIXED, fd, 0) == copy);
    assert(copy[0] == 0x51 && released == PAGE);
    assert(__wine_ps5_mmap(copy, PAGE, rw, MAP_FIXED, fd, 0) == MAP_FAILED && errno == EINVAL);
    assert(__wine_ps5_mmap(copy, PAGE, rw, MAP_PRIVATE | MAP_SHARED | MAP_FIXED, fd, 0)
           == MAP_FAILED && errno == EINVAL);
    assert(__wine_ps5_mmap(copy, PAGE, rw, MAP_PRIVATE | MAP_FIXED, fd, 2 * PAGE)
           == MAP_FAILED && errno == EINVAL);
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)shared, 4 * PAGE, 0));
    assert(released == 2 * PAGE && !dmem.run_count);
    /* Force a full table while mapping a non-contiguous shared page.
     * A failed registration must leave the two other views intact. */
    dmem.run_capacity = 2;
    assert(__wine_ps5_mmap(shared, PAGE, rw, MAP_SHARED | MAP_FIXED, fd, 0) == shared);
    assert(__wine_ps5_mmap(copy, PAGE, rw, MAP_SHARED | MAP_FIXED, fd, PAGE) == copy);
    assert(__wine_ps5_mmap(alias, PAGE, rw, MAP_SHARED | MAP_FIXED, fd, 0) == MAP_FAILED);
    assert(errno == ENOMEM && dmem.run_count == 2);
    assert(shared[0] == 0x51 && copy[0] == 0x98);
    assert(!pw_wine_dmem_replace(&dmem, (uintptr_t)shared, 4 * PAGE, 0));
    assert(!munmap(raw, 6 * PAGE));
    fclose(desc);
    fclose(pool);
    puts("Wine PS5 shared aliases and private DMEM views passed");
}
