#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check Wine's present loop with the PS5 and desktop user drivers.

    python3 tests/test_wine_present.py .build/prospero-win/.deps/wine-ps5/source
"""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


FIXTURE = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define TRACE(...) ((void)0)
#define WARN(...) ((void)0)
#define TRACE_ON(x) 0
#define TRACE_(x) printf
#define NtGetTickCount() 0
typedef unsigned int UINT, DWORD;
typedef int BOOL, VkResult;
typedef uintptr_t VkSwapchainKHR, VkSemaphore, VkQueue;
typedef struct { unsigned width, height; } VkExtent2D;
typedef struct { int left, top, right, bottom; } RECT;
typedef struct {
    unsigned waitSemaphoreCount, swapchainCount;
    const VkSemaphore *pWaitSemaphores;
    const VkSwapchainKHR *pSwapchains;
    VkResult *pResults;
} VkPresentInfoKHR;
enum { VK_ERROR_OUT_OF_DATE_KHR = -3, VK_ERROR_OUT_OF_HOST_MEMORY = -2,
       DEVICE_LOST = -1, VK_SUCCESS, VK_SUBOPTIMAL_KHR };
struct surface { int hwnd, client; };
struct swapchain {
    struct { struct { VkSwapchainKHR swapchain; } host; } obj;
    struct surface *surface;
    VkExtent2D extents, host_limit;
};
struct vulkan_device { VkResult (*p_vkQueuePresentKHR)(VkQueue, const VkPresentInfoKHR *); };
struct vulkan_queue { struct vulkan_device *device; struct { VkQueue queue; } host; };
struct vulkan_semaphore { struct { VkSemaphore semaphore; } host; };
#define vulkan_queue_from_handle(x) ((struct vulkan_queue *)(x))
#define vulkan_semaphore_from_handle(x) ((struct vulkan_semaphore *)(x))
#define swapchain_from_handle(x) ((struct swapchain *)(x))
#define get_dpi_for_window(hwnd) 1

static unsigned updates, presents, cursors, checks, calls;
static int get_surface_rect(int hwnd, RECT *rect, unsigned dpi)
{
    assert(calls && dpi == 1);
    checks++;
    *rect = (RECT){0, 0, hwnd, 1080};
    return hwnd != 0;
}
#ifdef WINE_PS5_USER_DRIVER
static void *vulkan_handle;
void ps5drv_vulkan_cursor(void *handle) { assert(handle == vulkan_handle); cursors++; }
#endif
void client_surface_update(int client) { assert(client && !calls); updates++; }
void client_surface_present(int client) { assert(client && calls); presents++; }

static VkResult host_present(VkQueue queue, const VkPresentInfoKHR *info)
{
    assert(queue == 42 && info->pWaitSemaphores[0] == 73);
    for (unsigned i = 0; i < info->swapchainCount; i++)
        assert(info->pSwapchains[i] == i + 100);
    calls++;
    if (info->pResults) info->pResults[2] = DEVICE_LOST;
    return VK_SUCCESS;
}
"""

TEST = r"""
int main(void)
{
    struct vulkan_device device = {host_present};
    struct vulkan_queue queue = {&device, {42}};
    struct vulkan_semaphore semaphore = {{73}};
    VkSemaphore wait = (uintptr_t)&semaphore;
    struct surface windows[] = {{1920, 1}, {1280, 2}, {0, 3}, {0, 4}, {1928, 5}};
    struct swapchain chains[5] = {0};
    VkSwapchainKHR handles[5];
    VkResult results[5] = {0};
    VkPresentInfoKHR info = {1, 5, &wait, handles, results};
    for (unsigned i = 0; i < 5; i++) {
        chains[i].surface = &windows[i];
        chains[i].obj.host.swapchain = i + 100;
        chains[i].extents = chains[i].host_limit = (VkExtent2D){1920,1080};
        handles[i] = (uintptr_t)&chains[i];
    }
    assert(win32u_vkQueuePresentKHR((uintptr_t)&queue, &info) == VK_ERROR_OUT_OF_DATE_KHR);
    assert(calls == 1 && checks == 4);
    assert(results[0] == VK_SUCCESS && results[1] == VK_SUBOPTIMAL_KHR);
    assert(results[2] == DEVICE_LOST && results[3] == VK_ERROR_OUT_OF_DATE_KHR);
#ifdef WINE_PS5_USER_DRIVER
    assert(!updates && !presents && cursors == 1 && results[4] == VK_SUCCESS);
#else
    assert(updates == 5 && presents == 5 && !cursors && results[4] == VK_SUBOPTIMAL_KHR);
#endif
    calls = 0;
    wait = (uintptr_t)&semaphore;
    info = (VkPresentInfoKHR){1, 2, &wait, handles, NULL};
    assert(win32u_vkQueuePresentKHR((uintptr_t)&queue, &info) == VK_SUBOPTIMAL_KHR);
    assert(calls == 1 && checks == 6);
    return 0;
}
"""


def main():
    src = (Path(sys.argv[1]) / "dlls/win32u/vulkan.c").read_text()

    def function(signature):
        start = src.index(signature)
        return src[start:src.index("\n}", start) + 2]

    code = "\n".join((FIXTURE, "#ifdef __PROSPERO__", function("static void ps5_surface_limit("),
                      "#endif", function("static BOOL extents_equals("),
                      function("static BOOL swapchain_matches_rect("),
                      function("static VkResult win32u_vkQueuePresentKHR("), TEST))
    with tempfile.TemporaryDirectory(prefix="pc5-present-") as temp:
        out = Path(temp) / "present"
        for flags in ([], ["-DWINE_PS5_USER_DRIVER", "-D__PROSPERO__"]):
            subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Werror", *flags,
                            *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", "-x", "c", "-", "-o", out],
                           input=code, text=True, check=True)
            subprocess.run([out], check=True, timeout=10)
    print("Wine VideoOut and desktop present callbacks, resize and result handling passed")


if __name__ == "__main__":
    main()
