/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Headless Vulkan. Exercise the actual SPIR-V, recurrent history, raw
 * views and bounded retirement. No presentation or device-idle waits. */
#include "pc5_fsr4.h"
#include "prism/fsr4i8_engine.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(call) do { VkResult rc_ = (call); if (rc_ != VK_SUCCESS) { \
    fprintf(stderr, "%s:%d: %s returned %d\n", __FILE__,__LINE__,#call,(int)rc_); abort(); } } while(0)
enum { WIDTH=83, HEIGHT=67, LOW_W=55, LOW_H=45, RESULTS=WIDTH*HEIGHT*4 };
static VkDevice device;
static VkPhysicalDevice physical;
static VkQueue queue;
static VkCommandPool pool;
static VkCommandBuffer cmd;
static VkBuffer readback;
static VkDeviceMemory dst;
static unsigned dispatches, pushes, updates;
static PFN_vkCmdPushDescriptorSetKHR push;

static VKAPI_ATTR void VKAPI_CALL dispatch(VkCommandBuffer cb,uint32_t x,uint32_t y,uint32_t z)
{
    assert(x && y && z == 1);
    ++dispatches;
    vkCmdDispatch(cb,x,y,z);
}
static VKAPI_ATTR void VKAPI_CALL desc(VkCommandBuffer cb,VkPipelineBindPoint bp,VkPipelineLayout l,
                                       uint32_t set,uint32_t n,const VkWriteDescriptorSet *w)
{
    assert(n == 10 || n == 2 || n == 9 || n == 3 || n == 4);
    ++pushes;
    push(cb,bp,l,set,n,w);
}
static VKAPI_ATTR void VKAPI_CALL update(VkCommandBuffer cb,VkBuffer buf,VkDeviceSize at,
                                        VkDeviceSize len,const void *data)
{
    assert(!at && len == 128);
    ++updates;
    vkCmdUpdateBuffer(cb,buf,at,len,data);
}
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL device_proc(VkDevice dev, const char *name)
{
    if (!strcmp(name,"vkCmdDispatch")) return (PFN_vkVoidFunction)dispatch;
    if (!strcmp(name,"vkCmdPushDescriptorSetKHR")) return (PFN_vkVoidFunction)desc;
    if (!strcmp(name,"vkCmdUpdateBuffer")) return (PFN_vkVoidFunction)update;
    return vkGetDeviceProcAddr(dev,name);
}
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL no_push(VkDevice dev, const char *name)
{
    return !strcmp(name,"vkCmdPushDescriptorSetKHR") ? NULL : vkGetDeviceProcAddr(dev,name);
}
static VkDeviceMemory allocate(VkMemoryRequirements req, VkMemoryPropertyFlags mask)
{
    VkPhysicalDeviceMemoryProperties props;
    vkGetPhysicalDeviceMemoryProperties(physical,&props);
    for (unsigned i=0;i<props.memoryTypeCount;i++)
        if ((req.memoryTypeBits & (1u << i)) && (props.memoryTypes[i].propertyFlags & mask) == mask) {
            VkMemoryAllocateInfo info = {.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize=req.size,
                                         .memoryTypeIndex=i};
            VkDeviceMemory memory;
            CHECK(vkAllocateMemory(device,&info,NULL,&memory));
            return memory;
        }
    abort();
}

static void begin(void)
{
    CHECK(vkResetCommandBuffer(cmd,0));
    VkCommandBufferBeginInfo info={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                   .flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    CHECK(vkBeginCommandBuffer(cmd,&info));
}

static void submit(void)
{
    CHECK(vkEndCommandBuffer(cmd));
    VkFenceCreateInfo info = {.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    CHECK(vkCreateFence(device,&info,NULL,&fence));
    VkSubmitInfo si={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&cmd};
    CHECK(vkQueueSubmit(queue,1,&si,fence));
    CHECK(vkWaitForFences(device,1,&fence,VK_TRUE,UINT64_C(15000000000)));
    vkDestroyFence(device,fence,NULL);
}

typedef struct Target {
    Pc5Fsr4Image ext;
    VkDeviceMemory memory;
    VkImageView borrowed;
} Target;
static Target target(unsigned w,unsigned h,VkFormat fmt,float red,float green,float blue)
{
    Target t={.ext={.format=fmt,.width=w,.height=h,.layout=VK_IMAGE_LAYOUT_GENERAL}};
    VkImageCreateInfo info = {.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,.imageType=VK_IMAGE_TYPE_2D,
        .format=fmt,.extent={w,h,1},.mipLevels=1,.arrayLayers=1,.samples=VK_SAMPLE_COUNT_1_BIT,
        .usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|
               VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT};
    CHECK(vkCreateImage(device,&info,NULL,&t.ext.image));
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(device,t.ext.image,&req);
    t.memory=allocate(req,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    CHECK(vkBindImageMemory(device,t.ext.image,t.memory,0));
    VkImageSubresourceRange range={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    VkImageViewCreateInfo vi={.sType=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,.image=t.ext.image,
                              .viewType=VK_IMAGE_VIEW_TYPE_2D,.format=fmt,.subresourceRange=range};
    CHECK(vkCreateImageView(device,&vi,NULL,&t.borrowed));
    VkImageMemoryBarrier clear={.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .oldLayout=VK_IMAGE_LAYOUT_UNDEFINED,.newLayout=VK_IMAGE_LAYOUT_GENERAL,.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,
        .srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,
        .image=t.ext.image,.subresourceRange=range};
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,NULL,0,NULL,1,&clear);
    VkClearColorValue value={.float32={red,green,blue,1.0f}};
    vkCmdClearColorImage(cmd,t.ext.image,VK_IMAGE_LAYOUT_GENERAL,&value,1,&range);
    return t;
}

static void destroy_target(Target t)
{
    vkDestroyImageView(device,t.borrowed,NULL);
    vkDestroyImage(device,t.ext.image,NULL);
    vkFreeMemory(device,t.memory,NULL);
}

static void copy_to_cpu(VkImage image)
{
    VkBufferImageCopy copy={.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},.imageExtent={WIDTH,HEIGHT,1}};
    vkCmdCopyImageToBuffer(cmd,image,VK_IMAGE_LAYOUT_GENERAL,readback,1,&copy);
    VkMemoryBarrier ready={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER,.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,
                           .dstAccessMask=VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&ready,0,NULL,0,NULL);
}

static void verify_output(void)
{
    void *ptr;
    CHECK(vkMapMemory(device,dst,0,RESULTS*sizeof(uint16_t),0,&ptr));
    const uint16_t *pixels=ptr;
    for (unsigned i=0;i<RESULTS;i+=4) {
        for (unsigned n=0;n<3;n++)
            assert(pixels[i+n] && pixels[i+n] < 0x7c00u);
        assert(pixels[i] > pixels[i+1] && pixels[i+1] > pixels[i+2] && pixels[i+3] == 0x3c00);
    }
    printf("FSR4: %ux%u, %u valid pixels, center half RGBA %04x %04x %04x %04x\n",
           WIDTH,HEIGHT,RESULTS/4,pixels[RESULTS/2-2],pixels[RESULTS/2-1],pixels[RESULTS/2],pixels[RESULTS/2+1]);
    vkUnmapMemory(device,dst);
}

/* An FFX jitter displaces the rasterized scene by +j render pixels.
 * Sample the analytic scene at (pixel - j), so reconstruction must
 * sample the input at (pixel + j). Track two narrow crossing lines,
 * moving the camera for 12 frames and then holding it still. */
static void check_motion(Pc5Fsr4 *ctx, Pc5Fsr4Frame f)
{
    static const float phase[][2] = {
        {0.375f,-0.375f}, {-0.375f,0.375f}, {0.125f,0.25f}, {-0.125f,-0.25f},
        {0.3125f,0.125f}, {-0.3125f,-0.125f}, {0.25f,-0.3125f}, {-0.25f,0.3125f}
    };
    float data[LOW_H][LOW_W][4];
    begin();
    Target input=target(LOW_W,LOW_H,VK_FORMAT_R32G32B32A32_SFLOAT,0,0,0);
    Target output=target(WIDTH,HEIGHT,VK_FORMAT_R32G32B32A32_SFLOAT,0,0,0);
    submit();
    f.color=input.ext;
    f.output=output.ext;
    f.sharpness=0;
    f.inverted_depth=1;
    f.auto_exposure=0;
    f.jittered_motion=0;
    const VkImageSubresourceRange range={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    const VkBufferImageCopy copy={.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},
                                  .imageExtent={LOW_W,LOW_H,1}};
    VkMemoryBarrier ready={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT};
    void *mapped;
    CHECK(vkMapMemory(device,dst,0,RESULTS*sizeof(float),0,&mapped));
    const float *pixels=mapped;
    double mae[2][2]={{0}}, shift[2][2];
    uint64_t serial;
    for (unsigned i=0;i<26;++i) {
        const unsigned n=i<2 ? i : (i-2)%8;
        const unsigned moved=i<2 ? 0 : i<14 ? i-2 : 11;
        const float center[]={24.0f + moved*0.5f,24.0f - moved*0.25f};
        f.reset=i<=2;
        f.jitter_x=phase[n][0];
        f.jitter_y=phase[n][1];
        for (unsigned y=0;y<LOW_H;++y)
            for (unsigned x=0;x<LOW_W;++x) {
                /* First two frames have identical input and opposite
                 * jitter. Measure each axis directly before using history. */
                float dx=x-center[0]-(i<2 ? 0 : f.jitter_x);
                float dy=y-center[1]-(i<2 ? 0 : f.jitter_y);
                data[y][x][0]=0.04f+0.8f/(1+dx*dx*dx*dx*0.125f);
                data[y][x][1]=0.04f+0.8f/(1+dy*dy*dy*dy*0.125f);
                data[y][x][2]=0.04f;
                data[y][x][3]=1;
            }
        begin();
        vkCmdUpdateBuffer(cmd,readback,0,sizeof(data),data);
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0,1,&ready,0,NULL,0,NULL);
        vkCmdCopyBufferToImage(cmd,readback,f.color.image,VK_IMAGE_LAYOUT_GENERAL,1,&copy);
        VkClearColorValue velocity={.float32={0,0,0,0}};
        if (i>2 && i<14) {
            velocity.float32[0]=-0.5f/LOW_W;
            velocity.float32[1]=0.25f/LOW_H;
        }
        vkCmdClearColorImage(cmd,f.motion.image,VK_IMAGE_LAYOUT_GENERAL,&velocity,1,&range);
        CHECK(pc5_fsr4_record(ctx,&f,&serial));
        copy_to_cpu(f.output.image);
        submit();
        pc5_fsr4_retire(ctx,serial);
        double weight[2]={0},moment[2]={0};
        for (unsigned y=8;y<HEIGHT-8;++y)
            for (unsigned x=8;x<WIDTH-8;++x) {
                const float coord[]={(x+0.5f)*LOW_W/WIDTH-0.5f,(y+0.5f)*LOW_H/HEIGHT-0.5f};
                const float *rgba=pixels+4*(y*WIDTH+x);
                assert(isfinite(rgba[0]) && isfinite(rgba[1]) && rgba[3]==1);
                for (unsigned axis=0;axis<2;++axis) {
                    double value=rgba[axis]-0.08;
                    if (value<=0 || fabs(coord[axis]-center[axis])>6) continue;
                    weight[axis]+=value;
                    moment[axis]+=value*(coord[axis]-center[axis]);
                }
            }
        for (unsigned axis=0;axis<2;++axis) {
            assert(weight[axis]>1);
            double error=moment[axis]/weight[axis];
            if (i<2) shift[i][axis]=error;
            else mae[i>=14][axis]+=fabs(error)/12;
        }
    }
    double dx=shift[0][0]-shift[1][0], dy=shift[0][1]-shift[1][1];
    printf("FSR4 Quality centroid (render px): reset delta %.4f %.4f, moving MAE %.4f %.4f, stopped MAE %.4f %.4f\n",
           dx,dy,mae[0][0],mae[0][1],mae[1][0],mae[1][1]);
    fflush(stdout);
    assert(dx < -0.4 && dx > -1.1 && dy > 0.4 && dy < 1.1);
    for (unsigned i=0;i<2;++i) assert(mae[i][0]<0.2 && mae[i][1]<0.2);
    vkUnmapMemory(device,dst);
    destroy_target(input);
    destroy_target(output);
}

int main(void)
{
    VkApplicationInfo app={.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,.apiVersion=VK_API_VERSION_1_2};
    VkInstanceCreateInfo instance_info={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,.pApplicationInfo=&app};
    VkInstance instance;
    CHECK(vkCreateInstance(&instance_info,NULL,&instance));
    uint32_t n=1;
    VkResult found=vkEnumeratePhysicalDevices(instance,&n,&physical);
    assert(n && (found==VK_SUCCESS || found==VK_INCOMPLETE));
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical,&properties);
    printf("GPU: %s\n",properties.deviceName);
    VkQueueFamilyProperties queues[32];
    n=32;
    vkGetPhysicalDeviceQueueFamilyProperties(physical,&n,queues);
    unsigned family=0;
    while (family<n && !(queues[family].queueFlags & VK_QUEUE_COMPUTE_BIT)) ++family;
    assert(family<n);
    float priority=1;
    VkDeviceQueueCreateInfo queue_info={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,.queueFamilyIndex=family,
                                         .queueCount=1,.pQueuePriorities=&priority};
    const char *extension=VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME;
    VkPhysicalDeviceShaderFloat16Int8Features fp={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES,
                                                 .shaderFloat16=VK_TRUE};
    VkPhysicalDeviceFeatures available, enabled={0};
    vkGetPhysicalDeviceFeatures(physical,&available);
    enabled.shaderStorageImageExtendedFormats = available.shaderStorageImageExtendedFormats;
    VkDeviceCreateInfo di={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.pNext=&fp,.pEnabledFeatures=&enabled,.queueCreateInfoCount=1,
                           .pQueueCreateInfos=&queue_info,.enabledExtensionCount=1,.ppEnabledExtensionNames=&extension};
    CHECK(vkCreateDevice(physical,&di,NULL,&device));
    push=(PFN_vkCmdPushDescriptorSetKHR)vkGetDeviceProcAddr(device,"vkCmdPushDescriptorSetKHR");
    assert(push);
    vkGetDeviceQueue(device,family,0,&queue);
    VkCommandPoolCreateInfo pi={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.queueFamilyIndex=family,
                                .flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    CHECK(vkCreateCommandPool(device,&pi,NULL,&pool));
    VkCommandBufferAllocateInfo ai={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=pool,
                                    .commandBufferCount=1,.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY};
    CHECK(vkAllocateCommandBuffers(device,&ai,&cmd));
    VkBufferCreateInfo bi={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.size=RESULTS*sizeof(float),
                           .usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    CHECK(vkCreateBuffer(device,&bi,NULL,&readback));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device,readback,&req);
    dst=allocate(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CHECK(vkBindBufferMemory(device,readback,dst,0));

    Pc5Fsr4Create cfg={.instance=instance,.physical=physical,.device=device,.gipa=vkGetInstanceProcAddr,
                       .gdpa=no_push,.width=WIDTH,.height=HEIGHT,.preset=PC5_FSR4_QUALITY,
                       .extended_formats=enabled.shaderStorageImageExtendedFormats};
    Pc5Fsr4 *ctx=NULL;
    assert(pc5_fsr4_create(&cfg,&ctx)==VK_ERROR_EXTENSION_NOT_PRESENT && !ctx);
    cfg.gdpa=device_proc;
    CHECK(pc5_fsr4_create(&cfg,&ctx));
    assert(pc5_fsr4_recorded_model(ctx)==PC5_FSR4_AUTO);
    uint64_t allocated=pc5_fsr4_allocated_bytes(ctx);
    assert(allocated >= WIDTH*HEIGHT*20u + OPTI_FSR4I8_SSBO_TOTAL_BYTES);
    printf("FSR4: %llu bytes GPU allocations excluding pipelines\n",(unsigned long long)allocated);
    begin();
    Target color=target(LOW_W,LOW_H,VK_FORMAT_R16G16B16A16_SFLOAT,0.8f,0.5f,0.2f);
    Target depth=target(LOW_W,LOW_H,VK_FORMAT_R32_SFLOAT,0.6f,0,0);
    Target mv=target(LOW_W,LOW_H,VK_FORMAT_R16G16B16A16_SFLOAT,0,0,0);
    Target out=target(WIDTH,HEIGHT,VK_FORMAT_R16G16B16A16_SFLOAT,0,0,0);
    Target exposure=target(1,1,VK_FORMAT_R32_SFLOAT,1,0,0);
    Pc5Fsr4Frame f={.cmd=cmd,.color=color.ext,.depth=depth.ext,.motion=mv.ext,.output=out.ext,
        .render_width=LOW_W,.render_height=LOW_H,.pre_exposure=1,.mv_scale_x=LOW_W,.mv_scale_y=LOW_H};
    Pc5Fsr4Frame invalid=f;
    invalid.output.image=invalid.color.image;
    uint64_t serial=999;
    assert(pc5_fsr4_record(ctx,&invalid,&serial)!=VK_SUCCESS && !serial && !dispatches);
    invalid=f; invalid.output.format=VK_FORMAT_R8_UINT;
    assert(pc5_fsr4_record(ctx,&invalid,&serial)==VK_ERROR_FORMAT_NOT_SUPPORTED && !dispatches);
    invalid=f; invalid.render_height=HEIGHT+1;
    assert(pc5_fsr4_record(ctx,&invalid,&serial)!=VK_SUCCESS && !dispatches);
    invalid=f; invalid.jitter_x=NAN;
    assert(pc5_fsr4_record(ctx,&invalid,&serial)!=VK_SUCCESS && !dispatches);
    CHECK(pc5_fsr4_record(ctx,&f,&serial));
    assert(serial==1 && dispatches==14 && pushes==3 && updates==1);
    assert(pc5_fsr4_recorded_model(ctx)==PC5_FSR4_QUALITY);
    copy_to_cpu(out.ext.image);
    submit();
    verify_output();

    begin();
    f.exposure=exposure.ext;
    f.jittered_motion=1;
    for (unsigned i=1;i<PC5_FSR4_MAX_IN_FLIGHT;++i) {
        f.jitter_x=(i&1) ? -0.25f : 0.25f;
        CHECK(pc5_fsr4_record(ctx,&f,&serial));
    }
    uint64_t last=serial;
    pc5_fsr4_retire(ctx,last+1);
    assert(pc5_fsr4_record(ctx,&f,&serial)==VK_NOT_READY && serial==0);
    assert(dispatches==14*PC5_FSR4_MAX_IN_FLIGHT && updates==PC5_FSR4_MAX_IN_FLIGHT);
    f.reset=1;
    f.color.view=color.borrowed; f.depth.view=depth.borrowed; f.motion.view=mv.borrowed;
    f.output.view=out.borrowed; f.exposure.view=exposure.borrowed;
    CHECK(pc5_fsr4_record(ctx,&f,&serial));
    assert(serial==last+1 && pc5_fsr4_allocated_bytes(ctx)==allocated);
    copy_to_cpu(out.ext.image);
    submit();
    verify_output();
    pc5_fsr4_retire(ctx,serial);
    begin();
    f.reset=0;
    f.color.view=VK_NULL_HANDLE;
    CHECK(pc5_fsr4_record(ctx,&f,&serial));
    copy_to_cpu(out.ext.image);
    submit();
    verify_output();
    pc5_fsr4_retire(ctx,serial);
    begin();
    unsigned base = dispatches;
    f.auto_exposure = VK_TRUE;
    f.sharpness = 0.75f;
    CHECK(pc5_fsr4_record(ctx,&f,&serial));
    CHECK(pc5_fsr4_record(ctx,&f,&serial));
    assert(dispatches==base+32);
    copy_to_cpu(out.ext.image);
    submit();
    verify_output();
    pc5_fsr4_retire(ctx,serial);
    check_motion(ctx,f);
    const VkFormat extra[] = { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R32G32B32A32_SFLOAT,
                               VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_A2B10G10R10_UNORM_PACK32 };
    for (unsigned i=0; i<sizeof(extra)/sizeof(*extra); ++i) {
        if (i>=2 && !cfg.extended_formats) continue;
        VkFormatProperties props;
        vkGetPhysicalDeviceFormatProperties(physical,extra[i],&props);
        VkFormatFeatureFlags uses = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        if ((props.optimalTilingFeatures & uses) != uses) continue;
        begin();
        Target extra_out = target(WIDTH, HEIGHT, extra[i], 0, 0, 0);
        f.output = extra_out.ext;
        f.auto_exposure=0;
        f.sharpness=0;
        CHECK(pc5_fsr4_record(ctx,&f,&serial));
        f.sharpness=0.4f;
        CHECK(pc5_fsr4_record(ctx,&f,&serial));
        submit();
        pc5_fsr4_retire(ctx,serial);
        destroy_target(extra_out);
        printf("Output format %u: POST and RCAS passed\n", (unsigned)extra[i]);
    }
    pc5_fsr4_destroy(ctx);
    destroy_target(exposure);
    destroy_target(out);
    destroy_target(mv);
    destroy_target(depth);
    destroy_target(color);
    vkDestroyBuffer(device,readback,NULL);
    vkFreeMemory(device,dst,NULL);
    vkDestroyCommandPool(device,pool,NULL);
    vkDestroyDevice(device,NULL);
    vkDestroyInstance(instance,NULL);
    puts("FSR4 Vulkan: real SPIR-V dispatches, exposure, jitter, reset, history and bounded view lifetimes passed");
}
