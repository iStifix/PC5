/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Compile the PS5 branch against its platform declarations. Model only
 * the device and lock. A successful flip may still be queued for scanout. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <ps5platform/kernel.h>
#include <ps5platform/videoout.h>

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define MIN2(a,b) ((a) < (b) ? (a) : (b))
#define DIV_ROUND_UP(a,b) (((a) + (b) - 1) / (b))
#define align64(x,a) (((x) + (a) - 1) & ~((a) - 1))
typedef int mtx_t, thrd_t, VkResult;
typedef struct { uint32_t width, height; } VkExtent2D;
struct u_cnd_monotonic { int unused; };
struct wsi_videoout_present { int unused; };
enum { VK_SUCCESS, VK_ERROR_INITIALIZATION_FAILED, VK_ERROR_OUT_OF_DEVICE_MEMORY };
#include "output.inc"
static struct wsi_videoout_output videoout_output;
static const VkExtent2D small = {1920, 1080}, large = {3840, 2160};
enum { MiB = 1 << 20, HANDLE = 71 };
static struct {
    unsigned allocations, maps, releases, unmaps, attempts, registered, submits, queries, fences;
    unsigned counts[3];
    int target, refuse_alloc, refuse_map, refuse_register, refuse_status, refuse_flip;
    int64_t shown, argument, offset;
    uint64_t now, expected_format;
    size_t bytes, flushed;
    uint8_t *mapping, *indices[VIDEOOUT_SETS * VIDEOOUT_BUFFERS];
} dev;

static void mtx_lock(mtx_t *lock) { assert(!*lock); *lock = 1; }
static void mtx_unlock(mtx_t *lock) { assert(*lock); *lock = 0; }
#define call_once(flag,fn) ((void)0)
static bool videoout_open_locked(void) { assert(videoout_output.lock); return true; }
static uint64_t os_time_get_nano(void) { return dev.now; }
static void _mm_clflush(const void *p) { assert(p); dev.flushed += 64; }
static void _mm_mfence(void) { ++dev.fences; }

int64_t sceKernelGetDirectMemorySize(void) { return INT64_C(12) << 30; }
int sceKernelAllocateDirectMemory(int64_t low, int64_t high, size_t bytes, size_t alignment,
                                  int type, int64_t *physical)
{
    assert(videoout_output.lock && low == 0 && high == sceKernelGetDirectMemorySize());
    assert(type == PS5_KERNEL_DIRECT_TYPE_CPU && alignment == 2 * MiB);
    assert(bytes == 20 * MiB || bytes == 50 * MiB || bytes == 160 * MiB);
    ++dev.allocations;
    if (bytes == 20 * MiB && dev.refuse_alloc) return -9;
    dev.offset += 160 * MiB;
    *physical = dev.offset;
    dev.bytes = bytes;
    dev.mapping = NULL;
    return 0;
}
int sceKernelMapDirectMemory(void **addr, size_t bytes, int prot, int flags, int64_t physical, size_t alignment)
{
    assert(videoout_output.lock && !flags && prot == 0x33 && !*addr);
    assert(physical == dev.offset && alignment == 2 * MiB && bytes == dev.bytes);
    ++dev.maps;
    if (dev.refuse_map && bytes == 20 * MiB) return -8;
    *addr = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    assert(*addr != MAP_FAILED);
    dev.mapping = *addr;
    return 0;
}
int sceKernelMunmap(void *addr, size_t bytes)
{
    assert(videoout_output.lock && addr == dev.mapping && bytes == dev.bytes);
    ++dev.unmaps;
    dev.mapping = NULL;
    return munmap(addr, bytes);
}
int sceKernelReleaseDirectMemory(int64_t physical, size_t bytes)
{
    assert(videoout_output.lock && !dev.mapping && physical == dev.offset && bytes == dev.bytes);
    ++dev.releases;
    return 0;
}
int sceVideoOutSetFlipRate(int handle, int rate)
{
    assert(handle == HANDLE && rate == 0 && !dev.registered);
    return 0;
}
void sceVideoOutSetBufferAttribute2(void *a, uint64_t format, uint32_t tiling, uint32_t w, uint32_t h,
                                    uint64_t x, uint32_t y, uint64_t z)
{
    assert(a && format == dev.expected_format && tiling == PS5_VIDEO_OUT_TILING_64KB_R_X);
    assert(!x && !y && !z && ((w == 1920 && h == 1080) || (w == 3840 && h == 2160)));
}
int sceVideoOutRegisterBuffers2(int handle, int set, int start, struct ps5_video_out_buffer *buffers,
                                int count, void *attribute, int reserved, void *option)
{
    assert(videoout_output.lock && handle == HANDLE && set == (int)dev.registered);
    assert(start == set * 5 && (count == 2 || count == 5) && attribute && !reserved && !option);
    assert(dev.flushed == dev.bytes && dev.fences > 0);
    dev.flushed = 0;
    ++dev.attempts;
    for (int i = 0; i < count; ++i) {
        assert(buffers[i].data == dev.mapping + i * (dev.bytes / count));
        assert(!buffers[i].metadata && !buffers[i].reserved[0] && !buffers[i].reserved[1]);
        assert(!dev.indices[start + i]);
    }
    if (count == dev.refuse_register) return -7;
    for (int i = 0; i < count; ++i) dev.indices[start + i] = buffers[i].data;
    dev.counts[dev.registered++] = count;
    return 0;
}
int sceVideoOutSubmitFlip(int handle, int index, uint32_t mode, int64_t argument)
{
    assert(videoout_output.lock && handle == HANDLE && mode == PS5_VIDEO_OUT_FLIP_VSYNC);
    assert(index >= 0 && index < (int)ARRAY_SIZE(dev.indices) && dev.indices[index]);
    assert(index / 5 == videoout_output.cpu_set && index % 5 < 2);
    assert(argument == videoout_output.flip_argument + 1 && dev.flushed == 10 * MiB);
    ++dev.submits;
    dev.flushed = 0;
    if (dev.refuse_flip) return -6;
    dev.target = index;
    dev.argument = argument;
    return 0;
}
int sceVideoOutGetFlipStatus(int handle, uint64_t status[PS5_VIDEO_OUT_FLIP_STATUS_WORDS])
{
    assert(videoout_output.lock && handle == HANDLE);
    ++dev.queries;
    status[PS5_VIDEO_OUT_FLIP_STATUS_SHOWN_ARGUMENT] = dev.shown;
    return dev.refuse_status ? -5 : 0;
}
#include "desktop.inc"

static void reset(void)
{
    assert(!videoout_output.lock);
    for (unsigned i = 0; i < dev.registered; ++i)
        assert(!munmap(videoout_output.set[i].memory, dev.counts[i] * videoout_output.set[i].buffer_bytes));
    memset(&dev, 0, sizeof(dev));
    videoout_output = (struct wsi_videoout_output){ .cpu_set = -1, .opened = true, .handle = HANDLE };
    dev.now = UINT64_C(900000000);
    dev.expected_format = PS5_VIDEO_OUT_PIXEL_FORMAT_B8G8R8A8_SDR;
}
static VkResult gpu(VkExtent2D extent, uint32_t *set)
{
    mtx_lock(&videoout_output.lock);
    VkResult result = videoout_register_locked(extent, false, set);
    mtx_unlock(&videoout_output.lock);
    return result;
}
static int submit(uint8_t pattern)
{
    static uint8_t tiled[16 * MiB];
    tiled[0] = tiled[10 * MiB - 1] = pattern;
    int status = wsi_videoout_show_tiled(tiled, sizeof(tiled), 1920, 1080);
    assert(!videoout_output.lock);
    if (!status) {
        assert(dev.indices[dev.target][0] == pattern && dev.indices[dev.target][10 * MiB - 1] == pattern);
        assert(videoout_output.buffer[dev.target].argument == dev.argument);
    }
    return status;
}
static void queue_and_retirement(void)
{
    uint32_t set;
    reset();
    assert(videoout_buffer_bytes(small) == 10 * MiB && videoout_buffer_bytes(large) == 32 * MiB);
    assert(gpu(small, &set) == VK_SUCCESS && set == 0 && videoout_output.cpu_set == 1);
    assert(gpu(large, &set) == VK_SUCCESS && set == 2);
    assert(gpu(small, &set) == VK_SUCCESS && set == 0);
    assert(dev.allocations == 3 && dev.registered == 3);
    assert(dev.counts[0] == 5 && dev.counts[1] == 2 && dev.counts[2] == 5);
    assert(!dev.indices[7] && !dev.indices[8] && !dev.indices[9]);
    assert(!submit(11) && dev.target == 5 && dev.argument == 1 && wsi_videoout_idle());
    assert(!submit(22) && dev.target == 6 && dev.argument == 2 && wsi_videoout_idle());
    assert(submit(33) == 1 && dev.submits == 2);
    dev.shown = 1;
    assert(submit(44) == 1 && dev.submits == 2 && dev.indices[5][0] == 11 && dev.indices[6][0] == 22);
    dev.shown = 2;
    dev.refuse_status = 1;
    assert(submit(55) == 1 && dev.submits == 2 && dev.indices[5][0] == 11);
    dev.refuse_status = 0;
    assert(!submit(66) && dev.target == 5 && dev.indices[6][0] == 22);
    videoout_output.queue_count = 1;
    assert(!wsi_videoout_idle() && submit(77) == 2 && dev.submits == 3);
    videoout_output.queue_count = 0;
    videoout_output.buffer[10].argument = dev.shown = ++videoout_output.flip_argument;
    videoout_output.swapchain_flip_ns = dev.now;
    dev.now += VIDEOOUT_CPU_IDLE_NS - 1;
    assert(!wsi_videoout_idle() && submit(88) == 2 && dev.submits == 3);
    ++dev.now;
    assert(wsi_videoout_idle());
    dev.refuse_flip = 1;
    assert(submit(99) == -3 && videoout_output.flip_argument == 4 && videoout_output.buffer[6].argument == 2);
    dev.refuse_flip = 0;
    assert(!submit(100) && dev.target == 6 && dev.argument == 5);
    assert(!dev.indices[0][0] && !dev.indices[10][0] && dev.allocations == 3);
}
static void temporary_shortage(int map)
{
    uint32_t set;
    reset();
    dev.refuse_map = map;
    dev.refuse_alloc = !map;
    assert(gpu(small, &set) == VK_SUCCESS && set == 0 && videoout_output.cpu_set < 0);
    assert(dev.allocations == 2 && dev.registered == 1 && dev.releases == (unsigned)map);
    assert(gpu(small, &set) == VK_SUCCESS && set == 0 && dev.allocations == 2);
    assert(submit(1) == -2 && !dev.submits && dev.releases == 2 * (unsigned)map);
    dev.refuse_alloc = dev.refuse_map = 0;
    assert(!submit(2) && dev.target == 5 && dev.registered == 2);
}
static void registration_failure(void)
{
    uint32_t set;
    reset();
    dev.refuse_register = 2;
    assert(gpu(large, &set) == VK_SUCCESS && set == 0 && videoout_output.cpu_set < 0);
    assert(dev.unmaps == 1 && dev.releases == 1 && !videoout_output.refused_count);
    assert(submit(1) == -4 && submit(2) == -4);
    assert(dev.allocations == 2 && !dev.submits);
    assert(gpu(small, &set) == VK_SUCCESS && set == 1 && dev.registered == 2);
    reset();
    dev.refuse_register = 5;
    assert(gpu(small, &set) == VK_ERROR_INITIALIZATION_FAILED && videoout_output.refused_count == 1);
    assert(!submit(3) && dev.registered == 1 && dev.counts[0] == 2);
    assert(gpu(small, &set) == VK_ERROR_INITIALIZATION_FAILED && dev.allocations == 2);
}
static void hdr_registration(void)
{
    uint32_t set;
    reset();
    assert(gpu(large, &set) == VK_SUCCESS && set == 0);
    assert(!videoout_output.set[set].hdr && !videoout_output.set[1].hdr);
    mtx_lock(&videoout_output.lock);
    dev.expected_format = UINT64_C(0x8100070422000000);
    assert(videoout_register_locked(large, true, &set) == VK_SUCCESS && set == 2);
    assert(videoout_output.set[2].hdr && !videoout_output.set[2].cpu);
    assert(videoout_output.set[2].memory != videoout_output.set[0].memory);
    assert(videoout_register_locked(large, true, &set) == VK_SUCCESS && set == 2);
    assert(videoout_register_locked(large, false, &set) == VK_SUCCESS && set == 0);
    assert(dev.allocations == 3 && dev.registered == 3);
    mtx_unlock(&videoout_output.lock);
    assert(!submit(71) && dev.target == 5);

    reset();
    mtx_lock(&videoout_output.lock);
    dev.expected_format = UINT64_C(0x8100070422000000);
    dev.refuse_register = 5;
    assert(videoout_register_locked(large, true, &set) == VK_ERROR_INITIALIZATION_FAILED);
    assert(videoout_output.hdr_refused && !videoout_output.refused_count);
    assert(dev.unmaps == 1 && dev.releases == 1);
    assert(videoout_register_locked(large, true, &set) == VK_ERROR_INITIALIZATION_FAILED);
    assert(dev.attempts == 1 && dev.allocations == 1);
    mtx_unlock(&videoout_output.lock);
    dev.expected_format = PS5_VIDEO_OUT_PIXEL_FORMAT_B8G8R8A8_SDR;
    dev.refuse_register = 0;
    assert(gpu(large, &set) == VK_SUCCESS && set == 0 && videoout_output.cpu_set == 1);
}

int main(void)
{
    queue_and_retirement();
    temporary_shortage(0);
    temporary_shortage(1);
    registration_failure();
    hdr_registration();
    reset();
    puts("VideoOut: 5+2+5, delayed scanout, CPU/GPU handoff, OOM and registration failure OK");
    return 0;
}
