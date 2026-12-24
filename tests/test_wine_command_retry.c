/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#define __PROSPERO__ 1
#define TRACE(...) ((void)0)
#define FIXME(...) ((void)0)
#define ERR(...) ((void)0)
typedef uintptr_t UINT_PTR, VkDevice, VkCommandPool;
typedef size_t SIZE_T;
typedef int BOOL, VkResult, VkAllocationCallbacks;
enum { FALSE, TRUE, VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
enum { VK_SUCCESS, VK_ERROR_OUT_OF_HOST_MEMORY=-1, VK_ERROR_OUT_OF_DEVICE_MEMORY=-2, VK_ERROR_DEVICE_LOST=-4 };
enum { VK_COMMAND_BUFFER_LEVEL_PRIMARY, VK_COMMAND_BUFFER_LEVEL_SECONDARY };
struct client { UINT_PTR unix_handle; };
struct vk_command_pool { struct client obj; };
typedef struct command { struct client obj; } *VkCommandBuffer;
#define VK_NULL_HANDLE NULL
typedef struct { int sType; const void *pNext; } VkCommandPoolCreateInfo;
typedef struct { int sType; const void *pNext; VkCommandPool commandPool; unsigned level, commandBufferCount; } VkCommandBufferAllocateInfo;
struct vulkan_object { UINT_PTR host_handle, client_handle; };
struct wine_cmd_pool {
    union { struct vulkan_object obj; struct { struct { VkCommandPool command_pool; } host; }; };
};
struct vulkan_command_buffer {
    union { struct vulkan_object obj; struct {
        struct { VkCommandBuffer command_buffer; } host, client;
    }; };
    void *device;
};
struct wine_cmd_buffer {
    struct vulkan_command_buffer obj;
    struct wine_cmd_pool *pool;
    void *replay_lane;
};
struct vulkan_instance {
    struct { BOOL has_VK_EXT_debug_report, has_VK_EXT_debug_utils; } extensions;
    void (*p_insert_object)(struct vulkan_instance *, struct vulkan_object *);
    void (*p_remove_object)(struct vulkan_instance *, struct vulkan_object *);
};
struct physical { struct vulkan_instance *instance; };
struct vulkan_device {
    struct physical *physical_device;
    struct { VkDevice device; } host;
    VkResult (*p_vkCreateCommandPool)(VkDevice,const VkCommandPoolCreateInfo *,const VkAllocationCallbacks *,VkCommandPool *);
    void (*p_vkDestroyCommandPool)(VkDevice,VkCommandPool,const VkAllocationCallbacks *);
    VkResult (*p_vkAllocateCommandBuffers)(VkDevice,const VkCommandBufferAllocateInfo *,VkCommandBuffer *);
    void (*p_vkFreeCommandBuffers)(VkDevice,VkCommandPool,unsigned,VkCommandBuffer *);
};
#define vulkan_device_from_handle(h) ((struct vulkan_device *)(h))
#define vulkan_command_buffer_from_handle(h) ((struct vulkan_command_buffer *)(h)->obj.unix_handle)
#define command_pool_from_handle(h) ((struct vk_command_pool *)(h))
#define wine_cmd_pool_from_handle(h) ((struct wine_cmd_pool *)command_pool_from_handle(h)->obj.unix_handle)
static struct { BOOL WowTebOffset; } teb;
#define NtCurrentTeb() (&teb)
static void vulkan_object_init_ptr(struct vulkan_object *o,UINT_PTR handle,struct client *c)
{
    assert(!c->unix_handle);
    o->host_handle=handle; o->client_handle=(UINT_PTR)c; c->unix_handle=(UINT_PTR)o;
}
static unsigned live, published, freed, created, recoveries, released, requests, denied, calls;
static int ticket, outstanding, dirty;
static VkResult outcomes[8];
static void *allocation(size_t count,size_t bytes)
{
    if (++requests==denied) return NULL;
    void *p=calloc(count,bytes);
    assert(p); ++live;
    return p;
}
static void deallocation(void *ptr) { assert(ptr && live); --live; free(ptr); }
#define calloc allocation
#define free deallocation

static int __wine_ps5_gpu_recover(SIZE_T bytes)
{
    assert(bytes==128*1024 && !outstanding && !recoveries++);
    if (ticket>1) outstanding=ticket;
    return ticket;
}
static void __wine_ps5_gpu_retry_done(unsigned t)
{
    assert(t>1 && t==(unsigned)outstanding);
    outstanding=0; ++released;
}
#include "commands.inc"

static VkResult create_pool(VkDevice d, const VkCommandPoolCreateInfo *ci,const VkAllocationCallbacks *cb,VkCommandPool *handle)
{
    assert(d==123 && ci && !cb); *handle=77; return VK_SUCCESS;
}
static void destroy_pool(VkDevice d, VkCommandPool handle,const VkAllocationCallbacks *cb)
{
    assert(d==123 && handle==77 && !cb && !outstanding);
}
static VkResult allocate_host(VkDevice dev,const VkCommandBufferAllocateInfo *info,VkCommandBuffer *handle)
{
    assert(dev==123 && info->commandPool==77 && info->commandBufferCount==1 && !*handle && calls<8);
    VkResult r=outcomes[calls++];
    if (!r) *handle=(VkCommandBuffer)(UINT_PTR)++created;
    else if (dirty) *handle=(VkCommandBuffer)(UINT_PTR)0xdead;
    return r;
}
static void free_host(VkDevice d,VkCommandPool h,unsigned count,VkCommandBuffer *handles)
{
    assert(d==123 && h==77 && count==1 && !outstanding);
    assert((UINT_PTR)*handles==++freed);
}
static void insert(struct vulkan_instance *inst, struct vulkan_object *o)
{
    assert(inst && o->client_handle && !outstanding); ++published;
}
static void remove_object(struct vulkan_instance *inst, struct vulkan_object *o)
{
    assert(inst && o->client_handle && !outstanding && published); --published;
}
enum { NORMAL, ALLOCATOR, POOL_NEXT, ALLOC_NEXT, DIRTY, DEBUG_REPORT, DEBUG_UTILS, WOW64, LOCAL_OOM };
static void run(unsigned mode,int grant,VkResult first,VkResult second,VkResult third,
                VkResult expected,unsigned expected_calls,unsigned expected_recoveries)
{
    struct vulkan_instance inst={{mode==DEBUG_REPORT,mode==DEBUG_UTILS},insert,remove_object};
    struct physical gpu={&inst};
    struct vulkan_device device={&gpu,{123},create_pool,destroy_pool,allocate_host,free_host};
    VkDevice d=(VkDevice)&device;
    struct vk_command_pool pool={0}; VkCommandPool h=(VkCommandPool)&pool;
    VkAllocationCallbacks callbacks=0;
    VkCommandPoolCreateInfo ci={VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, mode==POOL_NEXT ? &inst : NULL};
    VkCommandBufferAllocateInfo info={VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, mode==ALLOC_NEXT ? &pool : NULL,
                                      h, VK_COMMAND_BUFFER_LEVEL_SECONDARY,3};
    struct command clients[3]={0};
    VkCommandBuffer buffers[3]={clients,clients+1,clients+2};
    assert(!live && !published && !outstanding);
    freed=created=recoveries=released=requests=calls=0;
    ticket=grant; dirty=mode==DIRTY; denied=mode==LOCAL_OOM ? 3 : 0;
    teb.WowTebOffset=mode==WOW64;
    outcomes[0]=0; outcomes[1]=first; outcomes[2]=second; outcomes[3]=third;
    assert(!wine_vkCreateCommandPool(d,&ci,mode==ALLOCATOR ? &callbacks : NULL,&h));
    assert(wine_vkAllocateCommandBuffers(d,&info,buffers)==expected);
    assert(calls==expected_calls && recoveries==expected_recoveries && !outstanding);
    assert(released==(grant>1 && expected_recoveries));
    if (!expected) {
        for (unsigned i=0;i<3;++i) {
            struct wine_cmd_buffer *buf=(struct wine_cmd_buffer *)clients[i].obj.unix_handle;
            assert(buf && buf->pool==wine_cmd_pool_from_handle(h) && !buf->replay_lane);
        }
        wine_vk_free_command_buffers(&device,wine_cmd_pool_from_handle(h),3,buffers);
    }
    for (unsigned i=0;i<3;++i) assert(!clients[i].obj.unix_handle);
    assert(freed==created && published==1 && live==1);
    wine_vkDestroyCommandPool(d,h,NULL);
    assert(!published && !live);
}
int main(void)
{
    const int oom=VK_ERROR_OUT_OF_DEVICE_MEMORY, host=VK_ERROR_OUT_OF_HOST_MEMORY, lost=VK_ERROR_DEVICE_LOST;
    run(NORMAL,42,0,0,0,0,3,0);
    run(NORMAL,42,oom,0,0,0,4,1);
    run(NORMAL,1,host,0,0,0,4,1);
    run(NORMAL,0,oom,0,0,oom,2,1);
    run(NORMAL,42,oom,host,0,host,3,1);
    run(NORMAL,42,oom,lost,0,lost,3,1);
    run(NORMAL,42,host,0,oom,oom,4,1);
    run(NORMAL,42,lost,0,0,lost,2,0);
    for (unsigned mode=ALLOCATOR;mode<LOCAL_OOM;++mode) run(mode,42,oom,0,0,oom,2,0);
    run(LOCAL_OOM,42,0,0,0,host,1,0);
    puts("WineVulkan command retry passed 16 batches with OOM, loss, opt-outs, one ticket and prefix cleanup");
    return 0;
}
