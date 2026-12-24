/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define WINAPI
#define VULKAN_ICD_MAGIC_VALUE 0x01CDC0DEu
enum { VK_SUCCESS = 0, VK_ERROR_OUT_OF_HOST_MEMORY = -1, VK_ERROR_OUT_OF_DEVICE_MEMORY = -2 };
typedef int VkResult;
typedef unsigned VkDevice;
struct vulkan_client_object { uintptr_t loader_magic; };
typedef struct VkCommandBuffer_T {
    struct vulkan_client_object obj;
    VkDevice device;
    unsigned pool_link;
} *VkCommandBuffer;
struct vk_command_pool { unsigned command_buffers; };
typedef struct {
    struct vk_command_pool *commandPool;
    uint32_t commandBufferCount;
} VkCommandBufferAllocateInfo;
struct vkAllocateCommandBuffers_params {
    VkDevice device;
    const VkCommandBufferAllocateInfo *pAllocateInfo;
    VkCommandBuffer *pCommandBuffers;
    VkResult result;
};
static unsigned fail_at, calls, live, submissions;
static VkResult host_result;
static void *client_calloc(size_t count, size_t size)
{
    if (calls++ == fail_at) return NULL;
    void *object = calloc(count, size);
    assert(object);
    ++live;
    return object;
}
static void client_free(void *ptr)
{
    assert(ptr && live);
    --live;
    free(ptr);
}
static void list_add_tail(unsigned *count, unsigned *entry)
{
    assert(!*entry);
    *entry = ++*count;
}
static void unix_call(struct vkAllocateCommandBuffers_params *params)
{
    ++submissions;
    assert(params->device == 42 && params->pAllocateInfo->commandPool->command_buffers == 3);
    for (unsigned i = 0; i < params->pAllocateInfo->commandBufferCount; ++i) {
        VkCommandBuffer cmd = params->pCommandBuffers[i];
        assert(cmd && cmd->obj.loader_magic == VULKAN_ICD_MAGIC_VALUE);
        assert(cmd->device == params->device && !cmd->pool_link);
    }
    params->result = host_result;
}
#define command_pool_from_handle(pool) (pool)
#define UNIX_CALL_CHECKED(method, args) unix_call(args)
#define calloc client_calloc
#define free client_free
#include "functions.inc"
#undef calloc
#undef free

static void check(unsigned count, unsigned failure, VkResult result)
{
    struct vk_command_pool pool = {3};
    VkCommandBufferAllocateInfo info = {&pool, count};
    struct VkCommandBuffer_T sentinel = {0};
    VkCommandBuffer out[34];
    for (unsigned i = 0; i < 34; ++i) out[i] = &sentinel;
    fail_at = failure;
    calls = submissions = 0;
    host_result = result;
    VkResult hr = vkAllocateCommandBuffers(42, &info, out + 1);
    assert(hr == (failure < count ? VK_ERROR_OUT_OF_HOST_MEMORY : result));
    assert(calls == (failure < count ? failure + 1 : count));
    assert(submissions == (failure < count ? 0u : 1u));
    assert(live == (hr ? 0 : count) && pool.command_buffers == 3 + live);
    assert(out[0] == &sentinel && out[count + 1] == &sentinel);
    for (unsigned i = 1; i <= count; ++i) {
        if (hr) assert(!out[i]);
        else {
            assert(out[i] && out[i]->pool_link == 3 + i);
            client_free(out[i]);
        }
    }
    assert(!live);
}
int main(void)
{
    for (unsigned count = 1; count <= 32; ++count) {
        for (unsigned failure = 0; failure < count; ++failure)
            check(count, failure, VK_SUCCESS);
        check(count, count, VK_ERROR_OUT_OF_HOST_MEMORY);
        check(count, count, VK_ERROR_OUT_OF_DEVICE_MEMORY);
        check(count, count, VK_SUCCESS);
    }
    puts("WineVulkan PE command batches passed 528 client faults, 64 host faults and 32 successful retries");
}
