/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Real Vulkan, synthetic endpoints only. No game, Steam DLL or model data.
 * The odd dimensions also exercise the last partial workgroup. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <vulkan/vulkan.h>

enum { W=1031, H=71, N=W*H, BYTES=N*4 };
struct Push { float phase; uint32_t bgra; float white_nits, peak_nits; };
_Static_assert(sizeof(struct Push)==16, "resolve push constants");

static VkDevice device;
static VkPhysicalDeviceMemoryProperties memory;
static VkDeviceMemory allocate(const VkMemoryRequirements *req, VkMemoryPropertyFlags needed)
{
    for (uint32_t i=0; i<memory.memoryTypeCount; ++i) {
        if (!(req->memoryTypeBits & (1u<<i)) || (memory.memoryTypes[i].propertyFlags & needed)!=needed) continue;
        VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        a.allocationSize=req->size;
        a.memoryTypeIndex=i;
        VkDeviceMemory mem;
        assert(vkAllocateMemory(device,&a,NULL,&mem)==VK_SUCCESS);
        return mem;
    }
    abort();
}

static VkShaderModule load_shader(const char *path)
{
    FILE *f=fopen(path,"rb");
    assert(f && !fseek(f,0,SEEK_END));
    long size=ftell(f);
    assert(size>0 && size%4==0 && !fseek(f,0,SEEK_SET));
    uint32_t *data=malloc(size);
    assert(data && fread(data,size,1,f)==1);
    fclose(f);
    VkShaderModuleCreateInfo info={VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize=(size_t)size;
    info.pCode=data;
    VkShaderModule module;
    assert(vkCreateShaderModule(device,&info,NULL,&module)==VK_SUCCESS);
    free(data);
    return module;
}

static uint32_t gray(unsigned x,unsigned bits)
{
    return x | (x<<bits) | (x<<(2*bits)) | (UINT32_MAX << (3*bits));
}

/* Each strip pans an edge by 18 pixels. Only a three-pixel band near
 * each endpoint has a synthetic ghost. Give other pixels an accurate
 * intermediate, including the true moving edge at the selected phase. */
static void scene(uint32_t *pixels, unsigned bits, float phase)
{
    uint32_t mask=(1u<<bits)-1, unit=1u<<(bits-8);
    for (int y=0;y<H;++y) for (int x=0;x<W;++x) {
        unsigned i=y*W+x;
        uint32_t a,b,g;
        if (y<12) {
            uint32_t r=x&mask, green=(x^151)&mask, blue=mask-r;
            a=b=g=r | (green<<bits) | (blue<<(2*bits)) | ((unsigned)y<<(3*bits));
        } else if (y<24) {
            /* Full-frame fade, two coincident colors, a third surface,
             * and changes too subtle to support motion confidence. */
            a=gray(10*unit,bits);
            b=gray(210*unit,bits);
            g=gray((unsigned)((10+200*phase)*unit),bits);
            if (x>=240 && x<480) b=a;
            if (x>=480 && x<720) g=gray(16*unit,bits)+(150*unit);
            if (x>=720) { b=gray(13*unit,bits);g=gray(12*unit,bits); }
        } else {
            int d=y<45 ? x%42-12 : y-49;
            unsigned lo=(y<32 ? 2 : 32)*unit;
            unsigned hi=(y<32 ? 24 : 244)*unit;
            if (x%84>=42) { unsigned swap=hi;hi=lo;lo=swap; }
            a=gray(d<0 ? lo : hi,bits);
            b=gray(d<18 ? lo : hi,bits);
            unsigned target=d<18*phase ? lo : hi;
            if (d>=0 && d<3) target=(lo*3+hi+2)/4;
            if (d>=15 && d<18) target=(hi*3+lo+2)/4;
            g=gray(target,bits);
        }
        pixels[i]=a; pixels[N+i]=b; pixels[2*N+i]=g;
    }
}

static void verify(const uint32_t *pixels,unsigned bits,struct Push push)
{
    unsigned ghost=0, improved=0, dark=0, vertical=0, exact=0;
    uint64_t old_error=0,new_error=0;
    unsigned mask=(1u<<bits)-1;
    for (int y=0;y<H;++y) for (int x=0;x<W;++x) {
        unsigned i=y*W+x;
        uint32_t g=pixels[2*N+i], output=pixels[3*N+i];
        if (push.bgra) output=(output&0xff00ff00u) | ((output&255u)<<16) | ((output>>16)&255u);
        assert((g>>(bits*3))==(output>>(bits*3)));
        int d=y<45 ? x%42-12 : y-49;
        if (y<24 || d<0 || d>=18 || (d>=3 && d<15)) {
            if (output!=g) fprintf(stderr,"changed x=%d y=%d phase=%f expected=%08x got=%08x\n",x,y,push.phase,g,output);
            assert(output==g);
            ++exact;
            continue;
        }
        unsigned ref=(d<3 ? pixels[N+i] : pixels[i]) & mask;
        unsigned old=g&mask, now=output&mask;
        assert(output==gray(now,bits));
        int before=abs((int)old-(int)ref), after=abs((int)now-(int)ref);
        assert(after<=before);
        ++ghost;
        if (after<before) {
            ++improved;
            if (y<32) ++dark;
            if (y>=45) ++vertical;
        }
        old_error+=before;
        new_error+=after;
    }
    assert(dark && vertical && 2*new_error<old_error);
    printf("LSFG resolve %u-bit phase=%.3f BGRA=%u unchanged=%u synthetic edges=%u/%u absolute error=%llu->%llu\n",
           bits,push.phase,push.bgra,exact,improved,ghost,(unsigned long long)old_error,(unsigned long long)new_error);
}

static void exercise(const char *path, unsigned bits, VkQueue queue, VkCommandBuffer cb)
{
    VkFormat format=bits==8 ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    VkImage images[3];
    VkImageView views[3];
    VkDeviceMemory mem[3];
    VkBuffer buffer;
    VkBufferCreateInfo bi={VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size=4*BYTES;
    bi.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    assert(vkCreateBuffer(device,&bi,NULL,&buffer)==VK_SUCCESS);
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device,buffer,&req);
    VkDeviceMemory stage=allocate(&req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    assert(vkBindBufferMemory(device,buffer,stage,0)==VK_SUCCESS);
    void *pointer;
    assert(vkMapMemory(device,stage,0,bi.size,0,&pointer)==VK_SUCCESS);
    VkSampler sampler;
    VkSamplerCreateInfo si={VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter=si.minFilter=VK_FILTER_LINEAR;
    si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    assert(vkCreateSampler(device,&si,NULL,&sampler)==VK_SUCCESS);
    VkImageSubresourceRange range={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    VkDescriptorSetLayoutBinding bindings[3]={0};
    VkDescriptorImageInfo info[3]={0};
    VkWriteDescriptorSet write[3]={0};
    VkImageMemoryBarrier sync[3]={0};
    for (unsigned i=0;i<3;++i) {
        VkImageCreateInfo ci={VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType=VK_IMAGE_TYPE_2D;
        ci.format=format;
        ci.extent=(VkExtent3D){W,H,1};
        ci.mipLevels=ci.arrayLayers=1;
        ci.samples=VK_SAMPLE_COUNT_1_BIT;
        ci.usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT | (i==2 ?
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_SAMPLED_BIT);
        assert(vkCreateImage(device,&ci,NULL,images+i)==VK_SUCCESS);
        vkGetImageMemoryRequirements(device,images[i],&req);
        mem[i]=allocate(&req,0);
        assert(vkBindImageMemory(device,images[i],mem[i],0)==VK_SUCCESS);
        VkImageViewCreateInfo vi={VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.viewType=VK_IMAGE_VIEW_TYPE_2D;
        vi.format=format;
        vi.image=images[i];
        vi.subresourceRange=range;
        assert(vkCreateImageView(device,&vi,NULL,views+i)==VK_SUCCESS);
        unsigned slot=i==2 ? 3 : i;
        VkDescriptorType type=i==2 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i]=(VkDescriptorSetLayoutBinding){slot,type,1,VK_SHADER_STAGE_COMPUTE_BIT,NULL};
        info[i]=(VkDescriptorImageInfo){i<2?sampler:VK_NULL_HANDLE,views[i],VK_IMAGE_LAYOUT_GENERAL};
        write[i]=(VkWriteDescriptorSet){.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstBinding=slot,.descriptorCount=1,.descriptorType=type,.pImageInfo=info+i};
        sync[i]=(VkImageMemoryBarrier){.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,.image=images[i],
            .oldLayout=VK_IMAGE_LAYOUT_UNDEFINED,.newLayout=VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,
            .dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,.subresourceRange=range};
    }
    VkDescriptorSetLayout layout;
    VkDescriptorSetLayoutCreateInfo lci={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount=3,.pBindings=bindings};
    assert(vkCreateDescriptorSetLayout(device,&lci,NULL,&layout)==VK_SUCCESS);
    VkDescriptorPoolSize pool_sizes[]={{bindings[0].descriptorType,2},{bindings[2].descriptorType,1}};
    VkDescriptorPoolCreateInfo pi={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets=1,.poolSizeCount=2,.pPoolSizes=pool_sizes};
    VkDescriptorPool pool;
    assert(vkCreateDescriptorPool(device,&pi,NULL,&pool)==VK_SUCCESS);
    VkDescriptorSet set;
    VkDescriptorSetAllocateInfo ai={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool=pool,.descriptorSetCount=1,.pSetLayouts=&layout};
    assert(vkAllocateDescriptorSets(device,&ai,&set)==VK_SUCCESS);
    for (unsigned i=0;i<3;++i) write[i].dstSet=set;
    vkUpdateDescriptorSets(device,3,write,0,NULL);
    VkPushConstantRange push_range={VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(struct Push)};
    VkPipelineLayoutCreateInfo pli={.sType=VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount=1,.pSetLayouts=&layout,.pushConstantRangeCount=1,.pPushConstantRanges=&push_range};
    VkPipelineLayout pl;
    assert(vkCreatePipelineLayout(device,&pli,NULL,&pl)==VK_SUCCESS);
    VkShaderModule module=load_shader(path);
    VkComputePipelineCreateInfo pci={.sType=VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage={.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage=VK_SHADER_STAGE_COMPUTE_BIT,.module=module,.pName="main"},.layout=pl};
    VkPipeline pipeline;
    assert(vkCreateComputePipelines(device,VK_NULL_HANDLE,1,&pci,NULL,&pipeline)==VK_SUCCESS);
    VkPipelineStageFlags transfer=VK_PIPELINE_STAGE_TRANSFER_BIT,compute=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    for (unsigned k=0;k<(bits==8 ? 6u:3u);++k) {
        const float phases[]={1.f/3,0.5f,2.f/3};
        struct Push push={phases[k%3],k/3,203.f,1000.f};
        scene(pointer,bits,push.phase);
        VkCommandBufferBeginInfo start={VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        assert(vkResetCommandBuffer(cb,0)==VK_SUCCESS && vkBeginCommandBuffer(cb,&start)==VK_SUCCESS);
        vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,transfer,0,0,NULL,0,NULL,3,sync);
        VkBufferImageCopy copy={.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},.imageExtent={W,H,1}};
        for (unsigned i=0;i<3;++i) {
            copy.bufferOffset=i*BYTES;
            vkCmdCopyBufferToImage(cb,buffer,images[i],VK_IMAGE_LAYOUT_GENERAL,1,&copy);
        }
        VkMemoryBarrier b={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER,.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
        vkCmdPipelineBarrier(cb,transfer,compute,0,1,&b,0,NULL,0,NULL);
        vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
        vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_COMPUTE,pl,0,1,&set,0,NULL);
        vkCmdPushConstants(cb,pl,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(push),&push);
        vkCmdDispatch(cb,(W+7)/8,(H+7)/8,1);
        b.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;
        b.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cb,compute,transfer,0,1,&b,0,NULL,0,NULL);
        copy.bufferOffset=3*BYTES;
        vkCmdCopyImageToBuffer(cb,images[2],VK_IMAGE_LAYOUT_GENERAL,buffer,1,&copy);
        b.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cb,transfer,VK_PIPELINE_STAGE_HOST_BIT,0,1,&b,0,NULL,0,NULL);
        assert(vkEndCommandBuffer(cb)==VK_SUCCESS);
        VkSubmitInfo submit={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&cb};
        assert(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE)==VK_SUCCESS && vkQueueWaitIdle(queue)==VK_SUCCESS);
        verify(pointer,bits,push);
    }
    vkDestroyPipeline(device,pipeline,NULL);
    vkDestroyShaderModule(device,module,NULL);
    vkDestroyPipelineLayout(device,pl,NULL);
    vkDestroyDescriptorPool(device,pool,NULL);
    vkDestroyDescriptorSetLayout(device,layout,NULL);
    vkDestroySampler(device,sampler,NULL);
    for (unsigned i=0;i<3;++i) {
        vkDestroyImageView(device,views[i],NULL);
        vkDestroyImage(device,images[i],NULL);
        vkFreeMemory(device,mem[i],NULL);
    }
    vkUnmapMemory(device,stage);
    vkDestroyBuffer(device,buffer,NULL);
    vkFreeMemory(device,stage,NULL);
}

int main(int argc,char **argv)
{
    assert(argc==3);
    VkApplicationInfo app={.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,.apiVersion=VK_API_VERSION_1_1};
    VkInstanceCreateInfo ici={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,.pApplicationInfo=&app};
    VkInstance instance;
    assert(vkCreateInstance(&ici,NULL,&instance)==VK_SUCCESS);
    uint32_t count=1;
    VkPhysicalDevice gpu;
    VkResult rc=vkEnumeratePhysicalDevices(instance,&count,&gpu);
    assert((rc==VK_SUCCESS||rc==VK_INCOMPLETE)&&count==1);
    vkGetPhysicalDeviceMemoryProperties(gpu,&memory);
    VkPhysicalDeviceFeatures features;
    vkGetPhysicalDeviceFeatures(gpu,&features);
    assert(features.shaderStorageImageExtendedFormats);
    features=(VkPhysicalDeviceFeatures){.shaderStorageImageExtendedFormats=VK_TRUE};
    VkQueueFamilyProperties queues[32];
    count=32;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu,&count,queues);
    unsigned family=0;
    while (family<count && !(queues[family].queueFlags & VK_QUEUE_COMPUTE_BIT)) ++family;
    assert(family<count);
    float priority=1;
    VkDeviceQueueCreateInfo queue_info={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex=family,.queueCount=1,.pQueuePriorities=&priority};
    VkDeviceCreateInfo device_info={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount=1,.pQueueCreateInfos=&queue_info,.pEnabledFeatures=&features};
    assert(vkCreateDevice(gpu,&device_info,NULL,&device)==VK_SUCCESS);
    VkQueue queue;
    vkGetDeviceQueue(device,family,0,&queue);
    VkCommandPoolCreateInfo pool_info={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,.queueFamilyIndex=family};
    VkCommandPool pool;
    assert(vkCreateCommandPool(device,&pool_info,NULL,&pool)==VK_SUCCESS);
    VkCommandBufferAllocateInfo cmd={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool=pool,.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY,.commandBufferCount=1};
    VkCommandBuffer cb;
    assert(vkAllocateCommandBuffers(device,&cmd,&cb)==VK_SUCCESS);
    exercise(argv[1],8,queue,cb);
    exercise(argv[2],10,queue,cb);
    vkDestroyCommandPool(device,pool,NULL);
    vkDestroyDevice(device,NULL);
    vkDestroyInstance(instance,NULL);
    return 0;
}
