#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise VKD3D chunk creation, allocation rollback and address assignment."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    src = (Path(sys.argv[1]) / "libs/vkd3d/memory.c").read_text()
    start = src.index("static HRESULT vkd3d_memory_chunk_create(")
    create = src[start:src.index("\n}", start) + 2]
    start = src.index("if (FAILED(hr = vkd3d_allocation_assign_gpu_address(")
    address = src[start:src.index("\n            }", start) + len("\n            }")]
    with tempfile.TemporaryDirectory(prefix="pc5-vkd3d-chunk-") as tmp:
        exe = Path(tmp) / "chunk"
        src = FIXTURE.replace("@ADDRESS@", address).replace("@CREATE@", create)
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-x", "c", "-", "-o", exe], input=src, text=True, check=True)
        subprocess.run([exe], check=True, timeout=10)


FIXTURE = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define TRACE(...) ((void)0)
#define VKD3D_CONFIG_FLAG_DEBUG_UTILS 1
#define vkd3d_set_vk_object_name(...) ((void)0)
#define FAILED(v) ((v) < 0)
typedef int HRESULT;
enum { S_OK, E_OUTOFMEMORY = -1, DXGI_ERROR_DEVICE_REMOVED = -2 };
static int vkd3d_config_flags;
static unsigned metadata, backing, attempts, fail_metadata;
static HRESULT address_result, alloc_result;
struct d3d12_device { int unused; };
struct vkd3d_memory_allocator { int unused; };
struct vkd3d_allocate_memory_info { size_t size; };
struct vkd3d_memory_allocation {
    struct { size_t size; struct { unsigned index; } cookie; } resource;
};
struct vkd3d_memory_free_range { size_t offset, length; };
struct vkd3d_memory_chunk {
    struct vkd3d_memory_allocation allocation;
    struct vkd3d_memory_free_range *free_ranges;
    size_t free_ranges_size, free_ranges_count;
    size_t live_slices, largest_free_bound;
};
static void *vkd3d_malloc(size_t n) {
    if (fail_metadata == metadata + 1) return NULL;
    ++metadata;
    return malloc(n);
}
static void vkd3d_free(void *p) {
    assert(p && metadata);
    --metadata;
    free(p);
}
static bool vkd3d_array_reserve(void **p, size_t *capacity, size_t count, size_t size) {
    assert(!*p && !*capacity && count == 2 && !backing);
    if (!(*p = vkd3d_malloc(count * size))) return false;
    *capacity = count;
    return true;
}
static HRESULT vkd3d_allocation_assign_gpu_address(struct vkd3d_memory_allocation *a,
        struct d3d12_device *d, struct vkd3d_memory_allocator *m) {
    assert(a && d && m && backing);
    return address_result;
}
static void vkd3d_memory_allocation_free(struct vkd3d_memory_allocation *a,
        struct d3d12_device *d, struct vkd3d_memory_allocator *m) {
    assert(a && d && m && backing == 1);
    --backing;
}
static HRESULT vkd3d_memory_allocation_init(struct vkd3d_memory_allocation *allocation,
        struct d3d12_device *device, struct vkd3d_memory_allocator *allocator,
        const struct vkd3d_allocate_memory_info *info) {
    HRESULT hr;
    ++attempts;
    if (FAILED(alloc_result)) return alloc_result;
    ++backing;
    allocation->resource.size = info->size;
    @ADDRESS@
    return S_OK;
}
@CREATE@
int main(void) {
    struct vkd3d_memory_allocator allocator = {0};
    struct d3d12_device device = {0};
    struct vkd3d_allocate_memory_info info = {2u << 20};
    struct vkd3d_memory_chunk *chunk = NULL;
    for (fail_metadata = 1; fail_metadata <= 2; ++fail_metadata) {
        assert(vkd3d_memory_chunk_create(&device, &allocator, &info, &chunk) == E_OUTOFMEMORY);
        assert(!chunk && !metadata && !backing && !attempts);
    }
    fail_metadata = 0;
    alloc_result = DXGI_ERROR_DEVICE_REMOVED;
    assert(vkd3d_memory_chunk_create(&device, &allocator, &info, &chunk) == DXGI_ERROR_DEVICE_REMOVED);
    assert(!chunk && !metadata && !backing && attempts == 1);
    alloc_result = S_OK;
    address_result = E_OUTOFMEMORY;
    assert(vkd3d_memory_chunk_create(&device, &allocator, &info, &chunk) == E_OUTOFMEMORY);
    assert(!chunk && !metadata && !backing && attempts == 2);
    address_result = S_OK;
    assert(vkd3d_memory_chunk_create(&device, &allocator, &info, &chunk) == S_OK);
    assert(chunk && metadata == 2 && backing == 1 && attempts == 3);
    assert(chunk->free_ranges_count == 1 && chunk->free_ranges_size >= 2);
    assert(!chunk->live_slices && chunk->largest_free_bound == info.size);
    assert(!chunk->free_ranges[0].offset && chunk->free_ranges[0].length == info.size);
    vkd3d_memory_allocation_free(&chunk->allocation, &device, &allocator);
    vkd3d_free(chunk->free_ranges);
    vkd3d_free(chunk);
    assert(!metadata && !backing);
    puts("VKD3D chunk metadata, device loss, failed GPU address and recovery passed");
}
"""


if __name__ == "__main__":
    main()
