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
    alloc = section("    if ((res = device->p_vkAllocateMemory(", "    if (export_info)", begin)
    failed = section("failed:", "\n}", begin)
    assert "memory->vm_map = mapping;" in src[begin:src.index("failed:", begin)]
    release = section("    if (memory->vm_map)\n", "    if (memory->semaphore)", src.index("static void win32u_vkFreeMemory("))
    program = FIXTURE.replace("@HELPER@", helper).replace("@ALLOC@", alloc)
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
       MEM_COMMIT, PAGE_READWRITE, MEM_RELEASE, VK_ERROR_OUT_OF_HOST_MEMORY = -1,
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
    int res, host_device_memory = 0, import_win32 = 0;
    unsigned mem_flags;
    void *mapping = NULL;
    fault = failure;
#ifdef __PROSPERO__
@SETUP@
@ALLOC@
    if (fault == 8) goto failed;
    memory->vm_map = mapping;
    drop(0, host_device_memory, NULL);
@FREE@
    free(memory);
    return 0;
@FAILED@
}
int main(void) {
    const int expected[] = {0, -1, -1, -1000072003, 0, -1, -4, -2, -1};
    assert(run(0, 0, UINT64_MAX) == -1 && !grants);
    for (int i = 0; i < 9; ++i) {
        assert(run(i, 0, 16385) == expected[i]);
        assert(!allocated && !owned);
        assert(run(i, 1, 16385) == ((i == 1 || i == 3) ? 0 : expected[i]));
        assert(!allocated && !owned);
    }
    puts("Wine Vulkan: WOW64 ownership, x64 borrowed range, rollback and error propagation passed");
}
"""


if __name__ == "__main__":
    main()
