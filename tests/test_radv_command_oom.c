/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "util/list.h"
#include "util/set.h"

enum { RADV_QUEUE_SPARSE=4, MAX_BIND_POINTS=3, RADV_SHADER_UPLOAD_CS_COUNT=4,
       RADEON_CTX_PRIORITY_MEDIUM=1, thrd_success=0, mtx_plain=0 };
enum amd_ip_type { AMD_IP_GFX, AMD_IP_SDMA };
#define container_of(p,t,m) ((t *)((char *)(p) - offsetof(t,m)))
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define VK_FROM_HANDLE(type,name,handle_) struct type *name = (struct type *)(uintptr_t)(handle_)
#define unlikely(x) (x)
#define PC5_WS(ws, op) ((ws)->op)
#define vk_error(dev,r) (r)
#define vk_device_to_handle(d) ((VkDevice)(d))
#define radv_device_to_handle(d) ((VkDevice)(d))
#define vk_command_buffer_to_handle(c) ((VkCommandBuffer)(c))
#define vk_queue_to_radv(p,q) (q)
#define radv_queue_family_to_ring(p,q) ((void)(p), AMD_IP_GFX)
#define radv_device_physical(d) (&(d)->physical)
#define radv_cmd_buffer_device(c) ((struct radv_device *)(c)->vk.base.device)
#define radv_rmv_log_command_buffer_bo_destroy(d,b) assert(b)
#define radv_bo_destroy(d,o,b) assert(0 && "unexpected BO")
#define vk_descriptor_set_layout_unref(a,b) assert(0 && "unexpected layout")
#define vk_command_buffer_set_error(c,r) ((c)->error=(r))
#define p_atomic_inc(p) (++*(p))
#define p_atomic_dec_zero(p) (!--*(p))
#define UTIL_DYNARRAY_INIT 5
#define util_dynarray_fini(p) assert(*(p)==5)
static unsigned fail_at, attempts, live, linked, descriptors, sets, traces, streams, submitted;
static unsigned lock_count, stage, fail_sync, sems, backing;
static bool fail_init, fail_cs, fail_ctx, fail_sem, fail_rra, fail_add;
static bool secondary;
static void *allocate(size_t n, bool zero)
{
    if (++attempts==fail_at) return NULL;
    void *p=zero ? calloc(1,n) : malloc(n);
    assert(p);
    ++live;
    return p;
}
static void release(void *p) { if (p) { assert(live); --live; free(p); } }
#define malloc(n) allocate(n,false)
#define calloc(c,n) allocate((c)*(n),true)
#define free(p) release(p)
#define vk_zalloc(a,n,b,c) allocate(n,true)
#define vk_free(a,p) do { assert(*(a)==7); release(p); } while (0)
struct radeon_winsys_ctx { int id; };
struct radeon_winsys {
    void *(*cs_create)(struct radeon_winsys*,enum amd_ip_type,bool);
    void (*cs_destroy)(void *);
    VkResult (*ctx_create)(struct radeon_winsys*,unsigned,struct radeon_winsys_ctx**);
    void (*ctx_destroy)(struct radeon_winsys_ctx*);
};
struct radv_cmd_stream { void *b; };
struct radv_physical_device { unsigned unused; };
struct vk_device_dispatch_table { PFN_vkCreateSemaphore CreateSemaphore; PFN_vkDestroySemaphore DestroySemaphore; };
struct radv_device {
    struct { struct vk_device_dispatch_table dispatch_table; } vk;
    struct radv_physical_device physical;
    struct radeon_winsys *ws;
    struct { bool copy_after_build; } rra_trace;
    struct { void *context; } utrace;
    bool shader_use_invisible_vram;
    struct radeon_winsys_ctx *shader_upload_hw_ctx;
    unsigned shader_upload_hw_ctx_mutex,shader_dma_submission_list_mutex,shader_dma_submission_list_cond;
    struct list_head shader_dma_submissions;
    VkSemaphore shader_upload_sem;
};
struct radv_shader_dma_submission { struct list_head list; struct radv_cmd_stream *cs; void *bo; };
struct vk_command_buffer;
struct vk_command_pool;
struct vk_command_buffer_ops {
    VkResult (*create)(struct vk_command_pool *,VkCommandBufferLevel,struct vk_command_buffer **);
};
struct vk_command_pool {
    struct { void *device; } base;
    unsigned alloc, queue_family_index;
    struct list_head members;
    struct vk_command_buffer_ops *command_buffer_ops;
};
struct vk_command_buffer {
    struct { void *device; } base;
    struct vk_command_pool *pool;
    struct list_head link;
    VkCommandBufferLevel level;
    VkResult error;
};
struct radv_descriptor_set_header { void *mapped_ptr; struct {int vk;} *layout; unsigned base; };
struct radv_cmd_buffer_upload { struct list_head list; void *upload_bo; };
struct radv_msrtss_transient { struct list_head link; };
struct u_trace { int valid; };
struct radv_cmd_buffer {
    struct vk_command_buffer vk;
    unsigned qf, ray_history;
    struct {struct u_trace *trace; uint32_t last_cdw;} utrace;
    struct radv_cmd_buffer_upload upload;
    struct list_head msrtss_transients;
    struct set accel_struct_buffers;
    void *gfx9_fence_bo_tmz, *gs_compute_heap, *gfx9_eop_bug_bo_tmz;
    struct radv_cmd_stream *cs;
    struct { struct radv_cmd_stream *cs; } gang;
    struct { void *copy_temp; } transfer;
    struct { struct { struct radv_descriptor_set_header set; } push_set; } descriptors[MAX_BIND_POINTS];
};
static struct vk_command_buffer_ops radv_cmd_buffer_ops;
static VkResult vk_command_buffer_init(struct vk_command_pool *p,struct vk_command_buffer *c,
                                      struct vk_command_buffer_ops *ops,VkCommandBufferLevel level)
{
    if (fail_init) return VK_ERROR_INITIALIZATION_FAILED;
    c->pool=p; c->level=level; c->base.device=p->base.device;
    list_add(&c->link,&p->members);
    ++linked;
    return VK_SUCCESS;
}
static void vk_command_buffer_finish(struct vk_command_buffer *c)
{
    assert(c->pool && linked && !list_is_empty(&c->pool->members));
    list_del(&c->link); --linked;
}
#define vk_command_pool_find_free(p,l) NULL
#define vk_command_buffer_recycle_or_destroy(p,c) radv_destroy_cmd_buffer(c)
#define vk_object_base_init(d,p,t) do { assert(!*(p)); *(p)=1; ++descriptors; } while(0)
#define vk_object_base_finish(p) do { assert(*(p)==1 && descriptors); --descriptors; } while(0)
#define radv_cmd_buffer_init_shader_part_cache(d,c) (++sets)
#define radv_cmd_buffer_finish_shader_part_cache(c) assert(sets-- > 0)
#define radv_destroy_msrtss_transient(c,t) do { list_del(&(t)->link); free(t); } while(0)
#define u_trace_init(p,c) do { (p)->valid=1; ++traces; } while(0)
#define u_trace_fini(p) assert((p)->valid && traces-- > 0)
#define radv_init_cmd_stream(d,c,i) ((c)->b=NULL)
static void *create_stream(struct radeon_winsys *ws, enum amd_ip_type ip, bool sec)
{
    assert(sec==secondary);
    ++submitted;
    if (fail_cs) return NULL;
    void *p=allocate(20480u*sizeof(uint32_t),false);
    if (p) ++streams;
    return p;
}
static void destroy_stream(void *p) { assert(p && streams-- > 0); release(p); }
static VkResult create_ctx(struct radeon_winsys *ws,unsigned priority,struct radeon_winsys_ctx **ctx)
{
    if (fail_ctx) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *ctx=allocate(sizeof(**ctx),true);
    return *ctx ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
}
static int lock_init(unsigned *p) { if (++stage==fail_sync) return -1; assert(!*p); *p=1; ++lock_count; return 0; }
static void lock_fini(unsigned *p) { assert(*p && lock_count); *p=0; --lock_count; }
#define mtx_init(p,m) lock_init(p)
#define mtx_destroy lock_fini
#define cnd_init lock_init
#define cnd_destroy lock_fini
static VkResult VKAPI_CALL create_sem(VkDevice d,const VkSemaphoreCreateInfo *i,const VkAllocationCallbacks *a,VkSemaphore *s)
{ if (fail_sem) return VK_ERROR_OUT_OF_HOST_MEMORY; *s=(VkSemaphore)1; ++sems; return VK_SUCCESS; }
static void VKAPI_CALL destroy_sem(VkDevice d,VkSemaphore s,const VkAllocationCallbacks *a) { assert(s && sems-- > 0); }
static const struct {unsigned size,rehash,max_entries;uint64_t size_magic,rehash_magic;} hash_sizes[]={{19,17,16,0,0}};
static uint32_t _mesa_hash_pointer(const void *p) { return (uintptr_t)p; }
static bool _mesa_key_pointer_equal(const void *a, const void *b) { return a==b; }
static void set_finish(struct set *s) { assert(s->table==s->_initial_storage && !s->entries); s->table=NULL; }
#define _mesa_set_fini(s,d) set_finish(s)
struct radv_rra_accel_struct_buffer { unsigned ref_cnt; uint64_t buffer; };
struct radv_rra_accel_struct_data { uint64_t size; bool can_be_tlas; struct radv_rra_accel_struct_buffer *buffer; };
static VkResult rra_init_accel_struct_data_buffer(VkDevice d, struct radv_rra_accel_struct_buffer *b,uint64_t size)
{
    if (fail_rra) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    b->ref_cnt=1; b->buffer=size; ++backing; return VK_SUCCESS;
}
static void radv_backed_buffer_finish(struct radv_device *d,uint64_t *p) { assert(*p && backing-- > 0); }
static struct set_entry *track_key(struct set *s,const void *p,bool *found)
{
    if (fail_add) return NULL;
    for (unsigned i=0;i<s->entries;i++)
        if ((*found=s->table[i].key==p)) return &s->table[i];
    *found=false;
    s->table[s->entries].key=p;
    return &s->table[s->entries++];
}
#define _mesa_set_search_and_add(s,p,b) track_key(s,p,b)
static void radv_rra_accel_struct_buffers_unref(struct radv_device *, struct set *);
#include "owners.inc"

static void radv_rra_accel_struct_buffers_unref(struct radv_device *d, struct set *s)
{
    assert(s->table==s->_initial_storage);
    while (s->entries)
        radv_rra_accel_struct_buffer_unref(d,(void *)s->table[--s->entries].key);
}
static void destroy_ctx(struct radeon_winsys_ctx *ctx) { release(ctx); }
static struct radeon_winsys ws={create_stream,destroy_stream,create_ctx,destroy_ctx};
static struct radv_device device={.ws=&ws, .vk.dispatch_table={create_sem,destroy_sem}};
static struct vk_command_pool pool={.base.device=&device.vk,.alloc=7,.command_buffer_ops=&radv_cmd_buffer_ops};

static void verify_empty(void)
{
    assert(!live && !linked && !descriptors && !streams && !traces && !sets && !lock_count && !sems && !backing);
    assert(list_is_empty(&pool.members));
}
static void allocate_batch(void)
{
    VkCommandBufferAllocateInfo info={.commandPool=(VkCommandPool)(uintptr_t)&pool, .commandBufferCount=8};
    VkCommandBuffer handles[8];
    for (unsigned sec=0;sec<=1;sec++) {
        secondary=sec; info.level=sec ? VK_COMMAND_BUFFER_LEVEL_SECONDARY : VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        for (unsigned step=1;step<=25;step++) {
            attempts=0; fail_at=step;
            memset(handles,0x77,sizeof(handles));
            VkResult rc=vk_common_AllocateCommandBuffers((VkDevice)&device.vk,&info,handles);
            if (step<=24) {
                assert(rc==(step%3==0 ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_ERROR_OUT_OF_HOST_MEMORY));
                for (unsigned n=0;n<8;n++) assert(!handles[n]);
            } else {
                assert(rc==VK_SUCCESS && linked==8 && descriptors==8*MAX_BIND_POINTS);
                for (unsigned n=0;n<8;n++) radv_destroy_cmd_buffer((struct vk_command_buffer *)handles[n]);
            }
            verify_empty();
        }
    }
    secondary=false; fail_at=0;
}
static void trace_owner(void)
{
    struct vk_command_buffer *c=NULL;
    device.rra_trace.copy_after_build=true;
    assert(radv_create_cmd_buffer(&pool,0,&c)==VK_SUCCESS);
    struct radv_cmd_buffer *owner=(struct radv_cmd_buffer *)c;
    struct radv_rra_accel_struct_data data={0};
    track(owner,&data,128); track(owner,&data,128);
    assert(data.buffer->ref_cnt==2 && backing==1);
    struct radv_rra_accel_struct_buffer *old=data.buffer;
    fail_rra=true; track(owner,&data,256); fail_rra=false;
    assert(c->error==VK_ERROR_OUT_OF_DEVICE_MEMORY && data.size==128 && data.buffer==old);
    c->error=VK_SUCCESS;
    fail_at=attempts+1; track(owner,&data,256); fail_at=0;
    assert(c->error==VK_ERROR_OUT_OF_HOST_MEMORY && data.buffer==old && backing==1);
    c->error=VK_SUCCESS;
    fail_add=true; track(owner,&data,256); fail_add=false;
    assert(c->error==VK_ERROR_OUT_OF_HOST_MEMORY && data.buffer->ref_cnt==1 && old->ref_cnt==1);
    track(owner,&data,256);
    assert(data.buffer->ref_cnt==2);
    radv_destroy_cmd_buffer(c);
    assert(backing==1 && data.buffer->ref_cnt==1);
    radv_rra_accel_struct_buffer_unref(&device,data.buffer);
    verify_empty();
}
static void dma(void)
{
    device.shader_use_invisible_vram=true;
    for (unsigned mode=0;mode<19;mode++) {
        attempts=stage=0;
        fail_ctx=mode==1; fail_sync=mode>=2 && mode<=4 ? mode-1 : 0;
        fail_at=mode>=5 && mode<=17 ? mode-4 : 0;
        fail_sem=mode==18;
        VkResult r=radv_init_shader_upload_queue(&device);
        assert((r==VK_SUCCESS)==(mode==0));
        radv_destroy_shader_upload_queue(&device);
        device.shader_upload_sem=VK_NULL_HANDLE;
        verify_empty();
    }
}
int main(void)
{
    list_inithead(&pool.members);
    radv_cmd_buffer_ops.create=radv_create_cmd_buffer;
    struct vk_command_buffer *c=(void *)1;
    fail_init=true;
    assert(radv_create_cmd_buffer(&pool,0,&c)==VK_ERROR_INITIALIZATION_FAILED && !c);
    fail_init=false; verify_empty();
    struct radv_cmd_stream *cs=(void *)1;
    fail_cs=true; submitted=0;
    assert(radv_create_cmd_stream(&device,AMD_IP_GFX,false,&cs)==VK_ERROR_OUT_OF_DEVICE_MEMORY && !cs);
    fail_cs=false; verify_empty();
    device.utrace.context=&pool;
    for (unsigned i=0;i<2;i++) {
        attempts=0; fail_at=i ? 4 : 0;
        assert(radv_create_cmd_buffer(&pool,0,&c)==VK_SUCCESS && c);
        assert(traces==!i);
        radv_destroy_cmd_buffer(c);
        verify_empty();
    }
    device.utrace.context=NULL;
    pool.queue_family_index=RADV_QUEUE_SPARSE;
    assert(radv_create_cmd_buffer(&pool,0,&c)==VK_SUCCESS && c);
    radv_destroy_cmd_buffer(c);
    pool.queue_family_index=0;
    fail_at=0;
    verify_empty();
    allocate_batch();
    trace_owner();
    dma();
    puts("RADV command ownership: primary + secondary, 48 OOM sites, null handles, sparse, RRA, DMA and teardown passed");
}
