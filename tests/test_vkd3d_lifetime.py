#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run large-memory event selection and log quotas from the patched VKD3D."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    src = Path(sys.argv[1]) / "libs/vkd3d"
    header = (src / "vkd3d_private.h").read_text()
    threshold = next(line for line in header.splitlines() if line.startswith("#define VKD3D_PC5_LARGE_BYTES"))
    mem = (src / "memory.c").read_text()
    start = mem.index("void vkd3d_pc5_large_memory(")
    log = mem[start:mem.index("\n}", start) + 2]
    snippets = []
    for path, kind in (("memory", "alloc"), ("heap", "heap"), ("resource", "committed_buffer"),
                       ("resource", "committed_image"), ("memory", "free")):
        source = (src / (path + ".c")).read_text()
        index = source.index(f'vkd3d_pc5_large_memory("{kind}"')
        start = source.rindex("if (", 0, index)
        snippets.append(source[start:source.index(";", index) + 1])
    assert mem.index('vkd3d_pc5_large_memory("free"') < mem.index("VK_CALL(vkFreeMemory(")
    program = FIXTURE.replace("@LOG@", threshold + "\n" + log).replace("@EVENTS@", "\n".join(snippets))
    with tempfile.TemporaryDirectory(prefix="pc5-vkd3d-lifetime-") as folder:
        exe = Path(folder) / "life"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", "-x", "c", "-", "-o", exe],
                       input=program, text=True, check=True)
        subprocess.run([exe], check=True, timeout=10)


FIXTURE = r"""
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
typedef uint64_t VkDeviceSize;
typedef uint64_t VkDeviceMemory;
#define VK_NULL_HANDLE 0
#define VK_SUCCESS 0
#define SUCCEEDED(hr) ((hr) >= 0)
#define vkd3d_atomic_uint32_load_explicit(p, o) __atomic_load_n(p, __ATOMIC_RELAXED)
#define vkd3d_atomic_uint32_increment(p, o) __atomic_add_fetch(p, 1, __ATOMIC_RELAXED)
static char lines[416][180];
static unsigned count;
#define INFO(...) do { assert(count < 416); snprintf(lines[count++], 180, __VA_ARGS__); } while (0)
@LOG@
static void emit(uint64_t size, int hr)
{
    struct properties { unsigned Type; } props = {1}, *heap_properties = &props;
    struct description { uint64_t SizeInBytes; unsigned Flags; struct properties Properties; };
    struct description description = {size, 7, props}, *desc = &description;
    struct backing { uint64_t vk_memory; };
    struct allocation {
        uint64_t size, vk_memory;
        unsigned vk_memory_type;
        struct backing device_allocation;
    } data = {size, UINT64_C(0x123456789), 3, {UINT64_C(0x123456789)}}, *allocation = &data;
    struct owner { struct allocation mem, allocation; } state = {data, data}, *object = &state, *heap = &state;
    struct request {
        unsigned memoryTypeIndex;
        struct description heap_desc;
        struct { uint64_t size; } memory_requirements;
        struct properties heap_properties;
    } allocate_info = {3, description, {size}, props};
    unsigned type_flags = 4;
    int vr = hr;
@EVENTS@
}
int main(void)
{
    emit((128ull << 20) - 1, 0);
    assert(count == 0);
    emit(128ull << 20, 0);
    assert(count == 5);
    const char *tags[] = {"alloc", "heap", "committed_buffer", "committed_image", "free"};
    for (unsigned i = 0; i < 5; ++i) {
        assert(strstr(lines[i], tags[i]));
        assert(strstr(lines[i], "bytes=134217728 memory=123456789 "));
    }
    for (unsigned i = 0; i < 90; ++i) emit(860ull << 20, 0);
    assert(count == 384);
    for (unsigned i = 0; i < 10; ++i) emit(892ull << 20, -2);
    assert(count == 416);
    for (unsigned i = 384; i < count; ++i) {
        assert(strstr(lines[i], "bytes=935329792 memory=0 "));
        assert(strstr(lines[i], "status=0xfffffffe"));
    }
    puts("VKD3D lifetime: threshold, heap versus resource, handle width, failures and quotas passed");
}
"""


if __name__ == "__main__":
    main()
