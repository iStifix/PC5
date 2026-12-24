/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define MAX2(x,y) ((x)>(y)?(x):(y))
struct wsi_device { struct { bool strict_imageCount; } x11; };
struct wsi_swapchain {
    struct wsi_device *wsi;
    uint32_t image_count;
    VkResult (*acquire_next_image)(struct wsi_swapchain *, const VkAcquireNextImageInfoKHR *, uint32_t *);
};
struct wsi_videoout_swapchain {
    struct wsi_swapchain base;
    uint32_t public_count;
    VkSemaphore generation[2][2];
    uint32_t first, hidden_next;
    bool retired, hidden;
    struct { bool acquired; } images[5];
};
struct wsi_videoout_output {
    int handle, lock, changed, failure;
    struct { bool held, pending; int64_t argument; } buffer[10];
};
static struct wsi_videoout_output videoout_output;

#define wsi_swapchain_from_handle(h) ((struct wsi_swapchain *)(uintptr_t)(h))
#define os_time_get_absolute_timeout(t) (t)
#define os_time_get_nano() UINT64_C(200)
#define videoout_hidden_out_of_date_locked(c) ((c)->retired)
#define videoout_shown_argument_locked() 0
#define mtx_lock(l) assert(!(*(l))++)
#define mtx_unlock(l) assert((*(l))-- == 1)
#define sceVideoOutWaitVblank(h) ((void)(h),assert(0))
#define MIN2(a,b) ((a)<(b)?(a):(b))
#define thrd_error 2
#define u_cnd_monotonic_timedwait(c,l,t) ((void)(t),assert(0),thrd_error)
#include "video.inc"

static unsigned cases;
static void run(uint32_t requested, bool strict, unsigned factor, bool hidden, bool registration)
{
    struct wsi_device device = {.x11.strict_imageCount = strict};
    uint32_t visible = MAX2(requested, strict ? 2u : 3u);
    uint32_t physical = MIN2(MAX2(requested + factor - 1, visible),5u);
    struct wsi_videoout_swapchain chain = {.base={&device,physical,videoout_swapchain_acquire_next_image},
                                           .first = 5, .hidden=hidden};
    VkSwapchainKHR handle = (VkSwapchainKHR)(uintptr_t)&chain;
    VkSemaphore own[2][2] = {{(VkSemaphore)1,(VkSemaphore)2},{(VkSemaphore)3,(VkSemaphore)4}};
    if (factor == 2) own[0][1] = own[1][1] = VK_NULL_HANDLE;
    assert(wsi_videoout_public_images(&chain.base) == physical);
    assert(wsi_videoout_lsfg_register(handle, requested, registration ? own : NULL) == visible);
    assert(wsi_videoout_public_images(&chain.base) == visible && chain.base.image_count == physical);
    for (unsigned held=0; held < (1u<<physical); ++held) {
        for (unsigned s=0; s<6; ++s) {
            VkAcquireNextImageInfoKHR info = {.sType=VK_STRUCTURE_TYPE_ACQUIRE_NEXT_IMAGE_INFO_KHR,
                                              .semaphore=(VkSemaphore)(uintptr_t)s};
            bool private = registration && (s == 1 || s == 3 || (factor == 3 && (s == 2 || s == 4)));
            uint32_t limit = private ? physical : visible;
            chain.hidden_next = 4;
            for (unsigned i=0; i<physical; ++i) {
                chain.images[i].acquired = (held >> i) & 1;
                videoout_output.buffer[chain.first+i].held = (held >> i) & 1;
            }
            uint32_t index=UINT32_MAX;
            VkResult status = chain.base.acquire_next_image(&chain.base,&info,&index);
            assert(!videoout_output.lock);
            if ((~held) & ((1u<<limit)-1)) {
                assert(status == VK_SUCCESS && index < limit && !(held & (1u<<index)));
            } else {
                assert(status == VK_NOT_READY && index == UINT32_MAX);
            }
            ++cases;
        }
    }
    chain.retired = true;
    VkAcquireNextImageInfoKHR info = {.semaphore=own[0][0]};
    uint32_t index = UINT32_MAX;
    assert(chain.base.acquire_next_image(&chain.base,&info,&index)==VK_ERROR_OUT_OF_DATE_KHR);
    assert(index == UINT32_MAX && !videoout_output.lock);
}

int main(void)
{
    for (uint32_t n=2; n<=5; ++n)
        for (unsigned mode=0;mode<16;++mode)
            run(n,mode&1,2+((mode>>1)&1),mode&4,mode&8);
    struct wsi_swapchain other = {.image_count=4};
    assert(wsi_videoout_public_images(&other)==4);
    assert(wsi_videoout_lsfg_register((VkSwapchainKHR)(uintptr_t)&other,2,NULL)==4);
    printf("VideoOut: %u acquire cases with strict and normal counts, x2/x3, public and private OK\n",cases);
    return 0;
}
