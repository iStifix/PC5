#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compile both production Wine Submit2 entry points with checked host handles."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


TEST = r"""
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#define __PROSPERO__ 1
#define TRACE(...) ((void)0)
#define FIXME(...) (++diagnostics)
typedef int VkResult;
typedef uintptr_t VkFence, VkQueue;
typedef struct VkBaseOutStructure { unsigned sType; struct VkBaseOutStructure *pNext; } VkBaseOutStructure;
typedef VkBaseOutStructure VkWin32KeyedMutexAcquireReleaseInfoKHR;
enum { VK_STRUCTURE_TYPE_FRAME_BOUNDARY_EXT=1, VK_STRUCTURE_TYPE_FRAME_BOUNDARY_TENSORS_ARM,
       VK_STRUCTURE_TYPE_LATENCY_SUBMISSION_PRESENT_ID_NV, VK_STRUCTURE_TYPE_PERFORMANCE_QUERY_SUBMIT_INFO_KHR,
       VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR };
typedef struct { uintptr_t commandBuffer; const void *pNext; } VkCommandBufferSubmitInfo;
typedef struct { uintptr_t semaphore; const void *pNext; uint64_t value; } VkSemaphoreSubmitInfo;
typedef struct {
    unsigned sType; VkBaseOutStructure *pNext;
    uint32_t commandBufferInfoCount, waitSemaphoreInfoCount, signalSemaphoreInfoCount;
    const VkCommandBufferSubmitInfo *pCommandBufferInfos;
    const VkSemaphoreSubmitInfo *pWaitSemaphoreInfos, *pSignalSemaphoreInfos;
} VkSubmitInfo2;
typedef VkResult (*PFN_vkQueueSubmit2)(VkQueue, uint32_t, const VkSubmitInfo2 *, VkFence);
struct vulkan_device { PFN_vkQueueSubmit2 p_vkQueueSubmit2, p_vkQueueSubmit2KHR; };
struct vulkan_queue { struct { VkQueue queue; } host; struct vulkan_device *device; };
struct vulkan_command_buffer { struct { uintptr_t command_buffer; } host; };
struct vulkan_semaphore { struct { uintptr_t semaphore; } host; };
struct vulkan_fence { struct { uintptr_t fence; } host; };
struct mempool { unsigned used; };
static struct vulkan_queue queue;
static struct vulkan_fence f = {{71}};
static struct vulkan_command_buffer cb[] = {{{81}}, {{82}}};
static struct vulkan_semaphore sem[] = {{{91}}, {{92}}};
static int diagnostics, fences, freed, keyed, called, fail, khr;
static struct vulkan_queue *vulkan_queue_from_handle(VkQueue h) { assert(h == 1); return &queue; }
static struct vulkan_fence *vulkan_fence_from_handle(VkFence h) { assert(h == 7); ++fences; return &f; }
static struct vulkan_command_buffer *vulkan_command_buffer_from_handle(uintptr_t h)
{ assert(h == 8 || h == 9); return &cb[h-8]; }
static struct vulkan_semaphore *vulkan_semaphore_from_handle(uintptr_t h)
{ assert(h == 10 || h == 11); return &sem[h-10]; }
static void mem_free(struct mempool *p) { assert(p); ++freed; }
static int acquire_keyed_mutexes(VkBaseOutStructure *v, struct mempool *p, const VkSemaphoreSubmitInfo **s, uint32_t *c)
{ assert(v && !p->used && !*s && !*c); ++p->used; ++keyed; return fail == 1 ? -11 : 0; }
static int release_keyed_mutexes(VkBaseOutStructure *v, struct mempool *p, const VkSemaphoreSubmitInfo **s, uint32_t *c)
{ assert(v && p->used && !*s && !*c); ++keyed; return fail == 2 ? -12 : 0; }
static int driver(VkQueue q, uint32_t count, const VkSubmitInfo2 *s, VkFence fence)
{
    ++called;
    assert(q == 56 && !fail);
    if (!count) { assert(!s && !fence); return 0; }
    assert(fence == 71 && s[0].pCommandBufferInfos[0].commandBuffer == 81);
    assert(s[0].pCommandBufferInfos[1].commandBuffer == 82);
    assert(s[0].pWaitSemaphoreInfos[0].semaphore == 91 && s[0].pSignalSemaphoreInfos[0].semaphore == 92);
    assert(s[0].pWaitSemaphoreInfos[0].value == 301 && s[0].pSignalSemaphoreInfos[0].value == 302);
    if (count > 1) assert(!s[1].pNext);
    return -4;
}
static int driver_khr(VkQueue q, uint32_t count, const VkSubmitInfo2 *s, VkFence fence)
{ ++khr; return driver(q, count, s, fence); }
@CODE@
int main(void)
{
    struct vulkan_device dev = {driver, driver_khr};
    queue = (struct vulkan_queue){{56}, &dev};
    assert(!win32u_vkQueueSubmit2(1, 0, NULL, 0));
    assert(!fences && !freed && called == 1);
    for (int i = 0; i < 5; ++i) {
        VkBaseOutStructure mutex = {VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR, NULL};
        VkCommandBufferSubmitInfo cmd[] = {{8, NULL}, {9, &mutex}};
        VkSemaphoreSubmitInfo w = {10, NULL, 301}, sig = {11, NULL, 302};
        VkSubmitInfo2 s[] = {{0, NULL, 2, 1, 1, cmd, &w, &sig}, {.pNext = i >= 2 ? &mutex : NULL}};
        fail = i >= 3 ? i - 2 : 0;
        int result = i ? win32u_vkQueueSubmit2KHR(1, 2, s, 7) : win32u_vkQueueSubmit2(1, 1, s, 7);
        assert(result == (fail ? -10 - fail : -4));
        assert(fences == i+1 && diagnostics == i+1 && freed == (i >= 2 ? i-1 : 0));
    }
    assert(called == 4 && khr == 2 && keyed == 5);
    puts("Wine Submit2 passed empty, direct, multi, KHR, fence, keyed-mutex failure and device loss");
}
"""


def main():
    code = (Path(sys.argv[1]) / "dlls/win32u/vulkan.c").read_text()
    begin = code.index("static inline void pc5_convert_submit(")
    end = code.index("static HANDLE create_shared_semaphore_handle(", begin)
    with tempfile.TemporaryDirectory(prefix="pc5-submit-") as temp:
        exe = Path(temp) / "test"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-strict-aliasing",
                        "-x", "c", "-", "-o", exe], input=TEST.replace("@CODE@", code[begin:end]),
                       text=True, check=True, timeout=30)
        subprocess.run([exe], timeout=10, check=True)


if __name__ == "__main__":
    main()
