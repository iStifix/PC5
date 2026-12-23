/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <vulkan/vulkan_core.h>
#include "radv_ps5_platform.h"

#define PC5_TEST_PAGE_EXTENTS
#define MIB (UINT64_C(1) << 20)
#define PAGE RADV_PS5_PAGE_BYTES
#define RESERVE (32 * PAGE)
#define BITFIELD_BIT(i) (1u << (i))
typedef int simple_mtx_t;
#define SIMPLE_MTX_INITIALIZER 0
static unsigned locks, queries, credits;
static size_t available;
static int result;
static void simple_mtx_lock(int *lock) { assert(!*lock); *lock = 1; ++locks; }
static void simple_mtx_unlock(int *lock) { assert(*lock); *lock = 0; }
static int sceKernelAvailableFlexibleMemorySize(size_t *bytes);
#include "quota.inc"
static int sceKernelAvailableFlexibleMemorySize(size_t *bytes)
{
    assert(radv_ps5_flex_lock);
    ++queries;
    *bytes = available;
    return result;
}

/* The normal path exercises the actual quota code. Inject corrupt return
 * values separately to verify that the consumer fails closed as well. */
static bool inject;
static uint64_t corrupt;
static uint64_t sample(void)
{
    ++credits;
    return inject ? corrupt : radv_ps5_flex_capacity();
}
struct radv_physical_device {
    VkPhysicalDeviceMemoryProperties memory_properties;
    uint32_t memory_flags[VK_MAX_MEMORY_TYPES];
    enum radeon_bo_domain memory_domains[VK_MAX_MEMORY_TYPES];
    uint32_t memory_types_sparse;
    struct { uint64_t max_alignment; } info;
};
struct radv_device {
    bool overallocation_disallowed;
    struct radv_physical_device physical;
};
static struct { struct { struct { bool wait_for_vm_map_updates; } debug; } drirc; } instance;
#define VK_FROM_HANDLE(type, obj, h) struct type *obj = (struct type *)(void *)(h)
#define radv_device_physical(d) (&(d)->physical)
#define radv_physical_device_instance(p) (&instance)
#define radv_ps5_flex_capacity sample
#include "recovery.inc"
#undef radv_ps5_flex_capacity

static struct radv_device device;
static VkMemoryAllocateInfo request = {
    .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
    .allocationSize = 8 * MIB,
    .memoryTypeIndex = 3,
};
static void check(uint64_t expected, unsigned samples)
{
    unsigned before = credits;
    const VkMemoryAllocateInfo original = request;
    uint64_t target = radv_ps5_recovery_target((VkDevice)(void *)&device, &request);
    assert(target == expected && credits == before + samples && !radv_ps5_flex_lock);
    assert(!target || (target >= RESERVE && !(target % PAGE) &&
                       target <= ((request.allocationSize + PAGE - 1) / PAGE) * PAGE + RESERVE));
    assert(original.allocationSize == request.allocationSize && original.memoryTypeIndex == request.memoryTypeIndex &&
           original.sType == request.sType && original.pNext == request.pNext);
}

static void eligibility(void)
{
    struct radv_physical_device *pdev = &device.physical;
    pdev->memory_properties.memoryTypeCount = 5;
    pdev->info.max_alignment = 2 * MIB;
    pdev->memory_flags[3] = RADEON_FLAG_GTT_WC | RADEON_FLAG_CPU_ACCESS;
    pdev->memory_flags[4] = pdev->memory_flags[3] | RADEON_FLAG_PS5_REQUIRE_DIRECT;
    available = 104 * MIB;
    assert(!radv_ps5_recovery_target(VK_NULL_HANDLE, &request));
    assert(!radv_ps5_recovery_target((VkDevice)(void *)&device, NULL));
    request.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    check(0, 0);
    request.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    request.memoryTypeIndex = UINT32_MAX;
    check(0, 0);
    request.memoryTypeIndex = 5;
    check(0, 0);
    request.memoryTypeIndex = 4;
    request.allocationSize = 64 * MIB;
    check(0, 0);
    request.memoryTypeIndex = 3;
    request.allocationSize = 8 * MIB;
    device.overallocation_disallowed = true;
    check(0, 0);
    device.overallocation_disallowed = false;
    instance.drirc.debug.wait_for_vm_map_updates = true;
    check(0, 0);
    instance.drirc.debug.wait_for_vm_map_updates = false;
    pdev->info.max_alignment = 4 * MIB;
    check(0, 0);
    pdev->info.max_alignment = 65536;
    assert(!locks && !queries && !credits);
    for (uint32_t flags = 0; flags < (1u << 19); ++flags) {
        const bool ordinary = flags == 2 || flags == 3 || flags == 4;
        const bool window = flags == (RADEON_FLAG_CPU_ACCESS | RADEON_FLAG_32BIT);
        pdev->memory_flags[3] = flags;
        check(ordinary ? RESERVE : window ? request.allocationSize + RESERVE : 0, ordinary);
    }
    for (uint32_t bit = 1u << 19; bit; bit <<= 1) {
        pdev->memory_flags[3] = bit | 3;
        check(0, 0);
    }
    pdev->memory_flags[3] = 3;
    assert(queries == 3 && locks == 3);
}

static void extensions(void)
{
    VkMemoryDedicatedAllocateInfo dedicated = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    VkMemoryPriorityAllocateInfoEXT priority = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT, .pNext = &dedicated,
    };
    VkMemoryAllocateFlagsInfo flags = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .pNext = &priority,
    };
    request.pNext = &flags;
    for (uint32_t value = 0; value < 16; ++value) {
        bool safe = !(value & ~(VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT | VK_MEMORY_ALLOCATE_ZERO_INITIALIZE_BIT_EXT));
        flags.flags = value;
        check(safe ? RESERVE : 0, safe);
    }
    flags.flags = 1u << 31;
    check(0, 0);
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT | VK_MEMORY_ALLOCATE_ZERO_INITIALIZE_BIT_EXT;
    VkBaseInStructure foreign = {0};
    const VkStructureType rejected[] = {
        VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
        VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,
        VK_STRUCTURE_TYPE_MEMORY_OPAQUE_CAPTURE_ADDRESS_ALLOCATE_INFO, VK_STRUCTURE_TYPE_MAX_ENUM,
    };
    dedicated.pNext = &foreign;
    for (unsigned i = 0; i < sizeof(rejected)/sizeof(*rejected); ++i) {
        foreign.sType = rejected[i];
        check(0, 0);
    }
    dedicated.pNext = &priority;
    check(0, 0); /* Cyclic chain must be bounded. */
    request.pNext = NULL;
}

static void window(void)
{
    /* Generate the same two CPU-visible shader-window types as the
     * PS5 driver, including direct-only copies of eligible neighbours. */
    struct radv_physical_device *pdev = &device.physical;
    const int vram_index = -1, gart_index = 0, visible_vram_index = 1;
    const unsigned before = queries;
    const VkDeviceSize sizes[] = {2 * MIB - 1, 2 * MIB, 2 * MIB + 1, 16777344,
                                  128 * MIB - 1, 128 * MIB, 128 * MIB + 1};
    VkMemoryDedicatedAllocateInfo dedicated = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    VkMemoryAllocateFlagsInfo flags = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                       .pNext = &dedicated};
    #include "types.inc"
    pdev->memory_properties.memoryTypeCount = radv_ps5_sparse_types(pdev, type_count);
    assert(pdev->memory_properties.memoryTypeCount == 11);
    available = 512 * MIB;
    for (unsigned i = 7; i <= 10; i += 3) {
        assert(pdev->memory_flags[i] == 0x102);
        assert((pdev->memory_flags[i] | RADEON_FLAG_NO_INTERPROCESS_SHARING | RADEON_FLAG_PREFER_LOCAL_BO) == 0x342);
        assert(pdev->memory_domains[i] == (i == 7 ? RADEON_DOMAIN_VRAM : RADEON_DOMAIN_GTT));
        request.memoryTypeIndex = i;
        request.pNext = NULL;
        for (unsigned j = 0; j < sizeof(sizes) / sizeof(*sizes); ++j) {
            request.allocationSize = sizes[j];
            check(sizes[j] < 2 * MIB || sizes[j] > 128 * MIB ? 0 :
                  ((sizes[j] + PAGE - 1) / PAGE + 32) * PAGE, 0);
        }
        request.allocationSize = 16777344;
        request.pNext = &flags;
        flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
        check(17317888, 0);
        flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT;
        check(0, 0);
        flags.flags = 0;
        dedicated.pNext = &flags;
        check(0, 0);
        dedicated.pNext = NULL;
    }
    assert(before == queries);
    request.memoryTypeIndex = 3;
    request.pNext = NULL;
    request.allocationSize = 8 * MIB;
    puts("RADV PS5 window: types 7/10, 16777344 logical, 17317888 direct including reserve, no flex queries");
}

static void r106_image(void)
{
    /* After a 2 MiB allocation in two runs, R106 failed the remaining
     * 32-page test. Exercise the physical type behind both 0x644 and
     * 0x643, without modifying either the image or the Vulkan size. */
    VkMemoryDedicatedAllocateInfo image = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = (VkImage)(uintptr_t)1,
    };
    VkMemoryAllocateFlagsInfo flags = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .pNext = &image,
        .flags = VK_MEMORY_ALLOCATE_ZERO_INITIALIZE_BIT_EXT,
    };
    const unsigned requests[] = {0x644, 0x643};
    request.allocationSize = 2097152;
    request.pNext = &flags;
    for (unsigned i = 0; i < sizeof(requests)/sizeof(requests[0]); ++i) {
        const uint32_t base = requests[i] & ~(RADEON_FLAG_NO_INTERPROCESS_SHARING |
                                              RADEON_FLAG_PREFER_LOCAL_BO | RADEON_FLAG_ZERO_VRAM);
        device.physical.memory_flags[3] = base;
        available = 96 * MIB;
        check(2621440, 1);
        available += PAGE;
        check(2621440 - PAGE, 1);
        available = 96 * MIB + RESERVE - PAGE;
        check(2097152 + PAGE, 1);
        available += PAGE;
        check(2097152, 1);
        available += PAGE;
        check(2097152 - PAGE, 1);
        available = 98 * MIB;
        check(RESERVE, 1);
        assert(image.image == (VkImage)(uintptr_t)1 && flags.pNext == &image);
    }
    request.pNext = NULL;
    request.allocationSize = 8 * MIB;
}

static void capacities(void)
{
    const VkDeviceSize bad[] = {0, 1, PAGE, 2 * MIB - 1, 128 * MIB + 1, UINT64_MAX};
    for (unsigned i = 0; i < sizeof(bad)/sizeof(*bad); ++i) {
        request.allocationSize = bad[i];
        check(0, 0);
    }
    request.allocationSize = 8 * MIB;
    /* R101 had 62 direct pages in the rejected prefix and 450 flexible
     * pages. The initial snapshot of 86 pages misses reserve by eight.
     * The final 151-page snapshot can fund this layout, if fit persists. */
    available = 96 * MIB + 7372800;
    check(1015808 + RESERVE, 1);
    assert(1409024 < 1015808 + RESERVE && 2473984 >= 1015808 + RESERVE);
    available += 8 * PAGE + PAGE - 1;
    check(1409024, 1);
    available = 104 * MIB;
    check(RESERVE, 1);
    radv_ps5_flex_bytes = 128 * MIB - 7372800;
    check(1015808 + RESERVE, 1);
    unsigned before = queries;
    radv_ps5_flex_bytes = 128 * MIB;
    check(8 * MIB + RESERVE, 1);
    radv_ps5_flex_bytes = UINT64_MAX;
    check(8 * MIB + RESERVE, 1);
    assert(queries == before);
    radv_ps5_flex_bytes = 0;
    result = (int32_t)0x8002000c;
    check(8 * MIB + RESERVE, 1);
    result = 0;
    available = SIZE_MAX;
    check(8 * MIB + RESERVE, 1);
    available = 96 * MIB + RESERVE;
    check(8 * MIB, 1);
    inject = true;
    const uint64_t malformed[] = {RESERVE + 1, 8 * MIB - 1, 128 * MIB + PAGE, UINT64_MAX};
    for (unsigned i = 0; i < sizeof(malformed)/sizeof(*malformed); ++i) {
        corrupt = malformed[i];
        check(8 * MIB + RESERVE, 1);
    }
    inject = false;
    /* Sweep unaligned requests and both boundaries. Derive the target
     * from whole page counts, without changing the Vulkan request. */
    const uint64_t sizes[] = {2 * MIB, 2 * MIB + 1, 53084160, 7340032 + 128, 38797337, 128 * MIB - 1, 128 * MIB};
    for (unsigned i = 0; i < sizeof(sizes)/sizeof(*sizes); ++i) {
        request.allocationSize = sizes[i];
        uint64_t pages = 1 + (sizes[i] - 1) / PAGE;
        for (uint64_t n = 0; n <= 8192; ++n) {
            available = 96 * MIB + n * PAGE + PAGE - 1;
            uint64_t direct = n >= pages ? 0 : pages - n;
            check((direct + 32) * PAGE, 1);
        }
    }
}

int main(void)
{
    eligibility();
    extensions();
    window();
    r106_image();
    capacities();
    puts("RADV private retry passed R106 image headroom, R101 mixed, direct-only, imports, chain bounds and rounding");
    return 0;
}
