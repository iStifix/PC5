/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define TRACE(...) ((void)0)
#define DECLSPEC_ALIGN(n) __attribute__((aligned(n)))
enum { STATUS_SUCCESS = 0 };
typedef int NTSTATUS, VkResult;
typedef uint32_t VkBool32;
typedef uint64_t VkDevice, VkFence, VkSemaphore;
typedef struct {
    uint32_t sType;
    const void *pNext;
    uint32_t flags, semaphoreCount;
    const VkSemaphore *pSemaphores;
    const uint64_t *pValues;
} VkSemaphoreWaitInfo;

struct vulkan_device {
    struct { VkDevice device; } host;
    VkResult (*p_vkWaitForFences)(VkDevice, uint32_t, const VkFence *, VkBool32, uint64_t);
    VkResult (*p_vkResetFences)(VkDevice, uint32_t, const VkFence *);
    VkResult (*p_vkWaitSemaphores)(VkDevice, const VkSemaphoreWaitInfo *, uint64_t);
    VkResult (*p_vkWaitSemaphoresKHR)(VkDevice, const VkSemaphoreWaitInfo *, uint64_t);
};
static struct {
    struct { VkFence fence; VkSemaphore semaphore; } host;
} objects[2] = {{{0x100000001ULL, 0x200000001ULL}}, {{0x100000002ULL, 0x200000002ULL}}};
#define vulkan_fence_from_handle(h) (&objects[(h)-1])
#define vulkan_semaphore_from_handle(h) (&objects[(h)-1])

static unsigned calls, converted, cleaned;
static uint32_t count, flags;
static uint64_t timeout;
static const void *chain;
static VkResult result;
static const uint64_t values[2] = {UINT64_MAX, 43};

static VkResult reset(VkDevice device, uint32_t n, const VkFence *fences)
{
    assert(device == 17 && n == count);
    for (unsigned i = 0; i < n; ++i) assert(fences[i] == objects[i].host.fence);
    ++calls;
    return result;
}

static VkResult wait_fences(VkDevice device, uint32_t n, const VkFence *fences, VkBool32 all, uint64_t t)
{
    assert(all == flags && t == timeout);
    return reset(device, n, fences);
}

static VkResult wait_timeline(VkDevice device, const VkSemaphoreWaitInfo *info, uint64_t t)
{
    assert(device == 17 && info->sType == 123 && info->pNext == chain && info->flags == flags);
    assert(info->semaphoreCount == count && info->pValues == values && t == timeout);
    for (unsigned i = 0; i < count; ++i) assert(info->pSemaphores[i] == objects[i].host.semaphore);
    ++calls;
    return result;
}

static struct vulkan_device *vulkan_device_from_handle(VkDevice handle)
{
    static struct vulkan_device driver = {{17}, wait_fences, reset, wait_timeline, wait_timeline};
    assert(handle == 3);
    return &driver;
}

struct conversion_context { uint64_t handles[2]; };
static void init_conversion_context(struct conversion_context *ctx) { (void)ctx; ++converted; }
static void free_conversion_context(struct conversion_context *ctx) { (void)ctx; ++cleaned; }

static const VkFence *convert_VkFence_array_win64_to_host(struct conversion_context *ctx,
                                                         const VkFence *fences, uint32_t n)
{
    assert(n <= 2);
    for (unsigned i = 0; i < n; ++i) ctx->handles[i] = vulkan_fence_from_handle(fences[i])->host.fence;
    return ctx->handles;
}

static void convert_VkSemaphoreWaitInfo_win64_to_host(struct conversion_context *ctx,
                                                      const VkSemaphoreWaitInfo *in, VkSemaphoreWaitInfo *out)
{
    *out = *in;
    assert(in->semaphoreCount <= 2);
    for (unsigned i = 0; i < in->semaphoreCount; ++i)
        ctx->handles[i] = vulkan_semaphore_from_handle(in->pSemaphores[i])->host.semaphore;
    out->pSemaphores = ctx->handles;
}

/* Generated wait functions */

static void check_case(void)
{
    const uint64_t handles[2] = {1, 2};
    VkSemaphoreWaitInfo info = {123, chain, flags, count, handles, values};
    struct vkWaitForFences_params f = {3, count, handles, flags, timeout, 99};
    struct vkResetFences_params r = {3, count, handles, 99};
    struct vkWaitSemaphores_params s = {3, &info, timeout, 99};
    struct vkWaitSemaphoresKHR_params k = {3, &info, timeout, 99};
    unsigned start = calls, slow = converted;
    assert(!thunk64_vkWaitForFences(&f) && f.result == result);
    assert(!thunk64_vkResetFences(&r) && r.result == result);
    assert(!thunk64_vkWaitSemaphores(&s) && s.result == result);
    assert(!thunk64_vkWaitSemaphoresKHR(&k) && k.result == result);
    assert(calls - start == 4 && converted == cleaned);
    assert(converted - slow == (count == 2 ? 4u : chain ? 2u : 0u));
    assert(info.pSemaphores == handles && handles[0] == 1 && handles[1] == 2);
}

int main(void)
{
    const uint64_t times[] = {0, UINT64_C(0x100000093), UINT64_MAX};
    const VkResult results[] = {0, 2, -4};
    for (unsigned i = 0; i < 3; ++i) {
        timeout = times[i];
        for (unsigned j = 0; j < 3; ++j) {
            result = results[j];
            for (flags = 0; flags <= 1; ++flags) {
                count = 1;
                chain = NULL;
                check_case();
                objects[0].host.fence++;
                objects[0].host.semaphore++;
                chain = &times[i];
                check_case();
                chain = NULL;
                count = 2;
                check_case();
            }
        }
    }
    printf("Vulkan waits: %u calls, %u conversions, timeouts, error propagation and handle reuse passed\n",
           calls, converted);
    return 0;
}
