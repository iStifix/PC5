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
    int64_t flip_argument;
    struct { bool held, pending; int64_t argument; } buffer[10];
};
static struct wsi_videoout_output videoout_output;
static unsigned vblanks, signals, status_reads;
static int64_t shown;
static bool release_pending;
#define PS5_VIDEO_OUT_FLIP_STATUS_WORDS 16
#define PS5_VIDEO_OUT_FLIP_STATUS_SHOWN_ARGUMENT 3

static int sceVideoOutGetFlipStatus(int handle, uint64_t *status)
{
    assert(handle == videoout_output.handle && videoout_output.lock == 1);
    ++status_reads;
    status[PS5_VIDEO_OUT_FLIP_STATUS_SHOWN_ARGUMENT] = shown;
    return 0;
}

static void sceVideoOutWaitVblank(int handle)
{
    assert(handle == videoout_output.handle && !videoout_output.lock);
    assert(!release_pending && shown < videoout_output.flip_argument && !vblanks);
    ++vblanks;
    ++shown;
}

static int queue_signal(void)
{
    assert(release_pending && videoout_output.lock == 1 && !signals);
    ++signals;
    videoout_output.buffer[6].pending = false;
    return 0;
}

#define wsi_swapchain_from_handle(h) ((struct wsi_swapchain *)(uintptr_t)(h))
#define os_time_get_absolute_timeout(t) (t)
#define os_time_get_nano() UINT64_C(200)
#define videoout_hidden_out_of_date_locked(c) ((c)->retired)
#define mtx_lock(l) assert(!(*(l))++)
#define mtx_unlock(l) assert((*(l))-- == 1)
#define MIN2(a,b) ((a)<(b)?(a):(b))
#define thrd_error 2
#define u_cnd_monotonic_timedwait(c,l,t) ((void)(t),queue_signal())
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
                const unsigned extra = ((1u<<limit)-1) & ~((1u<<visible)-1);
                if (hidden) {
                    unsigned expected = 4 % limit;
                    while (held & (1u<<expected)) expected = (expected + 1) % limit;
                    assert(index == expected);
                } else if (extra & ~held) assert(index >= visible);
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

/* The latest argument is still on screen. Assign distinct flip numbers
 * to all five buffers, rotating their age order and every held/pending
 * combination. Rank writable images independently of the two scans. */
static unsigned service_cases;
static void prefer_extra(unsigned visible)
{
    struct wsi_device device = {.x11.strict_imageCount = true};
    struct wsi_videoout_swapchain chain = {
        .base={&device,5,videoout_swapchain_acquire_next_image}, .first=5
    };
    VkSemaphore own[2][2] = {{(VkSemaphore)1,(VkSemaphore)2},{(VkSemaphore)3,(VkSemaphore)4}};
    assert(wsi_videoout_lsfg_register((VkSwapchainKHR)(uintptr_t)&chain, visible, own)==visible);
    struct wsi_videoout_output *out = &videoout_output;
    *out = (struct wsi_videoout_output){.handle=42, .flip_argument=5};
    vblanks = signals = 0;
    for (unsigned rotation=0; rotation<5; ++rotation) {
        for (unsigned flags=0; flags<1024; ++flags) {
            for (shown=0; shown<=5; ++shown) {
                for (unsigned private=0; private<=1; ++private) {
                    VkAcquireNextImageInfoKHR info = {.sType=VK_STRUCTURE_TYPE_ACQUIRE_NEXT_IMAGE_INFO_KHR,
                                                      .semaphore=private ? own[0][0] : (VkSemaphore)5};
                    unsigned expected=UINT32_MAX, rank=UINT32_MAX;
                    bool any=false;
                    for (unsigned i=0; i<5; ++i) {
                        const unsigned id=chain.first+i;
                        const unsigned age=1+(i*3+rotation)%5;
                        out->buffer[id].argument=age;
                        out->buffer[id].held=(flags>>(2*i))&1;
                        out->buffer[id].pending=(flags>>(2*i+1))&1;
                        if (i>=visible && !private) continue;
                        if (out->buffer[id].held || out->buffer[id].pending) continue;
                        any=true;
                        if (age>=shown) continue;
                        unsigned score=age+(i<visible ? 5 : 0);
                        if (score<rank) {
                            expected=i;
                            rank=score;
                        }
                    }
                    status_reads=0;
                    uint32_t index=UINT32_MAX;
                    VkResult status=chain.base.acquire_next_image(&chain.base,&info,&index);
                    assert(status==(expected==UINT32_MAX ? VK_NOT_READY : VK_SUCCESS));
                    assert(index==expected && !out->lock && !vblanks && !signals);
                    assert(status_reads==(unsigned)any);
                    ++service_cases;
                }
            }
        }
    }
}

/* A public image is on screen, and only a later private flip can
 * displace it. The submit thread has already sent its notification. */
static void scanout(unsigned visible, unsigned next)
{
    struct wsi_device device = {.x11.strict_imageCount = true};
    struct wsi_videoout_swapchain chain = {
        .base={&device,5,videoout_swapchain_acquire_next_image}, .first=5
    };
    VkSemaphore own[2][2] = {{(VkSemaphore)1,(VkSemaphore)2},{(VkSemaphore)3,(VkSemaphore)4}};
    assert(wsi_videoout_lsfg_register((VkSwapchainKHR)(uintptr_t)&chain, visible, own)==visible);
    struct wsi_videoout_output *out = &videoout_output;
    *out = (struct wsi_videoout_output){.handle=42, .flip_argument=91};
    shown = 90;
    release_pending = false;
    status_reads = vblanks = signals = 0;
    out->buffer[5].argument = shown;
    for (unsigned i=1; i<visible; ++i) out->buffer[5+i].held = true;
    out->buffer[5+next].argument = shown+1;
    VkAcquireNextImageInfoKHR info = {.sType=VK_STRUCTURE_TYPE_ACQUIRE_NEXT_IMAGE_INFO_KHR,
                                      .semaphore=(VkSemaphore)5};
    uint32_t index = UINT32_MAX;
    assert(chain.base.acquire_next_image(&chain.base,&info,&index)==VK_NOT_READY);
    assert(index == UINT32_MAX && !vblanks && !signals && !out->lock && status_reads==1);
    info.timeout = UINT64_MAX;
    assert(chain.base.acquire_next_image(&chain.base,&info,&index)==VK_SUCCESS);
    assert(index==0 && out->buffer[5].held && shown==91 && status_reads==3);
    assert(vblanks==1 && !signals && !out->lock);

    /* A merely queued private present has not reached VideoOut yet.
     * Keep waiting for a queue notification instead of a vblank. */
    release_pending = true;
    status_reads = vblanks = 0;
    out->buffer[5].argument = shown;
    out->buffer[5].held = out->buffer[6].held = false;
    out->buffer[6].pending = true;
    out->buffer[5+next].argument = 0;
    out->buffer[5+next].pending = true;
    assert(chain.base.acquire_next_image(&chain.base,&info,&index)==VK_SUCCESS);
    assert(index==1 && !out->buffer[5].held && out->buffer[6].held);
    assert(!vblanks && signals==1 && !out->lock && status_reads==2);
}

int main(void)
{
    for (uint32_t n=2; n<=5; ++n)
        for (unsigned mode=0;mode<16;++mode)
            run(n,mode&1,2+((mode>>1)&1),mode&4,mode&8);
    struct wsi_swapchain other = {.image_count=4};
    assert(wsi_videoout_public_images(&other)==4);
    assert(wsi_videoout_lsfg_register((VkSwapchainKHR)(uintptr_t)&other,2,NULL)==4);
    for (unsigned visible=2; visible<5; ++visible)
        for (unsigned next=visible; next<5; ++next) scanout(visible,next);
    for (unsigned visible=2; visible<5; ++visible) prefer_extra(visible);
    printf("VideoOut: %u public/private selections, at most one scanout query each\n", service_cases);
    puts("VideoOut: private flip wakes public acquire at vblank, pending work waits on queue");
    printf("VideoOut: %u acquire cases with strict and normal counts, x2/x3, public and private OK\n",cases);
    return 0;
}
