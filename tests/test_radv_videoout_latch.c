/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#define RADV_PS5 1
#define MAX2(a,b) ((a)>(b)?(a):(b))
#define MIN2(a,b) ((a)<(b)?(a):(b))
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define PS5_VIDEO_OUT_FLIP_STATUS_WORDS 16
#define PS5_VIDEO_OUT_FLIP_STATUS_SHOWN_ARGUMENT 3
#define PS5_VIDEO_OUT_FLIP_VSYNC 1
#define radv_ps5_latency_enabled 0
#define p_atomic_add(p,n) ((void)(n))
typedef int mtx_t, thrd_t;
struct u_cnd_monotonic { int unused; };
struct wsi_device { PFN_vkWaitForFences WaitForFences; };
struct wsi_videoout_swapchain {
    struct { const struct wsi_device *wsi; VkDevice device; } base;
    VkSemaphore generation[2][2];
    unsigned in_flight;
};
enum { thrd_error = 2, thrd_timedout, thrd_success };
static uint64_t tick, period;
static unsigned submits, polls, waits, vblanks, fences, wakes, stop_at;
static int64_t acknowledged, previous;
static bool frozen, status_error, wait_error, spurious, fail_fence;
static uint64_t os_time_get_nano(void) { return tick; }
static void mtx_lock(mtx_t *lock) { assert(!*lock); *lock = 1; }
static void mtx_unlock(mtx_t *lock) { assert(*lock); *lock = 0; }
static void u_cnd_monotonic_wait(struct u_cnd_monotonic *, mtx_t *);
static int u_cnd_monotonic_timedwait(struct u_cnd_monotonic *, mtx_t *, const struct timespec *);
static void u_cnd_monotonic_broadcast(struct u_cnd_monotonic *);
static int sceVideoOutGetFlipStatus(int32_t, uint64_t *);
static int sceVideoOutSubmitFlip(int32_t, int32_t, uint32_t, int64_t);
static int sceVideoOutWaitVblank(int32_t);
#include "worker.inc"

static struct wsi_videoout_swapchain chain;
static struct wsi_videoout_output *out = &videoout_output;
static uint64_t timestamps[140];
static void u_cnd_monotonic_wait(struct u_cnd_monotonic *cond, mtx_t *lock)
{
    assert(0 && "fixture terminates the worker with a final failed fence");
}
static void enqueue(unsigned i)
{
    unsigned slot = (out->queue_head + out->queue_count) % ARRAY_SIZE(out->queue);
    unsigned index = i % VIDEOOUT_BUFFERS;
    assert(!out->buffer[index].pending);
    out->buffer[index].pending = true;
    chain.in_flight++;
    out->queue_count++;
    out->queue[slot] = (struct wsi_videoout_present){
        .chain=&chain, .buffer=index, .fence=(VkFence)(uintptr_t)(i+1),
#ifndef PC5_NO_TELEMETRY
        .enqueued=tick
#endif
    };
}
static int u_cnd_monotonic_timedwait(struct u_cnd_monotonic *cond, mtx_t *lock, const struct timespec *until)
{
    assert(lock==&out->lock && cond==&out->changed);
    assert(chain.in_flight && out->buffer[out->queue[out->queue_head].buffer].pending);
    uint64_t next = (uint64_t)until->tv_sec * 1000000000 + until->tv_nsec;
    assert(next>tick && next-tick<=period);
    mtx_unlock(lock);
    ++waits;
    if (!spurious && !wait_error) {
        if (!frozen && tick/period < next/period) acknowledged = previous;
        tick = next;
    }
    mtx_lock(lock);
    return wait_error ? thrd_error : spurious ? thrd_success : thrd_timedout;
}
static void u_cnd_monotonic_broadcast(struct u_cnd_monotonic *cond)
{
    assert(out->lock && cond==&out->changed);
    ++wakes;
    if (!out->failure && submits+out->queue_count<=stop_at)
        enqueue(submits+out->queue_count);
}
static int sceVideoOutGetFlipStatus(int32_t handle, uint64_t *status)
{
    assert(out->lock && handle==42);
    ++polls;
    if (status_error) return -1;
    status[PS5_VIDEO_OUT_FLIP_STATUS_SHOWN_ARGUMENT] = acknowledged;
    return 0;
}
static int sceVideoOutSubmitFlip(int32_t handle, int32_t index, uint32_t mode, int64_t serial)
{
    assert(out->lock && handle==42 && mode==1 && index==(int32_t)(submits % VIDEOOUT_BUFFERS));
    assert(serial==previous+1 && fences==submits+1 && out->buffer[index].pending);
    if (chain.generation[0][0] && !out->fps_cap) assert(acknowledged==previous);
    previous = serial;
    timestamps[submits++] = tick;
    return 0;
}
static int sceVideoOutWaitVblank(int32_t handle)
{
    assert(handle==42 && !out->lock && out->fps_cap);
    ++vblanks;
    tick += period;
    acknowledged = previous;
    return 0;
}
static VkResult VKAPI_CALL wait_fence(VkDevice device, uint32_t count, const VkFence *fence,
                                       VkBool32 all, uint64_t timeout)
{
    assert(!out->lock && count==1 && all && timeout==UINT64_MAX);
    assert((uintptr_t)*fence==++fences);
    if (fail_fence || fences>stop_at) return VK_ERROR_DEVICE_LOST;
    return VK_SUCCESS;
}
static void init(bool high)
{
    static const struct wsi_device wsi = {wait_fence};
    *out=(struct wsi_videoout_output){.handle=42,.high_frame_rate=high};
    chain=(struct wsi_videoout_swapchain){.base.wsi=&wsi};
    period=UINT64_C(1000000000000)/(high ? 119880 : 59940);
    tick=period*100+1000;
    frozen=status_error=wait_error=spurious=fail_fence=false;
    submits=polls=waits=vblanks=fences=wakes=0;
    acknowledged=previous=0;
    stop_at=128;
}
static void fifo(bool high, unsigned cap, bool generated)
{
    init(high);
    if (generated) chain.generation[0][0]=(VkSemaphore)1;
    out->fps_cap=cap;
    for (unsigned i=0; i<3; ++i) enqueue(i);
    assert(!videoout_flip_thread(NULL));
    assert(out->failure==VK_ERROR_DEVICE_LOST && !out->lock && !chain.in_flight && !out->queue_count);
    assert(wakes==129 && submits==128 && fences==129 && previous==128);
    if (generated && !cap) {
        assert(waits && !vblanks && polls<=24*submits);
        for (unsigned i=0; i<submits; ++i)
            assert(timestamps[i]/period==100+i);
    } else if (cap) {
        assert(!polls && !waits && vblanks==(high ? 4 : 2)*submits);
    } else assert(!polls && !waits && !vblanks);
}
static void timeouts(bool high)
{
    for (unsigned scenario=0; scenario<6; ++scenario) {
        init(high);
        out->paced_serial=out->flip_argument=previous=3;
        out->swapchain_flip_ns=tick;
        enqueue(0);
        mtx_lock(&out->lock);
        frozen=scenario==0;
        status_error=scenario==1;
        wait_error=scenario==2;
        spurious=scenario==3;
        if (scenario==4) acknowledged=4;
        if (scenario==5) out->swapchain_flip_ns=tick+1;
        const uint64_t before=tick;
        videoout_pace_locked(out);
        assert(out->lock && out->latch_late && waits<=23 && tick-before<=period+period/2);
        if (status_error || scenario>=4) assert(!waits);
        if (spurious) assert(waits==23);
        unsigned old=waits;
        videoout_pace_locked(out);
        assert(waits==old);
        status_error=false; acknowledged=previous; out->swapchain_flip_ns=tick;
        videoout_pace_locked(out);
        assert(!out->latch_late && waits==old);
        mtx_unlock(&out->lock);
    }
}
static void admission(void)
{
    init(false);
    VkAcquireNextImageInfoKHR req = {.sType=VK_STRUCTURE_TYPE_ACQUIRE_NEXT_IMAGE_INFO_KHR};
    for (unsigned i=0;i<4;i++) chain.generation[i/2][i%2]=(VkSemaphore)(uintptr_t)(i+1);
    for (unsigned n=0;n<=5;++n) {
        out->queue_count=n;
        for (unsigned i=0;i<=5;++i) {
            req.semaphore=(VkSemaphore)(uintptr_t)i;
            req.timeout=0;
            assert(videoout_defer_generation_locked(out,&chain,&req)==(n>=2 && i && i<=4));
            req.timeout=1;
            assert(!videoout_defer_generation_locked(out,&chain,&req));
        }
    }
    req.semaphore=chain.generation[1][1];
    req.timeout=0;
    out->fps_cap=30;
    assert(!videoout_defer_generation_locked(out,&chain,&req));
    init(false);
    fail_fence=true;
    enqueue(0); enqueue(1);
    assert(!videoout_flip_thread(NULL) && !submits && !chain.in_flight && !out->queue_count);
}
int main(void)
{
    for (unsigned high=0;high<=1;high++) {
        fifo(high,0,true);
        fifo(high,0,false);
        fifo(high,30,true);
        timeouts(high);
    }
    admission();
    puts("VideoOut paced FIFO passed both refresh rates, ownership, timeouts, optional work, caps and fence failure");
}
