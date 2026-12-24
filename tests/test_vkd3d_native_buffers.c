/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#define VKD3D_BINDLESS_MUTABLE_EMBEDDED 0x200
struct vkd3d_bindless_state {
    unsigned int flags;
#include "members.inc"
};
struct vkd3d_vk_device_procs { unsigned calls; };
struct d3d12_device {
    struct vkd3d_bindless_state bindless_state;
    struct vkd3d_vk_device_procs vk_procs;
    unsigned vk_device;
};
struct features {
    VkPhysicalDeviceVulkan12Properties vulkan_1_2_properties;
    VkPhysicalDeviceProperties2 properties2;
};
static bool defer;
static bool vkd3d_get_env_var(const char *name, char *value, size_t size)
{
    assert(!strcmp(name, "PW_VK_DEFER_DESCRIPTORS") && size > 1);
    *value = 0;
    return defer;
}
static bool available(struct features *device_info, unsigned flags)
{
    struct vkd3d_bindless_state state = {.flags = flags}, *bindless_state = &state;
#include "eligibility.inc"
    return state.pc5_native_buffers;
}

/* Independent element sizes. In particular, 96-bit texels are 12 bytes
 * and the UAV counter descriptor addresses a different resource. */
static const struct { VkFormat fmt; unsigned bytes; } formats[] = {
    {VK_FORMAT_R8_UINT,1}, {VK_FORMAT_R8_UNORM,1}, {VK_FORMAT_R16_UINT,2},
    {VK_FORMAT_R16_SFLOAT,2}, {VK_FORMAT_R32_UINT,4}, {VK_FORMAT_R32_SFLOAT,4},
    {VK_FORMAT_R32_SINT,4}, {VK_FORMAT_R16G16_SFLOAT,4}, {VK_FORMAT_R8G8B8A8_UNORM,4},
    {VK_FORMAT_R32G32_UINT,8}, {VK_FORMAT_R32G32_SFLOAT,8},
    {VK_FORMAT_R16G16B16A16_SFLOAT,8}, {VK_FORMAT_R32G32B32_UINT,12},
    {VK_FORMAT_R32G32B32_SFLOAT,12}, {VK_FORMAT_R32G32B32A32_UINT,16},
    {VK_FORMAT_R32G32B32A32_SFLOAT,16}
};
#define N(a) (sizeof(a)/sizeof((a)[0]))
static _Thread_local unsigned calls;
static void reference(unsigned device, VkDescriptorType type, const VkDescriptorAddressInfoEXT *a, void *dst)
{
    unsigned stride = 0;
    for (unsigned i = 0; i < N(formats); ++i)
        if (formats[i].fmt == a->format) stride = formats[i].bytes;
    uint64_t base = (a->address & UINT64_C(0xffffffffffff)) | ((uint64_t)stride << 48);
    uint32_t fields[2] = {stride ? (uint32_t)a->range / stride : (uint32_t)((a->range+3)/4)*4,
                         0x21000000u | device << 16 | (unsigned)type << 10 | (unsigned)a->format};
    if (device == 9) fields[0] ^= 0x80;
    if (device == 10) fields[1] = 0;
    memcpy(dst, &base, 8);
    memcpy((char *)dst + 8, fields, 8);
}
static void vkGetDescriptorEXT(unsigned device, const VkDescriptorGetInfoEXT *info, size_t size, void *dst)
{
    assert(info->sType == VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT && !info->pNext);
    assert(size == 16 || size == 32);
    ++calls;
    const VkDescriptorAddressInfoEXT *a;
    switch (info->type) {
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: a = info->data.pUniformBuffer; break;
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: a = info->data.pStorageBuffer; break;
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: a = info->data.pUniformTexelBuffer; break;
    default: assert(info->type == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER); a = info->data.pStorageTexelBuffer; break;
    }
    reference(device, info->type, a, dst);
    if (size > 16) memset((char *)dst+16, 0x91, size-16);
}
#define VK_CALL(cmd) ((void)vk_procs, cmd)
#define INFO(...) ((void)0)
#include "encoder.inc"

static unsigned check(struct d3d12_device *device, VkDescriptorType type, VkFormat format,
        uint64_t va, uint64_t length, size_t size)
{
    unsigned before = calls;
    VkDescriptorAddressInfoEXT a = {.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT,
                                    .address=va, .range=length, .format=format};
    unsigned char want[64], got[64];
    memset(want, 0xed, sizeof(want));
    memset(got, 0xed, sizeof(got));
    reference(device->vk_device, type, &a, want+7);
    if (size > 16) memset(want+23, 0x91, size-16);
    vkd3d_pc5_buffer_descriptor(device, type, &a, size, got+7);
    assert(!memcmp(want, got, sizeof(got)));
    return calls - before;
}
static void *worker(void *arg)
{
    struct d3d12_device *d = arg;
    for (unsigned i = 0; i < 2048; ++i) {
        uint64_t va = (UINT64_C(0x12345678) + i * UINT64_C(0x1234567)) & ~UINT64_C(255);
        check(d, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_FORMAT_UNDEFINED, va, 4 + i, 16);
        check(d, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_FORMAT_UNDEFINED, va, 256, 16);
        for (unsigned j = 0; j < N(formats); ++j) {
            check(d, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, formats[j].fmt, va, 256+i, 16);
            check(d, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, formats[j].fmt, va+4096, 256+i, 16);
        }
    }
    return NULL;
}
int main(void)
{
    const unsigned mode = VKD3D_BINDLESS_MUTABLE_EMBEDDED;
    struct features info = {0};
    info.vulkan_1_2_properties.driverID = VK_DRIVER_ID_MESA_RADV;
    info.properties2.properties.vendorID = 0x1002;
    strcpy(info.properties2.properties.deviceName, "PlayStation 5 GPU (RADV NAVI21)");
    assert(available(&info, mode) && !available(&info, 0));
    defer = true;
    assert(!available(&info, mode));
    defer = false;
    info.properties2.properties.vendorID = 1;
    assert(!available(&info, mode));
    info.properties2.properties.vendorID = 0x1002;
    info.vulkan_1_2_properties.driverID = VK_DRIVER_ID_AMD_PROPRIETARY;
    assert(!available(&info, mode));
    info.vulkan_1_2_properties.driverID = VK_DRIVER_ID_MESA_RADV;
    strcpy(info.properties2.properties.deviceName, "GPU (RADV NAVI21)");
    assert(!available(&info, mode));
    struct d3d12_device d = {.vk_device=1, .bindless_state.pc5_native_buffers=true};
    worker(&d);
    assert(calls == N(formats)*2 + 2);
    unsigned initial = calls;
    worker(&d);
    assert(initial == calls);
    const VkDescriptorType raw = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    assert(!check(&d, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, VK_FORMAT_R32_UINT, 0x2000, 4, 16));
    assert(!check(&d, raw, 0, (UINT64_C(1)<<47)-4, 4, 16));
    assert(check(&d, raw, 0, (UINT64_C(1)<<47)-4, 8, 16));
    assert(check(&d, raw, 0, UINT64_C(1)<<47, 4, 16));
    assert(check(&d, raw, 0, 0, 4, 16) && check(&d, raw, 0, 256, 0, 16));
    assert(check(&d, raw, 0, 256, UINT32_MAX, 16) && check(&d, raw, 0, 256, VK_WHOLE_SIZE, 16));
    assert(check(&d, raw, 0, 256, 256, 32));
    assert(check(&d, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 0, 257, 256, 16));
    assert(check(&d, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, VK_FORMAT_R16_SNORM, 256, 32, 16));
    assert(check(&d, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, VK_FORMAT_R32_UINT, 256, 3, 16));
    d.bindless_state.pc5_native_buffers = false;
    assert(check(&d, raw, 0, 256, 256, 16));
    for (unsigned id = 9; id <= 10; ++id) {
        struct d3d12_device changed = {.vk_device=id, .bindless_state.pc5_native_buffers=true};
        for (unsigned i=0; i<3; ++i) assert(check(&changed, raw, 0, 256, 256, 16));
    }
    pthread_t threads[6];
    struct d3d12_device shared = {.vk_device=5, .bindless_state.pc5_native_buffers=true};
    for (unsigned i=0; i<N(threads); ++i) assert(!pthread_create(threads+i, NULL, worker, &shared));
    for (unsigned i=0; i<N(threads); ++i) assert(!pthread_join(threads[i], NULL));
    printf("buffer descriptors: %u initial encodings, %zu warm calls bypassed, six concurrent writers OK\n",
            initial, (N(formats)*2+2)*2048);
    return 0;
}
