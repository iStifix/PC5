/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdbool.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#define RADV_PS5 1
#define MAX2(a,b) ((a)>(b)?(a):(b))
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define PS5_VIDEO_OUT_FLIP_VSYNC 1
#define radv_ps5_latency_enabled 0
#define p_atomic_add(p,n) ((void)(n))
typedef int mtx_t, thrd_t;
struct u_cnd_monotonic { int dummy; };
struct wsi_device { PFN_vkWaitForFences WaitForFences; };
struct wsi_swapchain { const struct wsi_device *wsi; VkDevice device; VkFence *fences, *videoout_completed; };
struct wsi_videoout_swapchain {
    struct wsi_swapchain base;
    VkSemaphore generation[2][2];
    VkFence completed[5];
    uint64_t present_ns;
    uint32_t first, in_flight;
    bool presented, retired, hidden;
};
enum { thrd_success=0 };
#define thrd_create(t,f,a) (thrd_success)
#define videoout_hidden_out_of_date_locked(c) ((c)->retired)
#define videoout_cap_refreshes_locked(o) 1
#define videoout_pace_locked(o) ((void)(o))
#define sceVideoOutWaitVblank(h) ((void)(h))
#define u_cnd_monotonic_wait(c,m) assert(0)
#define u_cnd_monotonic_broadcast(c) ((void)(c))
static void mtx_lock(mtx_t *m) { assert(!*m); *m=1; }
static void mtx_unlock(mtx_t *m) { assert(*m); *m=0; }
static uint64_t os_time_get_nano(void) { return 123456789; }
static int sceVideoOutSubmitFlip(int32_t handle,int32_t index,uint32_t mode,int64_t arg);
#include "present.inc"

static unsigned waited, submitted;
static VkFence lost;
static int refuse;
static VkResult VKAPI_CALL wait_fence(VkDevice device,uint32_t n,const VkFence *f,VkBool32 all,uint64_t timeout)
{
    assert(!videoout_output.lock && n==1 && *f && all && timeout==UINT64_MAX);
    ++waited;
    return *f==lost ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}
static int sceVideoOutSubmitFlip(int32_t handle,int32_t index,uint32_t mode,int64_t arg)
{
    assert(videoout_output.lock && handle==3 && mode==1 && videoout_output.buffer[index].pending);
    ++submitted;
    return index==refuse ? -1 : 0;
}

static void run(int rejected)
{
    static const struct wsi_device wsi={wait_fence};
    struct wsi_videoout_swapchain chain={.first=5}, other={.first=0};
    VkFence fences[5],replacement[5];
    for(unsigned i=0;i<5;i++) {
        fences[i]=(VkFence)(uintptr_t)(10+i);
        replacement[i]=(VkFence)(uintptr_t)(20+i);
    }
    chain.base=(struct wsi_swapchain){&wsi,VK_NULL_HANDLE,fences,chain.completed};
    other.base=(struct wsi_swapchain){&wsi,VK_NULL_HANDLE,replacement,other.completed};
    videoout_output=(struct wsi_videoout_output){.handle=3};
    waited=submitted=0;
    refuse=rejected;
    lost=replacement[0]; /* terminates worker, drains unconfirmed references */
    for(unsigned i=0;i<5;i++) {
        videoout_output.buffer[chain.first+i].held=true;
        assert(videoout_swapchain_queue_present_impl(&chain.base,i,0,NULL)==VK_SUCCESS);
        assert(!chain.completed[i] && videoout_output.buffer[chain.first+i].pending);
    }
    for(unsigned i=0;i<2;i++)
        assert(videoout_swapchain_queue_present_impl(&other.base,i,0,NULL)==VK_SUCCESS);
    assert(!videoout_flip_thread(NULL));
    assert(waited==6 && submitted==5 && videoout_output.failure==VK_ERROR_DEVICE_LOST);
    assert(!chain.in_flight && !other.in_flight && !videoout_output.queue_count);
    for(unsigned i=0;i<5;i++) {
        assert(!other.completed[i]);
        assert(chain.completed[i]==((int)i+5==refuse ? VK_NULL_HANDLE : fences[i]));
    }
    waited=0;
    for(unsigned i=0;i<5;i++) {
        assert(wsi_wait_throttle_fence(&wsi,VK_NULL_HANDLE,&chain.base,i)==VK_SUCCESS);
        assert(!chain.completed[i]);
    }
    assert(waited==(unsigned)(refuse>=0));
    unsigned before=waited;
    for(unsigned i=0;i<5;i++)
        assert(wsi_wait_throttle_fence(&wsi,VK_NULL_HANDLE,&chain.base,i)==VK_SUCCESS);
    assert(waited==before+5);
    /* A stale handle, an uncompleted submission and a hidden chain must all wait. */
    other.completed[0]=fences[0];
    assert(wsi_wait_throttle_fence(&wsi,VK_NULL_HANDLE,&other.base,0)==VK_ERROR_DEVICE_LOST);
    assert(!other.completed[0]);
    assert(wsi_wait_throttle_fence(&wsi,VK_NULL_HANDLE,&other.base,1)==VK_SUCCESS);
    chain.base.videoout_completed=NULL;
    assert(wsi_wait_throttle_fence(&wsi,VK_NULL_HANDLE,&chain.base,3)==VK_SUCCESS);
    assert(waited==before+8);
}
int main(void)
{
    run(-1);
    run(7);
    puts("VideoOut completion: single-use proof, private images, stale handles, failures and chain drain passed");
    return 0;
}
