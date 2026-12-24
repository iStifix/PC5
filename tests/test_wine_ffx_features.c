/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int BOOL;
typedef uint32_t VkBool32, VkStructureType, VkDeviceCreateFlags;
typedef struct VkDeviceQueueCreateInfo VkDeviceQueueCreateInfo;
typedef struct VkDevice_T { unsigned id; } *VkDevice;
typedef struct VkPhysicalDevice_T { unsigned id; } *VkPhysicalDevice;
typedef pthread_rwlock_t SRWLOCK;
#define WINAPI
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define SRWLOCK_INIT PTHREAD_RWLOCK_INITIALIZER
#define AcquireSRWLockExclusive(p) assert(!pthread_rwlock_wrlock(p))
#define AcquireSRWLockShared(p) assert(!pthread_rwlock_rdlock(p))
#define ReleaseSRWLockExclusive(p) assert(!pthread_rwlock_unlock(p))
#define ReleaseSRWLockShared(p) assert(!pthread_rwlock_unlock(p))
#include "registry.inc"

enum { N = ARRAY_SIZE(pc5_fsr_devices) };
static struct VkDevice_T devices[2 * N + 2];
static struct VkPhysicalDevice_T adapters[2];

static void register_pair(VkDevice device, VkPhysicalDevice physical, unsigned mask, unsigned variant)
{
    const char *const names[] = {"VK_KHR_push_descriptor_other", VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME};
    VkPhysicalDeviceVulkan14Features core = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES,
        .hostImageCopy = 1, .pushDescriptor = !!(mask & 8),
    };
    VkPhysicalDeviceVulkan12Features v12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = &core, .shaderInt8 = 1, .shaderFloat16 = !!(mask & 2),
    };
    VkPhysicalDeviceShaderFloat16Int8Features fp = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES,
        .pNext = &core, .shaderInt8 = 1, .shaderFloat16 = !!(mask & 2),
    };
    VkPhysicalDeviceFeatures2 base = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = (variant & 1) ? (void *)&v12 : (void *)&fp,
        .features.shaderStorageImageExtendedFormats = !!(mask & 4),
    };
    const VkBaseInStructure other = {.sType = 0x7ffffffe,
        .pNext = (variant & 2) ? (const void *)&base : base.pNext};
    const VkDeviceCreateInfo request = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &other,
        .pEnabledFeatures = (variant & 2) ? NULL : &base.features,
        .enabledExtensionCount = 1 + (mask & 1), .ppEnabledExtensionNames = names,
    };
    pc5_fsr_register(device, physical, &request);
    assert(core.pushDescriptor == !!(mask & 8) && base.features.shaderStorageImageExtendedFormats == !!(mask & 4));
    assert(v12.shaderFloat16 == !!(mask & 2) && fp.shaderFloat16 == !!(mask & 2));
}

static void check_capacity(void)
{
    const VkDeviceCreateInfo empty = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    for (unsigned i = 0; i < N; ++i)
        pc5_fsr_register(&devices[i], adapters, &empty);
    for (unsigned i = 0; i < N; ++i)
        assert(__wine_pc5_fsr4_features(&devices[i], adapters) == 16);
    register_pair(&devices[2 * N], adapters, 1, 0);
    assert(!__wine_pc5_fsr4_features(&devices[2 * N], adapters));
    pc5_fsr_forget(&devices[N - 1]);
    register_pair(&devices[N], adapters, 3, 0);
    for (unsigned i = 0; i + 1 < N; ++i)
        assert(__wine_pc5_fsr4_features(&devices[i], adapters) == 16);
    for (unsigned i = 1; i < N; ++i)
        register_pair(&devices[N + i], adapters, i % 2 ? 10 : 3, i % 4);
    register_pair(&devices[2 * N], adapters, 15, 3);
    assert(!__wine_pc5_fsr4_features(&devices[2 * N], adapters));
    for (unsigned i = 0; i < N; ++i)
    {
        assert(!__wine_pc5_fsr4_features(&devices[i], adapters));
        pc5_fsr_forget(&devices[i]);
        assert(__wine_pc5_fsr4_features(&devices[N + i], adapters) == (i % 2 ? 26u : 19u));
    }
    for (unsigned i = 0; i < N; ++i)
        pc5_fsr_forget(&devices[N + i]);
}

static void *worker(void *ptr)
{
    VkDevice d = ptr;
    for (unsigned i = 0; i < 512; ++i)
    {
        unsigned mask = i & 15, adapter = (i / 64) % 2;
        register_pair(d, &adapters[adapter], mask, (i / 16) % 4);
        assert(__wine_pc5_fsr4_features(d, &adapters[adapter]) == (16 | mask));
        assert(!__wine_pc5_fsr4_features(d, &adapters[adapter ^ 1]));
        pc5_fsr_forget(d);
        assert(!__wine_pc5_fsr4_features(d, &adapters[adapter]));
    }
    return NULL;
}

int main(void)
{
    pthread_t threads[8];
    assert(!__wine_pc5_fsr4_features(NULL, NULL));
    check_capacity();
    for (unsigned i = 0; i < ARRAY_SIZE(threads); ++i)
        assert(!pthread_create(&threads[i], NULL, worker, &devices[i]));
    for (unsigned i = 0; i < ARRAY_SIZE(threads); ++i)
        assert(!pthread_join(threads[i], NULL));
    for (unsigned i = 0; i < N; ++i)
        assert(!pc5_fsr_devices[i].device);
    printf("WineVulkan FFX: 16 request masks, 4 feature chains, %u slots, 4096 device lifetimes passed\n", (unsigned)N);
    return 0;
}
