/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wsi_common_videoout_scale.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define VK_FROM_HANDLE(type, name, value) struct type *name = (value)
#define vk_find_struct_const(p, type) ((const VkImageUsageFlags2CreateInfoKHR *)(p))
typedef void VkIcdSurfaceBase;
struct instance { struct { bool EXT_swapchain_colorspace; } enabled_extensions; };
struct vk_physical_device { struct instance *instance; };
struct wsi_device {
    struct vk_physical_device *pdevice;
    void (*GetPhysicalDeviceFormatProperties)(struct vk_physical_device *, VkFormat, VkFormatProperties *);
    bool GetMemoryHostPointerPropertiesEXT;
};

enum { VIDEOOUT_SETS = 3 };
struct wsi_videoout_output {
    int lock, handle;
    bool hdr_refused;
    uint32_t set_count;
    struct { VkExtent2D extent; bool cpu, hdr; } set[VIDEOOUT_SETS];
};
static struct wsi_videoout_output videoout_output;
static const VkExtent2D videoout_extent = {3840, 2160};
static unsigned probes;
static VkFormatFeatureFlags features = UINT32_MAX;
static void mtx_lock(int *lock) { assert(!*lock); *lock = 1; }
static void mtx_unlock(int *lock) { assert(*lock); *lock = 0; }
static void videoout_settle_modes(void) { assert(!videoout_output.lock); }
static void properties(struct vk_physical_device *dev, VkFormat format, VkFormatProperties *out)
{
    assert(dev && format == VK_FORMAT_A2B10G10R10_UNORM_PACK32);
    out->optimalTilingFeatures = features;
}
#ifdef __PROSPERO__
static uint64_t capability;
static int error;
static int sceVideoOutGetDeviceCapabilityInfo_(int32_t handle, uint64_t *info, size_t size)
{
    assert(videoout_output.lock && handle == 23 && size == 8 && info[0] == 0);
    ++probes;
    *info = capability;
    return error;
}
#endif
#include "video.inc"

static void formats(struct wsi_device *wsi, uint32_t expected)
{
    VkSurfaceFormatKHR a[3] = {0};
    VkSurfaceFormat2KHR b[3] = {0};
    for (unsigned i = 0; i < 3; ++i) {
        b[i].sType = VK_STRUCTURE_TYPE_SURFACE_FORMAT_2_KHR;
        b[i].pNext = &a[i];
    }
    uint32_t n = 0;
    assert(videoout_surface_get_formats(NULL, wsi, &n, NULL) == VK_SUCCESS && n == expected);
    assert(videoout_surface_get_formats2(NULL, wsi, NULL, &n, NULL) == VK_SUCCESS && n == expected);
    n = 1;
    assert(videoout_surface_get_formats(NULL, wsi, &n, a) == VK_INCOMPLETE && n == 1);
    assert(videoout_surface_get_formats2(NULL, wsi, NULL, &n, b) == VK_INCOMPLETE && n == 1);
    n = 3;
    assert(videoout_surface_get_formats(NULL, wsi, &n, a) == VK_SUCCESS && n == expected);
    assert(videoout_surface_get_formats2(NULL, wsi, NULL, &n, b) == VK_SUCCESS && n == expected);
    for (unsigned i = 0; i < n; ++i) {
        assert(b[i].sType == VK_STRUCTURE_TYPE_SURFACE_FORMAT_2_KHR && b[i].pNext == &a[i]);
        assert(b[i].surfaceFormat.format == a[i].format && b[i].surfaceFormat.colorSpace == a[i].colorSpace);
    }
    assert(a[0].format == VK_FORMAT_B8G8R8A8_UNORM && a[1].format == VK_FORMAT_B8G8R8A8_SRGB);
    assert(a[0].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR && a[1].colorSpace == a[0].colorSpace);
    if (expected == 3) {
        assert(a[2].format == VK_FORMAT_A2B10G10R10_UNORM_PACK32);
        assert(a[2].colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT);
    }
    assert(!videoout_output.lock);
}

int main(void)
{
    struct instance instance = {0};
    struct vk_physical_device physical = { &instance };
    struct wsi_device wsi = { &physical, properties, true };
    VkSwapchainCreateInfoKHR info = {
        .imageFormat = VK_FORMAT_A2B10G10R10_UNORM_PACK32,
        .imageColorSpace = VK_COLOR_SPACE_HDR10_ST2084_EXT, .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
    };
    const VkExtent2D hd = {1920, 1080}, qhd = {2560, 1440};
    videoout_output.handle = 23;
    assert(!setenv("PW_PC5_HDR", "1", 1));
    formats(&wsi, 2);
    assert(!videoout_format_accepted(&wsi, &info));
    instance.enabled_extensions.EXT_swapchain_colorspace = true;
    assert(!unsetenv("PW_PC5_HDR"));
    formats(&wsi, 2);
    assert(!setenv("PW_PC5_HDR", "0", 1));
    formats(&wsi, 2);
    assert(!setenv("PW_PC5_HDR", "1", 1));
    features &= ~VK_FORMAT_FEATURE_BLIT_DST_BIT;
    formats(&wsi, 2);
    features = UINT32_MAX;
    wsi.GetMemoryHostPointerPropertiesEXT = false;
    formats(&wsi, 2);
    wsi.GetMemoryHostPointerPropertiesEXT = true;
    assert(!probes);
#ifdef __PROSPERO__
    capability = 0x101;
    formats(&wsi, 2);
    capability = 0x181;
    error = -1;
    formats(&wsi, 2);
    error = 0;
    formats(&wsi, 3);
    videoout_output.handle = -1;
    formats(&wsi, 2);
    videoout_output.handle = 23;
    videoout_output.hdr_refused = true;
    formats(&wsi, 2);
    videoout_output.hdr_refused = false;
#else
    formats(&wsi, 2);
#endif
    assert(videoout_format_accepted(&wsi, &info));
    info.imageArrayLayers = 2;
    assert(!videoout_format_accepted(&wsi, &info));
    info.imageArrayLayers = 1;
    info.flags = VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR;
    assert(!videoout_format_accepted(&wsi, &info));
    info.flags = 0;
    VkImageUsageFlags2CreateInfoKHR u = {.sType = VK_STRUCTURE_TYPE_IMAGE_USAGE_FLAGS_2_CREATE_INFO_KHR};
    info.pNext = &u;
    assert(!videoout_format_accepted(&wsi, &info));
    u.usage = UINT64_C(1) << 40;
    assert(!videoout_format_accepted(&wsi, &info));
    u.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    assert(videoout_format_accepted(&wsi, &info));
    info.imageFormat = VK_FORMAT_A2R10G10B10_UNORM_PACK32;
    assert(!videoout_format_accepted(&wsi, &info));
    info.imageFormat = VK_FORMAT_B8G8R8A8_UNORM;
    assert(!videoout_format_accepted(&wsi, &info));
    info.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    assert(videoout_format_accepted(&wsi, &info));
    info.imageFormat = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    assert(!videoout_format_accepted(&wsi, &info));
    assert(wsi_videoout_extent_equal(videoout_scanout_extent_locked(hd, false), hd));
    assert(wsi_videoout_extent_equal(videoout_scanout_extent_locked(qhd, true), videoout_extent));
    videoout_output.set_count = 3;
    videoout_output.set[0].extent = videoout_extent;
    videoout_output.set[1].extent = hd;
    videoout_output.set[1].cpu = true;
    videoout_output.set[2].extent = hd;
    formats(&wsi, 2);
    assert(wsi_videoout_extent_equal(videoout_scanout_extent_locked(hd, false), hd));
    videoout_output.set[2].extent = videoout_extent;
    videoout_output.set[2].hdr = true;
#ifdef __PROSPERO__
    formats(&wsi, 3);
#endif
    assert(wsi_videoout_extent_equal(videoout_scanout_extent_locked(hd, false), videoout_extent));
    videoout_output.set[0].extent = hd;
    assert(wsi_videoout_extent_equal(videoout_scanout_extent_locked(videoout_extent, false), videoout_extent));
    puts("VideoOut HDR10 negotiation, color/usage pairs, display gate and scaling passed");
    return 0;
}
