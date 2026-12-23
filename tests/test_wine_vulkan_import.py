#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check Wine's owned WOW64 and borrowed x64 Vulkan host imports."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile


def main():
    src = (Path(sys.argv[1]) / "dlls/win32u/vulkan.c").read_text()

    def section(start, stop, offset=0):
        i = src.index(start, offset)
        return src[i:src.index(stop, i)]

    begin = src.index("static VkResult win32u_vkAllocateMemory(")
    helper = section("static void release_external_host_memory(", "static VkExternalMemoryHandleTypeFlagBits")
    setup = section("    if (pointer_info &&", "    if (import_win32)", begin)
    alloc = "#ifdef __PROSPERO__\n" + section("    /* The advisory turn covers", "    if (export_info)", begin)
    small = section("    /* Small allocations are counted", "#endif", begin)
    failed = section("failed:", "\n}", begin)
    assert "memory->vm_map = mapping;" in src[begin:src.index("failed:", begin)]
    release = section("    if (memory->vm_map)\n", "    if (memory->semaphore)", src.index("static void win32u_vkFreeMemory("))
    program = FIXTURE.replace("@HELPER@", helper).replace("@ALLOC@", alloc).replace("@SMALL@", small)
    program = program.replace("@SETUP@", setup).replace("@FAILED@", failed).replace("@FREE@", release)
    with tempfile.TemporaryDirectory(prefix="pc5-import-") as folder:
        exe = Path(folder) / "test"
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-x", "c", "-", "-o", exe], input=program, text=True, check=True)
        subprocess.run([exe], timeout=10, check=True)


FIXTURE = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define __PROSPERO__
#define WARN(...)
#define FIXME(...) ((void)0)
#define TRACE(...)
#define ERR(...)
#define GetCurrentProcess() 0
#define zero_bits 32
#define d3dkmt_destroy_resource(...)
#define d3dkmt_destroy_mutex(...)
#define d3dkmt_destroy_sync(...)
enum { VK_SUCCESS, VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT,
       VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
       MEM_COMMIT, PAGE_READWRITE, MEM_RELEASE, VK_ERROR_OUT_OF_HOST_MEMORY = -1, VK_ERROR_OUT_OF_DEVICE_MEMORY = -2,
       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT = 1, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT = 2 };
typedef int VkResult;
typedef size_t SIZE_T;
typedef struct { unsigned sType, memoryTypeBits; } VkMemoryHostPointerPropertiesEXT;
typedef struct { unsigned sType, handleType; const void *pHostPointer, *pNext; } VkImportMemoryHostPointerInfoEXT;
typedef struct { uint64_t allocationSize; unsigned memoryTypeIndex; const void *pNext; } VkMemoryAllocateInfo;
struct vulkan_physical_device {
    unsigned external_memory_align;
    struct { unsigned memoryTypeCount; struct { unsigned propertyFlags; } memoryTypes[2]; } memory_properties;
};
struct vulkan_device {
    struct vulkan_physical_device *physical_device;
    struct { int device; } host;
    int (*p_vkGetMemoryHostPointerPropertiesEXT)(int,int,void*,VkMemoryHostPointerPropertiesEXT*);
    int (*p_vkAllocateMemory)(int,VkMemoryAllocateInfo*,void*,int*);
    void (*p_vkFreeMemory)(int,int,void*);
    void (*p_vkDestroySemaphore)(int,int,void*);
};
static unsigned owned, grants, allocated;
static int fault;
static unsigned recovery, attempts, ticket;
static unsigned queries;
static uint64_t advisory;
static size_t expected_need;
static uint64_t driver_target(int d, const VkMemoryAllocateInfo *i)
{
    assert(!d && !owned && attempts == 1 && i->allocationSize == (32u << 20));
    ++queries;
    return advisory;
}
static uint64_t (*ps5_recovery_target)(int, const VkMemoryAllocateInfo *);
static unsigned traffic;
static void __wine_ps5_gpu_budget(size_t size)
{
    assert(size == 16385);
    ++traffic;
}
static unsigned __wine_ps5_gpu_turn(size_t size)
{
    assert(!owned && fault >= 9 && fault < 15 && size == (32u << 20));
    assert(!attempts && !ticket);
    return ticket = 37;
}
static int __wine_ps5_gpu_recover(size_t size)
{
    assert(!owned && size == (expected_need ? expected_need : (32u << 20)));
    ++recovery;
    ticket = fault == 10 ? 0 : 42;
    return ticket;
}
static void __wine_ps5_gpu_retry_done(unsigned value)
{
    assert(ticket == value && ((value == 37 && attempts == 1) || (value == 42 && attempts == 2)));
    ticket = 0;
}
static char storage;
static const void *borrowed = (const void *)(uintptr_t)UINT64_C(0x120000000);
static int NtAllocateVirtualMemory(int p, void **addr, int bits, size_t *n, int type, int prot) {
    assert(!p && !*addr && bits == 32 && *n == 32768 && type == MEM_COMMIT && prot == PAGE_READWRITE);
    if (fault == 1) return -1;
    assert(!owned);
    *addr = &storage;
    ++owned;
    return 0;
}
static void NtFreeVirtualMemory(int p, void **addr, size_t *size, int type) {
    assert(!p && *addr == &storage && owned == 1 && !*size && type == MEM_RELEASE);
    --owned;
    *addr = NULL;
}
static int __wine_ps5_prepare_host_access(const void *addr, size_t n) {
    assert((addr == borrowed && n == 16385) || (addr == &storage && n == 32768));
    ++grants;
    return fault != 2;
}
static int props(int d, int type, void *addr, VkMemoryHostPointerPropertiesEXT *p) {
    assert(!d && type == VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT && addr == &storage);
    p->memoryTypeBits = fault == 4 ? 0 : 2;
    return fault == 3 ? -1000072003 : 0;
}
static int allocate(int d, VkMemoryAllocateInfo *info, void *unused, int *out) {
    assert(!d && !unused && !*out);
    ++attempts;
    if (fault >= 9) {
        assert(info->allocationSize == (32u << 20) && !owned);
        assert(ticket == (attempts == 2 ? 42u : fault < 15 ? 37u : 0u));
        *out = 7;
        if (fault == 13) return -4;
        if (fault == 14) return -1;
        if (attempts == 1 || fault == 11) return -2;
        if (fault == 12) return -4;
        ++allocated;
        return 0;
    }
    if (owned) assert(info->allocationSize == 32768 && info->memoryTypeIndex == 1 && info->pNext);
    else assert(info->allocationSize == 16385 && info->memoryTypeIndex == 0);
    *out = 7;
    if (fault == 6) return -4;
    if (fault == 7) return -2;
    ++allocated;
    return 0;
}
static void drop(int d, int mem, void *unused) {
    assert(!d && !unused && mem == 7 && allocated);
    --allocated;
}
@HELPER@
#define VK_NULL_HANDLE 0
#define calloc(n,b) (fault == 5 ? NULL : calloc(n,b))
static int run(int failure, int explicit, uint64_t size)
{
    struct vulkan_physical_device physical = {16384, {2, {{2},{2}}}}, *physical_device = &physical;
    struct vulkan_device dev = {&physical, {0}, props, allocate, drop, NULL}, *device = &dev;
    VkImportMemoryHostPointerInfoEXT host_pointer_info, import = {0, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, borrowed, NULL};
    VkImportMemoryHostPointerInfoEXT *pointer_info = explicit ? &import : NULL;
    VkMemoryAllocateInfo request = {size, 0, pointer_info}, *alloc_info = &request;
    struct memory { void *vm_map; int semaphore; } *memory;
    int res, host_device_memory = 0, import_win32 = failure == 15, export_info = failure == 16;
    unsigned mem_flags;
    void *mapping = NULL;
    fault = failure;
    if (fault >= 9) physical.external_memory_align = 0;
    recovery = attempts = queries = 0;
#ifdef __PROSPERO__
@SETUP@
@ALLOC@
    if (fault == 8) goto failed;
@SMALL@
    memory->vm_map = mapping;
    drop(0, host_device_memory, NULL);
@FREE@
    free(memory);
    return 0;
@FAILED@
}
int main(void) {
    VkMemoryAllocateInfo req = {16385, 0, NULL}, *alloc_info = &req;
    int mapping = 0, pointer_info = 0, import_win32 = 0;
    for (unsigned i = 0; i < 8; ++i) {
        mapping = i & 1;
        pointer_info = i & 2;
        import_win32 = i & 4;
@SMALL@
    }
    assert(traffic == 1);
    const int expected[] = {0, -1, -1, -1000072003, 0, -1, -4, -2, -1};
    assert(run(0, 0, UINT64_MAX) == -1 && !grants);
    for (int i = 0; i < 9; ++i) {
        assert(run(i, 0, 16385) == expected[i]);
        assert(!allocated && !owned);
        assert(run(i, 1, 16385) == ((i == 1 || i == 3) ? 0 : expected[i]));
        assert(!allocated && !owned);
    }
    int results[] = {0, -2, -2, -4, -4, -1, -2, -2};
    for (int i = 9; i <= 16; ++i) {
        assert(run(i, 0, 32u << 20) == results[i - 9]);
        assert(!ticket && recovery == (unsigned)(i <= 12));
        assert(attempts == (unsigned)(i == 9 || i == 11 || i == 12 ? 2 : 1));
        assert(!allocated && !owned);
    }
    ps5_recovery_target = driver_target;
    const uint64_t targets[] = {0, 1, 524287, 524288, 540672, 1540096, 1540097, 32u << 20, UINT64_MAX,
                                (32u << 20) + 16384, (32u << 20) + 524288, (32u << 20) + 540672};
    for (unsigned j = 0; j < sizeof(targets) / sizeof(*targets); ++j) {
        advisory = targets[j];
        expected_need = (j >= 3 && j <= 5) || j == 9 || j == 10 ? advisory : 32u << 20;
        for (int i = 9; i <= 16; ++i) {
            assert(run(i, 0, 32u << 20) == results[i - 9]);
            assert(!ticket && queries == (unsigned)(i <= 12) && recovery == queries);
            assert(attempts == (unsigned)(i == 9 || i == 11 || i == 12 ? 2 : 1));
            assert(!allocated && !owned);
        }
    }
    puts("Wine Vulkan: mixed physical target, unmodified retry size and import exclusion passed");
    puts("Wine Vulkan: import ownership, bounded OOM recovery, retry failure and device loss passed");
}
"""


if __name__ == "__main__":
    main()
