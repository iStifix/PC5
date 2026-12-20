#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the built driver's heap table and resource masks, including fallback."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def section(text, begin, end):
    at = text.index(begin)
    return text[at:text.index(end, at)]


def main():
    tree = Path(sys.argv[1])
    vk = tree / "src/amd/vulkan"
    table = (vk / "radv_physical_device.c").read_text()
    flags = (vk / "radv_radeon_winsys.h").read_text()
    buffer = (vk / "radv_buffer.c").read_text()
    device = (vk / "radv_device.c").read_text()
    start = "   pMemoryRequirements->memoryRequirements.memoryTypeBits ="
    buffer = buffer[buffer.index("radv_get_buffer_memory_requirements("):]
    image = device[device.index("radv_GetImageMemoryRequirements2("):]
    code = (FIXTURE.replace("@FLAGS@", section(flags, "enum radeon_bo_domain {", "enum radeon_ctx_priority {"))
            .replace("@INIT@", section(table, "#ifdef RADV_PS5\n/* Sparse tiles", "static void\nradv_get_binning_settings("))
            .replace("@BUFFER@", section(buffer, start, "   /* Top level acceleration"))
            .replace("@IMAGE@", section(image, start, "   pMemoryRequirements->memoryRequirements.size =")))
    with tempfile.TemporaryDirectory(prefix="pc5-types-") as tmp:
        exe = Path(tmp) / "test"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-Wno-sign-compare", *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG",
                        "-I", tree / "include", "-x", "c", "-", "-o", exe],
                       input=code, text=True, timeout=30, check=True)
        subprocess.run([exe], timeout=10, check=True)


FIXTURE = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <vulkan/vulkan_core.h>
#define RADV_PS5 1
#define BITFIELD_BIT(i) (1u << (i))
#define RADV_SPARSE_BUFFER_ALIGNMENT 65536
#define radv_dgc_get_buffer_alignment(device) 64
#define align64(x, n) (((x)+(n)-1)&~((uint64_t)(n)-1))
@FLAGS@
enum { RADV_HEAP_GTT = 1, RADV_HEAP_VRAM = 2, RADV_HEAP_VRAM_VIS = 4 };
struct radv_physical_device {
    VkPhysicalDeviceMemoryProperties memory_properties;
    enum radeon_bo_domain memory_domains[VK_MAX_MEMORY_TYPES];
    enum radeon_bo_flag memory_flags[VK_MAX_MEMORY_TYPES];
    uint32_t heaps, memory_types_sparse, memory_types_32bit, memory_types_host_visible, memory_types_protected;
    struct { bool has_dedicated_vram, all_vram_visible; uint32_t gart_size_kb, gart_page_size; } info;
    bool sparse, tmz, coherent;
};
struct radv_instance {
    struct {
        struct { bool enable_unified_heap_on_apu; } performance;
        struct { bool hide_rebar_on_dgpu; } debug;
    } drirc;
};
static struct radv_instance instance_data;
#define radv_physical_device_instance(p) (&instance_data)
#define radv_sparse_enabled(p) ((p)->sparse)
#define radv_tmz_enabled(p) ((p)->tmz)
#define radv_device_coherent_memory_enabled(p) ((p)->coherent)
#define radv_get_visible_vram_size(p) (UINT64_C(8) << 30)
#define radv_get_vram_size(p) 0
@INIT@
static uint32_t buffer_types(struct radv_physical_device *pdev, uint32_t flags, uint64_t usage)
{
    VkMemoryRequirements2 req = {0}, *pMemoryRequirements = &req;
@BUFFER@
    if (flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT)
        assert(req.memoryRequirements.alignment == 65536);
    return req.memoryRequirements.memoryTypeBits;
}
static uint32_t image_types(struct radv_physical_device *pdev, uint64_t flags, uint64_t usage)
{
    VkMemoryRequirements2 req = {0}, *pMemoryRequirements = &req;
    struct { struct { uint64_t create_flags, usage; } vk; } img = {{flags, usage}}, *image = &img;
@IMAGE@
    return req.memoryRequirements.memoryTypeBits;
}
int main(void)
{
    for (unsigned mode = 0; mode < 8; ++mode) {
        struct radv_physical_device dev = {
            .info = { .gart_size_kb = 4 << 20, .gart_page_size = 16384 },
            .sparse = mode & 1, .tmz = mode & 2, .coherent = mode & 4,
        };
        radv_physical_device_init_mem_types(&dev);
        const VkPhysicalDeviceMemoryProperties *p = &dev.memory_properties;
        assert(p->memoryHeapCount == 2 && p->memoryHeaps[0].size == (UINT64_C(4) << 30));
        assert(p->memoryHeaps[1].size == (UINT64_C(8) << 30) && p->memoryTypeCount < 32);
        const uint32_t ordinary = buffer_types(&dev, 0, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        assert(ordinary == image_types(&dev, 0, 0));
        if (!dev.sparse) {
            assert(!dev.memory_types_sparse);
            if (!mode) assert(p->memoryTypeCount == 7);
            continue;
        }
        const uint32_t tiles = buffer_types(&dev, VK_BUFFER_CREATE_SPARSE_BINDING_BIT, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        assert(tiles && !(tiles & ~ordinary) && tiles != ordinary);
        assert(tiles == image_types(&dev, VK_IMAGE_CREATE_2_SPARSE_BINDING_BIT_KHR, 0));
        assert(image_types(&dev, VK_IMAGE_CREATE_2_SPARSE_BINDING_BIT_KHR, VK_IMAGE_USAGE_2_HOST_TRANSFER_BIT_KHR)
               == (tiles & dev.memory_types_host_visible));
        assert(buffer_types(&dev, VK_BUFFER_CREATE_SPARSE_BINDING_BIT,
                            VK_BUFFER_USAGE_2_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT) == dev.memory_types_32bit);
        unsigned heaps = 0, ordinary_first = 0;
        for (unsigned i = 0; i < p->memoryTypeCount; ++i) {
            if (!(tiles & BITFIELD_BIT(i))) continue;
            assert(dev.memory_flags[i] & RADEON_FLAG_PS5_REQUIRE_DIRECT);
            if (dev.memory_flags[i] & RADEON_FLAG_ENCRYPTED) continue;
            assert(i && (ordinary & BITFIELD_BIT(i - 1)) && !(tiles & BITFIELD_BIT(i - 1)));
            assert(p->memoryTypes[i].heapIndex == p->memoryTypes[i - 1].heapIndex);
            assert(p->memoryTypes[i].propertyFlags == p->memoryTypes[i - 1].propertyFlags);
            assert(dev.memory_domains[i] == dev.memory_domains[i - 1]);
            assert(dev.memory_flags[i] == (dev.memory_flags[i - 1] | RADEON_FLAG_PS5_REQUIRE_DIRECT));
            heaps |= BITFIELD_BIT(p->memoryTypes[i].heapIndex);
            ++ordinary_first;
        }
        assert(heaps == 3 && ordinary_first == 4);
        if (mode == 1)
            printf("PS5 direct sparse mask=%#x ordinary=%#x, %u types on two heaps\n", tiles, ordinary, p->memoryTypeCount);
    }
    struct radv_physical_device full = {0};
    assert(radv_ps5_sparse_types(&full, 20) == 20 && full.memory_types_sparse == (1u << 20) - 1);
    puts("RADV sparse type masks, shared heap budgets, 32-bit window and host-visible fallback passed");
}
"""


if __name__ == "__main__":
    main()
