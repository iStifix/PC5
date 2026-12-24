#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the real DXGI and VKD3D HDR10 queries against a changing WSI surface."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile


def block(source, signature, end="\n}"):
    pos = source.index(signature)
    return source[pos:source.index(end, pos) + len(end)]


def build(dx, vk, wine):
    def read(name):
        return (dx / "src" / name).read_text()

    exts = read("dxvk/dxvk_extensions.h")
    device, instance = exts.split("struct DxvkInstanceExtensions {")
    assert "extSwapchainColorSpace" not in device
    assert "VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME" in instance
    assert "&ext.extSwapchainColorSpace," in read("dxvk/dxvk_instance.cpp")
    adapter = read("dxvk/dxvk_adapter.cpp")
    assert "if (insExtensions.extSwapchainColorSpace)" in adapter
    assert "&devExtensions.extSwapchainColorSpace" not in adapter
    assert "VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME" in (vk / "libs/d3d12core/main.c").read_text()
    assert "VK_EXTENSION(EXT_SWAPCHAIN_COLOR_SPACE, EXT_swapchain_colorspace)" in (vk / "libs/vkd3d/device.c").read_text()
    header = (wine / "include/wine/vulkan.h").read_text()
    client = header.split("#define ALL_VK_CLIENT_INSTANCE_EXTS", 1)[1].split("#define ALL_VK_INSTANCE_EXTS", 1)[0]
    assert "USE_VK_EXT(VK_EXT_swapchain_colorspace)" in client
    assert "USE_VK_EXT(VK_EXT_hdr_metadata)" in header
    window = (wine / "dlls/win32u/vulkan.c").read_text()
    for suffix in ("KHR", "2KHR"):
        fn = "vkGetPhysicalDeviceSurfaceFormats" + suffix
        assert "instance->p_" + fn in block(window, "static VkResult win32u_" + fn + "(")
    assert "VkSwapchainCreateInfoKHR create_info_host = *create_info;" in window

    factory = read("dxgi/dxgi_factory.cpp")
    options = read("dxgi/dxgi_options.cpp")
    swap = (vk / "libs/vkd3d/swapchain.c").read_text()
    opt = options[options.index("    const auto hdr ="):options.index("    bool enableUe4Workarounds")]
    begin = swap.index("static bool dxgi_vk_swap_chain_update_formats_locked(", swap.index("static UINT STDMETHODCALLTYPE dxgi_vk_swap_chain_CheckColorSpaceSupport"))
    parts = [
        'DxgiOptions::DxgiOptions(const Config& config) {\n' + opt + '}',
        block(factory, 'static bool pc5SupportsHdr10(', '\n  }'),
        block(factory, 'static DxgiOptions pc5OutputOptions(', '\n  }'),
        block(swap[begin:], 'static bool dxgi_vk_swap_chain_update_formats_locked('),
        block(swap, 'static VkColorSpaceKHR convert_color_space(DXGI_COLOR_SPACE_TYPE dxgi_color_space)\n{'),
        block(swap, 'static bool dxgi_vk_swap_chain_supports_color_space('),
    ]
    return FIXTURE.replace("/* FUNCTIONS */", "\n".join(parts))


FIXTURE = r"""
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

using VkSurfaceKHR = unsigned;
using VkResult = int;
using VkPhysicalDevice = unsigned;
using VkColorSpaceKHR = unsigned;
using DXGI_COLOR_SPACE_TYPE = unsigned;
enum { VK_NULL_HANDLE, VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT,
    VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT,
    DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020,
    DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 };
enum { VK_SUCCESS = 0, VK_INCOMPLETE = 5 };
struct VkSurfaceFormatKHR { unsigned format, colorSpace; };
static constexpr auto fmt = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
static constexpr auto pq = VK_COLOR_SPACE_HDR10_ST2084_EXT;
static constexpr auto srgb = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
static constexpr auto hdr10 = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
static VkSurfaceFormatKHR reply[] = {{99,srgb},{fmt,pq}};
static unsigned num = 2, created, destroyed, queries, partial;
static bool cannot_create, unsupported, no_storage;
static int query(unsigned gpu, unsigned surface, uint32_t *count, VkSurfaceFormatKHR *formats) {
    assert(gpu==7 && surface==8);
    ++queries;
    if (unsupported) return -1;
    if (formats) {
        assert(*count >= num);
        std::memcpy(formats,reply,num*sizeof(*formats));
    }
    *count = num;
    if (formats && partial) { --partial; return VK_INCOMPLETE; }
    return VK_SUCCESS;
}
static void destroy(unsigned instance, unsigned surface, std::nullptr_t) {
    assert(instance==6 && surface==8);
    ++destroyed;
}
struct vkd3d_vk_device_procs {
    decltype(&query) vkGetPhysicalDeviceSurfaceFormatsKHR = query;
    decltype(&destroy) vkDestroySurfaceKHR = destroy;
    int getLoaderProc() { return 1; }
};
namespace env {
    std::string dxvk, pc5;
    std::string getEnvVar(const std::string& key) { return key == "DXVK_HDR" ? dxvk : pc5; }
}
struct Config {
    bool hdr = true;
    template<typename T> T getOption(const char *, T) const { return hdr; }
};
struct DxgiOptions { bool enableHDR; explicit DxgiOptions(const Config&); };
struct DxgiSurfaceFactory {
    DxgiSurfaceFactory(int, std::nullptr_t) {}
    int CreateSurface(unsigned instance, unsigned adapter, unsigned *surface) {
        assert(instance==6 && adapter==7);
        if (cannot_create) return -1;
        *surface=8; ++created;
        return VK_SUCCESS;
    }
};
struct DxvkInstance {
    bool extSwapchainColorSpace = true;
    unsigned adapters = 1;
    Config prefs;
    struct Adapter { unsigned handle() { return 7; } } gpu;
    vkd3d_vk_device_procs procs;
    auto& config() { return prefs; }
    auto& extensions() { return *this; }
    auto adapterCount() { return adapters; }
    auto enumAdapters(unsigned) { return &gpu; }
    auto vki() { return &procs; }
    unsigned handle() { return 6; }
};
template<typename T> using Rc = T*;
static VkSurfaceFormatKHR store[2];
struct Device {
    struct { bool EXT_swapchain_colorspace = true; } vk_info;
    VkPhysicalDevice vk_physical_device = 7;
    vkd3d_vk_device_procs vk_procs;
};
struct Queue { Device *device; };
struct dxgi_vk_swap_chain {
    Queue *queue;
    struct { unsigned Format = DXGI_FORMAT_R10G10B10A2_UNORM; } desc;
    struct {
        unsigned format_count = 0;
        size_t formats_size = 2;
        VkSurfaceFormatKHR *formats = store;
        bool lock = false;
    } properties;
    unsigned vk_surface = 8;
};
#define VK_CALL(fn) vk_procs->fn
#define vkd3d_array_reserve(...) (!no_storage)
#define pthread_mutex_lock(p) do { assert(!*(p)); *(p)=true; } while (0)
#define pthread_mutex_unlock(p) do { assert(*(p)); *(p)=false; } while (0)
#define ERR(...) ((void)0)
#define WARN(...) ((void)0)
/* FUNCTIONS */
int main() {
    DxvkInstance instance;
    auto check = [&] { bool allowed=pc5OutputOptions(&instance).enableHDR; assert(created==destroyed); return allowed; };
    Device dev; Queue queue{&dev};
    dxgi_vk_swap_chain chain{}; chain.queue=&queue;
    auto supports = [&](DXGI_COLOR_SPACE_TYPE space=hdr10) {
        bool available=dxgi_vk_swap_chain_supports_color_space(&chain,space);
        assert(!chain.properties.lock); return available;
    };
    assert(check() && supports());
    num=1;
    assert(!check() && !supports() && supports(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709));
    env::dxvk="1";
    assert(!check());
    num=2; reply[0]={fmt,srgb}; reply[1]={99,pq};
    assert(!check() && !supports());
    reply[1]={fmt,pq};
    assert(check() && supports());
    dev.vk_info.EXT_swapchain_colorspace=false;
    assert(!supports());
    dev.vk_info.EXT_swapchain_colorspace=true;
    chain.desc.Format=99;
    assert(!supports());
    chain.desc.Format=DXGI_FORMAT_R10G10B10A2_UNORM;
    unsigned old=created;
    env::dxvk="0"; assert(!check());
    env::dxvk=""; env::pc5="0"; assert(!check());
    env::pc5="1"; instance.prefs.hdr=false; assert(!check());
    instance.prefs.hdr=true; instance.extSwapchainColorSpace=false; assert(!check());
    instance.extSwapchainColorSpace=true; instance.adapters=0; assert(!check());
    instance.adapters=2; assert(!check());
    instance.adapters=1; cannot_create=true; assert(!check());
    assert(created==old);
    cannot_create=false; unsupported=true; assert(!check() && !supports());
    unsupported=false; num=0; assert(!check() && !supports());
    num=2; partial=1; assert(!check());
    partial=1; queries=0; assert(supports() && queries==4);
    partial=2; queries=0; assert(!supports() && queries==4);
    no_storage=true; assert(!supports());
    no_storage=false; assert(supports() && check());
    std::puts("PC5 HDR10 passed instance, PQ format, SDR, opt-outs, hotplug, short and failed WSI replies");
}
"""


def main():
    cache = Path(sys.argv[1])
    code = build(cache / "dxvk-source", cache / "vkd3d-proton-source", cache / "prospero-win/.deps/wine-ps5/source")
    with tempfile.TemporaryDirectory(prefix="pc5-hdr-") as tmp:
        exe = Path(tmp) / "hdr"
        subprocess.run([os.getenv("CXX", "c++"), "-std=c++17", "-Wall", "-Wextra", "-Werror",
                        *shlex.split(os.getenv("CXXFLAGS", "-O2")), "-UNDEBUG", "-x", "c++", "-", "-o", exe],
                       input=code, text=True, check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=8)


if __name__ == "__main__":
    main()
