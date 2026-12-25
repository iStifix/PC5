/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Reuse the engine's headless image/fence/readback fixtures. */
#define main engine_self_test
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wreturn-type"
#include "../pc5-fsr4/test_vulkan.c"
#pragma GCC diagnostic pop
#undef main
#include "provider.h"
#ifndef PC5_TELEMETRY
#define PC5_TELEMETRY 1
#endif

static VkInstance root;
static unsigned capabilities = 3, passed, created, destroyed, configured, queried;
static int origin;
static const Pc5Header *expected;
static const Pc5Alloc host_alloc = {0};
static unsigned reject_destroy, reject_create;
static unsigned expect_reset, accept_original;
static unsigned core_lookups;
static unsigned event_reads, event_creates, event_resets, event_destroys, frees, fail_status;
static void **check_busy;

static void must_be_busy(void)
{
    if (!check_busy) return;
    /* A driver or original-provider callback can re-enter the bridge.
     * A table lock held across the callback would deadlock this test. */
    void **owner = check_busy;
    check_busy = NULL;
    assert(ffxDestroyContext(owner,&host_alloc)==PC5_FFX_RUNTIME_ERROR && *owner==&origin);
    assert(ffxDispatch(owner,expected)==PC5_FFX_RUNTIME_ERROR && *owner==&origin);
    check_busy = owner;
}
static VKAPI_ATTR VkResult VKAPI_CALL status_probe(VkDevice d,VkEvent event)
{
    ++event_reads;
    must_be_busy();
    return fail_status ? VK_ERROR_DEVICE_LOST : vkGetEventStatus(d,event);
}
static VKAPI_ATTR VkResult VKAPI_CALL event_probe(VkDevice d,const VkEventCreateInfo *info,
                                                 const VkAllocationCallbacks *alloc,VkEvent *out)
{
    ++event_creates;
    return vkCreateEvent(d,info,alloc,out);
}
static VKAPI_ATTR void VKAPI_CALL destroy_probe(VkDevice d,VkEvent event,const VkAllocationCallbacks *alloc)
{
    ++event_destroys;
    vkDestroyEvent(d,event,alloc);
}
static VKAPI_ATTR VkResult VKAPI_CALL reset_probe(VkDevice d,VkEvent event)
{
    ++event_resets;
    return vkResetEvent(d,event);
}
static VKAPI_ATTR void VKAPI_CALL free_probe(VkDevice d,VkDeviceMemory memory,const VkAllocationCallbacks *alloc)
{
    ++frees;
    must_be_busy();
    vkFreeMemory(d,memory,alloc);
}
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL watched_proc(VkDevice d,const char *name)
{
    assert(strcmp(name,"vkQueueWaitIdle") && strcmp(name,"vkDeviceWaitIdle") && strcmp(name,"vkWaitForFences"));
    if (!strcmp(name,"vkGetEventStatus")) return (PFN_vkVoidFunction)status_probe;
    if (!strcmp(name,"vkCreateEvent")) return (PFN_vkVoidFunction)event_probe;
    if (!strcmp(name,"vkResetEvent")) return (PFN_vkVoidFunction)reset_probe;
    if (!strcmp(name,"vkDestroyEvent")) return (PFN_vkVoidFunction)destroy_probe;
    if (!strcmp(name,"vkFreeMemory")) return (PFN_vkVoidFunction)free_probe;
    return device_proc(d,name);
}

/* Exercise the name-selection contract on Vulkan 1.2 test hosts too.
 * The mock exposes the existing KHR command under its core alias. */
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL core_only(VkDevice dev, const char *name)
{
    assert(strcmp(name,"vkCmdPushDescriptorSetKHR"));
    if (!strcmp(name,"vkCmdPushDescriptorSet")) {
        ++core_lookups;
        return (PFN_vkVoidFunction)desc;
    }
    return device_proc(dev,name);
}

unsigned pc5_test_features(VkDevice d, VkPhysicalDevice p, VkInstance *instance)
{
    assert(d == device && p == physical);
    *instance = root;
    return capabilities;
}

static uint32_t original_create(void **ctx, Pc5Header *h, const Pc5Alloc *a)
{
    assert(h == expected && a == &host_alloc && !*ctx);
    if (reject_create) return 78;
    *ctx = &origin;
    ++created;
    return 0;
}

static uint32_t original_destroy(void **ctx,const Pc5Alloc *a)
{
    assert(a == &host_alloc && *ctx == &origin);
    if (reject_destroy) return 79;
    ++destroyed;
    *ctx = NULL;
    return 0;
}

static uint32_t original_dispatch(void **ctx,const Pc5Header *h)
{
    assert(*ctx == &origin);
    must_be_busy();
    if (expect_reset) {
        Pc5Dispatch copy;
        memcpy(&copy,expected,sizeof(copy));
        assert(h != expected && !copy.reset);
        copy.reset = true;
        assert(!memcmp(h,&copy,sizeof(copy)));
    } else assert(h == expected);
    ++passed;
    return accept_original ? 0 : 82;
}

static uint32_t original_query(void **ctx,Pc5Header *h)
{
    assert(h == expected && (!ctx || *ctx == &origin));
    ++queried;
    return 80;
}

static uint32_t original_configure(void **ctx,const Pc5Header *h)
{
    assert(h == expected && *ctx == &origin);
    ++configured;
    return 0;
}

static Pc5Resource resource(Target *t, uint32_t format, bool output)
{
    return (Pc5Resource){.handle=(void *)(uintptr_t)t->ext.image, .type=2,.format=format,.w=t->ext.width,
                         .h=t->ext.height,.levels=1,.depth=1,.usage=output ? 2u : 0u,.state=output ? 2u : 1u};
}

static void setup(void)
{
    VkApplicationInfo app={.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,.apiVersion=VK_API_VERSION_1_2};
    VkInstanceCreateInfo info={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,.pApplicationInfo=&app};
    CHECK(vkCreateInstance(&info,NULL,&root));
    uint32_t n=1;
    VkResult rc=vkEnumeratePhysicalDevices(root,&n,&physical);
    assert(n && (rc==VK_SUCCESS || rc==VK_INCOMPLETE));
    VkQueueFamilyProperties q[32];
    n=32;
    vkGetPhysicalDeviceQueueFamilyProperties(physical,&n,q);
    uint32_t f=0;
    while (f<n && !(q[f].queueFlags & VK_QUEUE_COMPUTE_BIT)) ++f;
    assert(f<n);
    float priority=1;
    VkDeviceQueueCreateInfo qi={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,.queueFamilyIndex=f,
                                .queueCount=1,.pQueuePriorities=&priority};
    const char *ext=VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME;
    VkPhysicalDeviceShaderFloat16Int8Features fp={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES,
                                                 .shaderFloat16=VK_TRUE};
    VkDeviceCreateInfo di={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.pNext=&fp,.queueCreateInfoCount=1,
                           .pQueueCreateInfos=&qi,.enabledExtensionCount=1,.ppEnabledExtensionNames=&ext};
    CHECK(vkCreateDevice(physical,&di,NULL,&device));
    push=(PFN_vkCmdPushDescriptorSetKHR)vkGetDeviceProcAddr(device,"vkCmdPushDescriptorSetKHR");
    assert(push);
    vkGetDeviceQueue(device,f,0,&queue);
    VkCommandPoolCreateInfo pi={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.queueFamilyIndex=f,
                                .flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    CHECK(vkCreateCommandPool(device,&pi,NULL,&pool));
    VkCommandBufferAllocateInfo ai={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=pool,
                                    .commandBufferCount=1,.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY};
    CHECK(vkAllocateCommandBuffers(device,&ai,&cmd));
    VkBufferCreateInfo bi={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.size=RESULTS*sizeof(uint16_t),
                           .usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    CHECK(vkCreateBuffer(device,&bi,NULL,&readback));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device,readback,&req);
    dst=allocate(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CHECK(vkBindBufferMemory(device,readback,dst,0));
}

int main(void)
{
    const Pc5FfxApi api = {original_create,original_destroy,original_dispatch,original_query,original_configure};
    const void *table[5];
    memcpy(table,&api,sizeof(table));
    assert(pc5FfxBind(NULL,table)==4);
    assert(!pc5FfxBind(&origin,table) && !pc5FfxBind(&origin,table));
    assert(pc5FfxBind(&passed,table)==4);
    setup();
    Pc5BackendVk vk = {{PC5_FFX_VK,NULL},device,physical,device_proc};
    Pc5Upscale create = {.header={PC5_FFX_CREATE,&vk.header},.flags=8,.render={LOW_W,LOW_H},.display={WIDTH,HEIGHT}};
    void *ctx = NULL;
    expected = &create.header;
    reject_create = 1;
    assert(ffxCreateContext(&ctx,&create.header,&host_alloc)==78 && !ctx);
    reject_create = 0;
    assert(!ffxCreateContext(&ctx,&create.header,&host_alloc) && ctx == &origin);
    Pc5UpscaleKey key = {.header={PC5_FFX_KEY,NULL}};
    expected=&key.header;
    for (unsigned i=0;i<5;++i) {
        key.key=i;
        assert(!ffxConfigure(&ctx,&key.header) && configured == i+1);
    }
    Pc5Header query={4,NULL};
    expected=&query;
    assert(ffxQuery(NULL,&query)==80 && ffxQuery(&ctx,&query)==80);
    begin();
    Target color=target(LOW_W,LOW_H,VK_FORMAT_R16G16B16A16_SFLOAT,0.8f,0.5f,0.2f);
    Target depth=target(LOW_W,LOW_H,VK_FORMAT_R32_SFLOAT,0.6f,0,0);
    Target mv=target(LOW_W,LOW_H,VK_FORMAT_R16G16B16A16_SFLOAT,0,0,0);
    Target out=target(WIDTH,HEIGHT,VK_FORMAT_R16G16B16A16_SFLOAT,0,0,0);
    Target ev=target(1,1,VK_FORMAT_R32_SFLOAT,1,0,0);
    Pc5Dispatch call={.header={PC5_FFX_DISPATCH,NULL},.cmd=cmd,.color=resource(&color,4,false),
        .depth=resource(&depth,28,false),.motion=resource(&mv,4,false),.output=resource(&out,4,true),
        .render={LOW_W,LOW_H},.pre_exposure=1,.motion_scale={LOW_W,LOW_H}};
    expected = &call.header;
    for (unsigned i=0;i<20;++i) {
        if (i) begin();
        if (i==2) call.exposure=resource(&ev,28,false);
        if (i==3) { call.reactive=call.depth; call.composition=call.depth; }
        call.reset=i==5;
        call.jitter.x=(i&1) ? -0.25f : 0.25f;
        const Pc5Dispatch before = call;
        assert(!ffxDispatch(&ctx,&call.header) && ctx==&origin);
        assert(!memcmp(&call,&before,sizeof(call)));
        copy_to_cpu(out.ext.image);
        submit();
        if (i==0 || i==19) verify_output();
    }
    assert(!passed && dispatches==280 && pushes==60 && updates==20);
    reject_destroy = 1;
    assert(ffxDestroyContext(&ctx,&host_alloc)==79 && ctx==&origin);
    reject_destroy = 0;
    Pc5Header reactive = {0x10006,NULL};
    expected = &reactive;
    assert(ffxDispatch(&ctx,&reactive)==82 && passed==1);
    /* A new requirement delegates to the owner's stale history. Reset
     * only a local copy and remember failed handback until success. */
    expected = &call.header;
    call.flags=1;
    expect_reset=1;
    Pc5FfxStats retained;
    assert(!pc5FfxStats(&retained,sizeof(retained)) && !!retained.gpu_bytes==PC5_TELEMETRY);
    assert(ffxDispatch(&ctx,&call.header)==82 && passed==2 && dispatches==280 && !call.reset);
    assert(!pc5FfxStats(&retained,sizeof(retained)) && !!retained.gpu_bytes==PC5_TELEMETRY);
    call.flags=0;
    accept_original=1;
    assert(!ffxDispatch(&ctx,&call.header) && passed==3 && !call.reset);
    assert(!pc5FfxStats(&retained,sizeof(retained)) && !retained.gpu_bytes);
    expect_reset=accept_original=0;
    assert(ffxDispatch(&ctx,&call.header)==82 && passed==4);
    assert(!ffxDestroyContext(&ctx,&host_alloc) && !ctx);

    vk.header.type=PC5_FFX_VK_OLD;
    create.flags=32;
    expected=&create.header;
    assert(!ffxCreateContext(&ctx,&create.header,&host_alloc));
    begin();
    call.sharpen=true;
    call.sharpness=0.5f;
    expected=&call.header;
    assert(!ffxDispatch(&ctx,&call.header));
    copy_to_cpu(out.ext.image);
    submit();
    verify_output();
    assert(dispatches==296);
    key.key=5;
    expected=&key.header;
    assert(!ffxConfigure(&ctx,&key.header) && configured==6);
    expected=&call.header;
    expect_reset=1;
    assert(ffxDispatch(&ctx,&call.header)==82);
    expect_reset=0;
    assert(!ffxDestroyContext(&ctx,&host_alloc));
    capabilities=1;
    expected=&create.header;
    assert(!ffxCreateContext(&ctx,&create.header,&host_alloc));
    expected=&call.header;
    assert(ffxDispatch(&ctx,&call.header)==82 && passed==6);
    assert(!ffxDestroyContext(&ctx,&host_alloc));
    Pc5Header unrelated={0x20000,NULL};
    expected=&unrelated;
    assert(!ffxCreateContext(&ctx,&unrelated,&host_alloc));
    assert(ffxDispatch(&ctx,&unrelated)==82 && passed==7);
    assert(!ffxDestroyContext(&ctx,&host_alloc));
    assert(created==destroyed && queried==2);
    Pc5FfxStats stats;
    assert(!pc5FfxStats(&stats,sizeof(stats)));
    assert(stats.accelerated==21*PC5_TELEMETRY && stats.initializations==2*PC5_TELEMETRY &&
           stats.device_rejections==PC5_TELEMETRY);
    assert(!stats.gpu_bytes);
    /* A valid image with the wrong output format rejects the graph
     * before recording. The owner gets the exact original descriptor
     * and no engine allocation remains after the handback. */
    capabilities=3;
    expected=&create.header;
    assert(!ffxCreateContext(&ctx,&create.header,&host_alloc));
    call.output.format=28;
    expected=&call.header;
    assert(ffxDispatch(&ctx,&call.header)==82 && passed==8 && dispatches==296);
    assert(!pc5FfxStats(&stats,sizeof(stats)) && !stats.gpu_bytes && stats.initializations==3*PC5_TELEMETRY);
    assert(!ffxDestroyContext(&ctx,&host_alloc) && !ctx && created==destroyed);
    vk.get_device=core_only;
    capabilities=16|8; /* Push alone cannot run the model. */
    expected=&create.header;
    assert(!ffxCreateContext(&ctx,&create.header,&host_alloc));
    assert(!core_lookups && !ffxDestroyContext(&ctx,&host_alloc));
    capabilities=16|8|2;
    assert(!ffxCreateContext(&ctx,&create.header,&host_alloc));
    assert(core_lookups==1);
    call.output.format=4;
    expected=&call.header;
    begin();
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(physical,&props);
    if (props.apiVersion >= VK_MAKE_API_VERSION(0,1,4,0)) {
        assert(!ffxDispatch(&ctx,&call.header) && core_lookups==2 && dispatches==312);
        copy_to_cpu(out.ext.image);
        submit();
        verify_output();
    } else {
        assert(ffxDispatch(&ctx,&call.header)==82 && core_lookups==1 && dispatches==296);
        submit();
    }
    assert(!ffxDestroyContext(&ctx,&host_alloc) && !ctx && created==destroyed);
    /* Hand back while two real dispatches are recorded but unsubmitted.
     * Keep their storage through a status failure, drain it exactly once
     * after the real fence signals, and leave event destruction to teardown. */
    capabilities=3;
    vk.get_device=watched_proc;
    expected=&create.header;
    assert(!ffxCreateContext(&ctx,&create.header,&host_alloc));
    expected=&call.header;
    call.output.format=4;
    call.flags=0;
    begin();
    assert(!ffxDispatch(&ctx,&call.header));
    assert(!ffxDispatch(&ctx,&call.header));
    assert(event_creates==2 && !event_destroys && !event_resets && event_reads==1);
    assert(!pc5FfxStats(&stats,sizeof(stats)) && !!stats.gpu_bytes==PC5_TELEMETRY);
    const uint64_t live=stats.gpu_bytes;
    const unsigned before_frees=frees;
    call.flags=1;
    check_busy=&ctx;
    accept_original=expect_reset=1;
    assert(!ffxDispatch(&ctx,&call.header) && event_reads==2 && !call.reset);
    expect_reset=0;
    assert(!ffxDispatch(&ctx,&call.header) && event_reads==3 && frees==before_frees);
    assert(!pc5FfxStats(&stats,sizeof(stats)) && stats.gpu_bytes==live);
    copy_to_cpu(out.ext.image);
    submit();
    verify_output();
    fail_status=1;
    assert(!ffxDispatch(&ctx,&call.header) && event_reads==4 && frees==before_frees);
    assert(!pc5FfxStats(&stats,sizeof(stats)) && stats.gpu_bytes==live);
    fail_status=0;
    assert(!ffxDispatch(&ctx,&call.header) && event_reads==6 && frees>before_frees);
    assert(!pc5FfxStats(&stats,sizeof(stats)) && !stats.gpu_bytes);
    const unsigned drained=frees;
    assert(!ffxDispatch(&ctx,&call.header) && event_reads==6 && frees==drained);
    assert(event_creates==2 && !event_destroys && !event_resets);
    check_busy=NULL;
    reject_destroy=1;
    assert(ffxDestroyContext(&ctx,&host_alloc)==79 && ctx==&origin && !event_destroys);
    reject_destroy=0;
    assert(!ffxDestroyContext(&ctx,&host_alloc) && !ctx && created==destroyed);
    assert(frees==drained && event_destroys==2 && !event_resets);
    puts("FFX handback: unsubmitted lists, faulted poll, one-time drain, re-entry and destroy retry passed");
    destroy_target(ev); destroy_target(out); destroy_target(mv); destroy_target(depth); destroy_target(color);
    vkDestroyBuffer(device,readback,NULL);
    vkFreeMemory(device,dst,NULL);
    vkDestroyCommandPool(device,pool,NULL);
    vkDestroyDevice(device,NULL);
    vkDestroyInstance(root,NULL);
    printf("PC5 FFX: %u dispatches, storage readback, push alias, bounded reuse and owner delegation passed\n",dispatches);
    return 0;
}
