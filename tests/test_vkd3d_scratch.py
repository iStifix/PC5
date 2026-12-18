#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check VKD3D scratch transfer, lock contention and retry decisions."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    src = Path(sys.argv[1]) / "libs/vkd3d"
    mem = (src / "memory.c").read_text()
    start = mem.index("static __attribute__((noinline)) VkDeviceSize vkd3d_pc5_trim_idle_scratch(")
    trim = mem[start:mem.index("\n}", start) + 2]
    start = mem.index("if (hr == E_OUTOFMEMORY && memory_requirements.size >= VKD3D_PC5_LARGE_BYTES")
    retry = mem[start:mem.index(";", start) + 1]
    program = FIXTURE.replace("@TRIM@", trim).replace("@RETRY@", retry)
    with tempfile.TemporaryDirectory(prefix="pc5-vkd3d-scratch-") as folder:
        exe = Path(folder) / "test"
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        for variant in ([], ["-D_WIN32"]):
            subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            *flags, *variant, "-UNDEBUG", "-x", "c", "-", "-o", exe],
                           input=program, text=True, check=True)
            subprocess.run([exe], check=True, timeout=10)


FIXTURE = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define VKD3D_PC5_LARGE_BYTES (128ull << 20)
#define VKD3D_SCRATCH_POOL_KIND_COUNT 3
#define VKD3D_ALLOCATION_FLAG_INTERNAL_SCRATCH 64
#define VK_NULL_HANDLE 0
#define E_OUTOFMEMORY (-1)
typedef uint64_t VkDeviceSize;
struct vkd3d_memory_allocation {
    struct { unsigned vk_memory, size; } device_allocation;
    unsigned flags, chunk, clear_semaphore_value;
};
struct vkd3d_scratch_buffer { struct vkd3d_memory_allocation allocation; };
struct d3d12_device_scratch_pool {
    struct vkd3d_scratch_buffer scratch_buffers[128];
    size_t scratch_buffer_count;
};
struct d3d12_device {
    struct { unsigned lock; } mutex;
    struct d3d12_device_scratch_pool scratch_pools[3];
    int memory_allocator;
};
static unsigned locks, retries, freed, reported, next_id, replenish;
static unsigned seen[512];
static int acquire(unsigned *lock) {
    ++locks;
    if (*lock) return 0;
    return *lock = 1;
}
#define TryAcquireSRWLockExclusive(p) acquire(p)
#define pthread_mutex_trylock(m) (!acquire(&(m)->lock))
#define pthread_mutex_unlock(m) do { assert((m)->lock); (m)->lock = 0; } while (0)
#define vkd3d_allocate_device_memory(...) (++retries, 0)
static void vkd3d_pc5_large_memory(const char *kind, VkDeviceSize size, int m, int t, int f, int s) {
    assert(!strcmp(kind, "scratch_return") && !m && !t && !f && !s);
    reported += size;
}
static void push(struct d3d12_device *d, unsigned kind) {
    struct d3d12_device_scratch_pool *p = &d->scratch_pools[kind];
    assert(p->scratch_buffer_count < 128);
    p->scratch_buffers[p->scratch_buffer_count++].allocation =
        (struct vkd3d_memory_allocation){{++next_id, 1u << 20}, 64, 0, 0};
}
static void vkd3d_free_memory(struct d3d12_device *d, int *allocator, struct vkd3d_memory_allocation *a) {
    assert(!d->mutex.lock && allocator == &d->memory_allocator);
    assert(a->flags == 64 && !a->chunk && !a->clear_semaphore_value);
    assert(a->device_allocation.vk_memory && !seen[a->device_allocation.vk_memory]++);
    ++freed;
    if (replenish) push(d, 0);
}
@TRIM@
static int request(struct d3d12_device *device, int hr, VkDeviceSize bytes, unsigned flags, int external) {
    struct { VkDeviceSize size; } memory_requirements = {bytes};
    struct req { unsigned flags; int pNext; } input = {flags, external}, *info = &input;
    @RETRY@
    return hr;
}
int main(void) {
    struct d3d12_device d = {0};
    const VkDeviceSize size = VKD3D_PC5_LARGE_BYTES;
    for (unsigned i = 0; i < 6; ++i) push(&d, 0);
    struct vkd3d_scratch_buffer *b = d.scratch_pools[0].scratch_buffers;
    b[0].allocation.chunk = 1;
    b[2].allocation.clear_semaphore_value = 1;
    b[4].allocation.flags = 0;
    b[5].allocation.device_allocation.vk_memory = 0;
    assert(request(&d, 0, size, 0, 0) == 0);
    assert(request(&d, -2, size, 0, 0) == -2);
    assert(request(&d, -1, size-1, 0, 0) == -1);
    assert(request(&d, -1, size, 64, 0) == -1);
    assert(request(&d, -1, size, 0, 1) == -1 && !locks);
    d.mutex.lock = 1;
    assert(request(&d, -1, size, 0, 0) == -1 && d.mutex.lock && locks == 1 && !freed && !retries);
    d.mutex.lock = 0;
    assert(request(&d, -1, size, 0, 0) == 0 && retries == 1 && freed == 2);
    assert(seen[2] && seen[4] && d.scratch_pools[0].scratch_buffer_count == 4);
    assert(request(&d, -1, size, 0, 0) == -1 && retries == 1 && freed == 2);
    for (unsigned i = 0; i < 128; ++i) push(&d, 1);
    for (unsigned i = 0; i < 32; ++i) push(&d, 2);
    assert(request(&d, -1, size, 0, 0) == 0 && retries == 2 && freed == 162);
    assert(!d.scratch_pools[1].scratch_buffer_count && !d.scratch_pools[2].scratch_buffer_count);
    for (unsigned i = 0; i < 16; ++i) push(&d, 0);
    replenish = 1;
    locks = 0;
    assert(request(&d, -1, size, 0, 0) == 0 && locks == 12 && freed == 354 && retries == 3);
    assert(d.scratch_pools[0].scratch_buffer_count == 20 && !d.mutex.lock && reported == freed << 20);
    puts("VKD3D scratch: contention, ownership, pending clear, bounded work and retry passed");
}
"""


if __name__ == "__main__":
    main()
