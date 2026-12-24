/* SPDX-License-Identifier: GPL-3.0-or-later */
/* PC5 FSR4 INT8. The host records directly into the caller's command
 * buffer. No private queue, wait, submission or application hooks. */
#include "pc5_fsr4.h"
#include "pc5_fsr4_preset.h"
#include "prism/fsr4i8_engine.h"
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "pc5_fsr4_data.h"

#define DEVICE_FUNCTIONS(X) \
    X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) \
    X(CreateImage) X(DestroyImage) X(GetImageMemoryRequirements) X(BindImageMemory) \
    X(AllocateMemory) X(FreeMemory) X(MapMemory) X(UnmapMemory) \
    X(CreateImageView) X(DestroyImageView) X(CreateSampler) X(DestroySampler) \
    X(CreateShaderModule) X(DestroyShaderModule) X(CreateComputePipelines) X(DestroyPipeline) \
    X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) X(CreatePipelineLayout) X(DestroyPipelineLayout) \
    X(CmdBindPipeline) X(CmdPushConstants) X(CmdDispatch) \
    X(CmdPipelineBarrier) X(CmdUpdateBuffer)

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define TRY(expr) do { VkResult result_ = (expr); if (result_ != VK_SUCCESS) return result_; } while (0)
#define CS VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
#define ALL VK_PIPELINE_STAGE_ALL_COMMANDS_BIT
#define R VK_ACCESS_SHADER_READ_BIT
#define W VK_ACCESS_SHADER_WRITE_BIT
#define RW (VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT)
#define STORAGE VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
#define IMAGE VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
#define SAMPLE VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE
#define LINEAR VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
#define UNIFORM VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
#define GENERAL VK_IMAGE_LAYOUT_GENERAL
#define HALF VK_FORMAT_R16G16B16A16_SFLOAT
#define BYTE VK_FORMAT_R8G8B8A8_UNORM

enum { PRE, CORE, POST, EXPOSURE, SHARPEN, LAYOUTS, INPUTS = 5, PASSES = OPTI_FSR4I8_PASS_COUNT };
static const VkDescriptorType bindings[LAYOUTS][10] = {
    {SAMPLE,SAMPLE,SAMPLE,LINEAR,LINEAR,SAMPLE,UNIFORM,IMAGE,STORAGE,STORAGE},
    {STORAGE,STORAGE},
    {SAMPLE,SAMPLE,SAMPLE,UNIFORM,IMAGE,IMAGE,IMAGE,STORAGE,STORAGE},
    {SAMPLE,IMAGE,STORAGE},
    {SAMPLE,SAMPLE,IMAGE,UNIFORM}
};
static const unsigned counts[LAYOUTS] = {10,2,9,3,4};
static const VkFormat formats[] = {HALF, VK_FORMAT_R32G32B32A32_SFLOAT, BYTE,
                                   VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_A2B10G10R10_UNORM_PACK32};
enum { EXP_ID = 5 + COUNT(formats), RCAS_ID = EXP_ID + 1 };
_Static_assert(COUNT(kernels) == RCAS_ID + COUNT(formats), "POST/RCAS format table");
_Static_assert(COUNT(packs) == PC5_FSR4_PRESETS, "model table");

typedef struct Constants {
    float inv_size[2], scale[2], inv_scale[2], jitter[2], mv_scale[2], tex_size[2], max_render[2], cancel[2];
    uint32_t width, height, reset, width_lr, height_lr;
    float pre, prev_pre;
    uint32_t rcas_flags;
    float sharpness;
    uint32_t grade, tag, exp_mode, prep;
    float reactive_scale;
    uint32_t fsr_flags, optimized;
} Constants;
_Static_assert(sizeof(Constants) == 128 && offsetof(Constants, width) == 64 &&
               offsetof(Constants, fsr_flags) == 120, "Prism5 std140");
typedef struct Buffer { VkBuffer buffer; VkDeviceMemory memory; VkDeviceSize bytes; } Buffer;
typedef struct Surface { VkImage image; VkDeviceMemory memory; VkImageView view; } Surface;
typedef struct Slot { uint64_t serial; VkImageView views[INPUTS]; } Slot;
typedef struct Network {
    Buffer weights;
    OptiFsr4i8DispatchItem plan[PASSES];
    int loaded;
} Network;

struct Pc5Fsr4 {
    PFN_vkCmdPushDescriptorSetKHR CmdPushDescriptorSetKHR;
    Pc5Fsr4Create cfg;
    VkDevice dev;
#define DECL(f) PFN_vk##f f;
    DEVICE_FUNCTIONS(DECL)
#undef DECL
    PFN_vkGetPhysicalDeviceFormatProperties format;
    VkPhysicalDeviceMemoryProperties mem;
    OptiFsr4i8ArenaLayout arena;
    VkSampler sampler;
    VkDescriptorSetLayout set[LAYOUTS];
    VkPipelineLayout layout[LAYOUTS];
    VkPipeline pipeline[COUNT(kernels)];
    Surface hist, rec, reproj, exposure;
    Buffer scratch, constants;
    Network model[PC5_FSR4_PRESETS];
    Slot slots[PC5_FSR4_MAX_IN_FLIGHT];
    Constants previous;
    uint64_t serial, bytes;
    unsigned last_preset;
    VkFormat accepted[INPUTS];
    int previous_auto;
};

static int available(Pc5Fsr4 *c, VkFormat format, VkFormatFeatureFlags bits)
{
    VkFormatProperties props;
    c->format(c->cfg.physical, format, &props);
    return (props.optimalTilingFeatures & bits) == bits;
}

static VkResult allocate(Pc5Fsr4 *c, VkMemoryRequirements req, int visible, VkDeviceMemory *out)
{
    VkMemoryPropertyFlags flags = visible ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    for (uint32_t i = 0; i < c->mem.memoryTypeCount; ++i) {
        if (!(req.memoryTypeBits & (1u << i)) || (c->mem.memoryTypes[i].propertyFlags & flags) != flags)
            continue;
        VkMemoryAllocateInfo info = {.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                     .allocationSize=req.size, .memoryTypeIndex=i};
        VkDeviceMemory memory;
        VkResult rc = c->AllocateMemory(c->dev, &info, NULL, &memory);
        if (rc == VK_ERROR_OUT_OF_DEVICE_MEMORY) continue;
        if (rc != VK_SUCCESS) return rc;
        *out = memory;
        c->bytes += req.size;
        return VK_SUCCESS;
    }
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

static void free_buffer(Pc5Fsr4 *c, Buffer *b)
{
    if (b->buffer) c->DestroyBuffer(c->dev, b->buffer, NULL);
    if (b->memory) c->FreeMemory(c->dev, b->memory, NULL);
    *b = (Buffer){0};
}

static VkResult make_buffer(Pc5Fsr4 *c, Buffer *b, VkDeviceSize bytes, VkBufferUsageFlags usage, const void *data)
{
    VkBufferCreateInfo info = {.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size=bytes, .usage=usage};
    VkMemoryRequirements req;
    VkBuffer handle;
    TRY(c->CreateBuffer(c->dev, &info, NULL, &handle));
    b->buffer = handle;
    b->bytes = bytes;
    c->GetBufferMemoryRequirements(c->dev, handle, &req);
    TRY(allocate(c, req, data != NULL, &b->memory));
    TRY(c->BindBufferMemory(c->dev, handle, b->memory, 0));
    if (data) {
        void *mapped;
        TRY(c->MapMemory(c->dev, b->memory, 0, bytes, 0, &mapped));
        memcpy(mapped, data, (size_t)bytes);
        c->UnmapMemory(c->dev, b->memory);
    }
    return VK_SUCCESS;
}

static VkResult make_view(Pc5Fsr4 *c, VkImage image, VkFormat fmt, VkImageAspectFlags aspect, VkImageView *out)
{
    VkImageViewCreateInfo info = {.sType=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image=image,
                                  .viewType=VK_IMAGE_VIEW_TYPE_2D, .format=fmt,
                                  .subresourceRange={aspect,0,1,0,1}};
    VkImageView view;
    TRY(c->CreateImageView(c->dev, &info, NULL, &view));
    *out = view;
    return VK_SUCCESS;
}

static VkResult surface(Pc5Fsr4 *c, Surface *s, VkFormat fmt)
{
    VkImageCreateInfo info = {.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .format=fmt,
        .imageType=VK_IMAGE_TYPE_2D, .extent={s == &c->exposure ? 4 : c->cfg.width,
                                            s == &c->exposure ? 1 : c->cfg.height,1}, .mipLevels=1,
        .arrayLayers=1, .samples=VK_SAMPLE_COUNT_1_BIT, .tiling=VK_IMAGE_TILING_OPTIMAL,
        .usage=VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    VkMemoryRequirements req;
    VkImage img;
    TRY(c->CreateImage(c->dev, &info, NULL, &img));
    s->image = img;
    c->GetImageMemoryRequirements(c->dev, img, &req);
    TRY(allocate(c, req, 0, &s->memory));
    TRY(c->BindImageMemory(c->dev, img, s->memory, 0));
    return make_view(c, img, fmt, VK_IMAGE_ASPECT_COLOR_BIT, &s->view);
}

static VkResult make_layout(Pc5Fsr4 *c, unsigned group)
{
    VkDescriptorSetLayoutBinding b[10];
    for (unsigned i = 0; i < counts[group]; ++i)
        b[i] = (VkDescriptorSetLayoutBinding){i,bindings[group][i],1,VK_SHADER_STAGE_COMPUTE_BIT,NULL};
    VkDescriptorSetLayoutCreateInfo ds = {.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .flags=VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount=counts[group], .pBindings=b};
    VkDescriptorSetLayout set;
    TRY(c->CreateDescriptorSetLayout(c->dev, &ds, NULL, &set));
    c->set[group] = set;
    VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(OptiFsr4i8Push)};
    VkPipelineLayoutCreateInfo pl = {.sType=VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount=1, .pSetLayouts=&set, .pushConstantRangeCount=1, .pPushConstantRanges=&range};
    VkPipelineLayout layout;
    TRY(c->CreatePipelineLayout(c->dev, &pl, NULL, &layout));
    c->layout[group] = layout;
    return VK_SUCCESS;
}

static VkResult make_pipeline(Pc5Fsr4 *c, unsigned id)
{
    if (c->pipeline[id]) return VK_SUCCESS;
    VkShaderModuleCreateInfo sm = {.sType=VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .codeSize=kernels[id].bytes, .pCode=kernels[id].data};
    VkShaderModule module;
    TRY(c->CreateShaderModule(c->dev, &sm, NULL, &module));
    VkComputePipelineCreateInfo pi = {.sType=VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage={.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage=VK_SHADER_STAGE_COMPUTE_BIT, .module=module, .pName="main"},
        .layout=c->layout[id == 0 ? PRE : id < 5 ? CORE : id < EXP_ID ? POST :
                          id == EXP_ID ? EXPOSURE : SHARPEN]};
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkResult rc = c->CreateComputePipelines(c->dev, VK_NULL_HANDLE, 1, &pi, NULL, &pipeline);
    c->DestroyShaderModule(c->dev, module, NULL);
    if (rc == VK_SUCCESS) c->pipeline[id] = pipeline;
    else if (pipeline) c->DestroyPipeline(c->dev, pipeline, NULL);
    return rc;
}

static VkResult load_network(Pc5Fsr4 *c, unsigned preset)
{
    Network *n = c->model + preset;
    if (n->loaded) return VK_SUCCESS;
    OptiFsr4i8Model model;
    int rc = opti_fsr4i8_load_from_buffer((const uint8_t *)packs[preset], OPTI_FSR4I8_PACK_TOTAL_BYTES,
                                         &model, NULL, 0);
    if (rc) return rc == -3 ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_ERROR_INITIALIZATION_FAILED;
    VkResult result = VK_ERROR_INITIALIZATION_FAILED;
    if (model.preset_id == preset && !model.is_synth &&
        opti_fsr4i8_build_plan(&model, &c->arena, n->plan) == PASSES) {
        uint64_t original = c->bytes;
        result = make_buffer(c, &n->weights, model.ssbo_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, model.ssbo_blob);
        if (result == VK_SUCCESS) n->loaded = 1;
        else { free_buffer(c, &n->weights); c->bytes = original; }
    }
    opti_fsr4i8_model_free(&model);
    return result;
}

static VkResult initialize(Pc5Fsr4 *c)
{
    const Pc5Fsr4Create *p = &c->cfg;
#define LOAD(f) c->f=(PFN_vk##f)p->gdpa(p->device,"vk" #f); if (!c->f) return VK_ERROR_EXTENSION_NOT_PRESENT;
    DEVICE_FUNCTIONS(LOAD)
#undef LOAD
#define INSTANCE(f) (PFN_vk##f)p->gipa(p->instance,"vk" #f)
    PFN_vkGetPhysicalDeviceProperties2 properties = INSTANCE(GetPhysicalDeviceProperties2);
    PFN_vkGetPhysicalDeviceFeatures2 features = INSTANCE(GetPhysicalDeviceFeatures2);
    PFN_vkGetPhysicalDeviceMemoryProperties memory = INSTANCE(GetPhysicalDeviceMemoryProperties);
    c->format = INSTANCE(GetPhysicalDeviceFormatProperties);
#undef INSTANCE
    if (!properties || !features || !memory || !c->format) return VK_ERROR_INITIALIZATION_FAILED;
    VkPhysicalDevicePushDescriptorPropertiesKHR push = {
        .sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2 props = {.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext=&push};
    VkPhysicalDeviceShaderFloat16Int8Features fp = {.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES};
    VkPhysicalDeviceFeatures2 feat = {.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext=&fp};
    properties(p->physical, &props);
    features(p->physical, &feat);
    /* The core entry is ABI-identical. Resolve only the route explicitly
     * enabled by the owner. Older host SDKs need no Vulkan 1.4 typedefs. */
    if (p->core_push && props.properties.apiVersion < VK_MAKE_API_VERSION(0,1,4,0))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    c->CmdPushDescriptorSetKHR = (PFN_vkCmdPushDescriptorSetKHR)p->gdpa(p->device,
            p->core_push ? "vkCmdPushDescriptorSet" : "vkCmdPushDescriptorSetKHR");
    if (!c->CmdPushDescriptorSetKHR) return VK_ERROR_EXTENSION_NOT_PRESENT;
    const VkPhysicalDeviceLimits *limits = &props.properties.limits;
    if (!fp.shaderFloat16 || push.maxPushDescriptors < 10 || props.properties.apiVersion < VK_API_VERSION_1_1 ||
        limits->maxPushConstantsSize < sizeof(OptiFsr4i8Push) || limits->maxStorageBufferRange < c->arena.scratch_bytes ||
        limits->maxImageDimension2D < p->width || limits->maxImageDimension2D < p->height)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    c->cfg.extended_formats = p->extended_formats && feat.features.shaderStorageImageExtendedFormats;
    VkFormatFeatureFlags needs = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                  VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if (!available(c, HALF, needs) || !available(c, BYTE, needs)) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    memory(p->physical, &c->mem);
    for (unsigned i = 0; i < LAYOUTS; ++i) TRY(make_layout(c,i));
    TRY(make_buffer(c, &c->scratch, c->arena.scratch_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, NULL));
    TRY(make_buffer(c, &c->constants, sizeof(Constants),
                    VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                    VK_BUFFER_USAGE_TRANSFER_DST_BIT, NULL));
    TRY(surface(c, &c->hist, HALF));
    TRY(surface(c, &c->rec, BYTE));
    TRY(surface(c, &c->reproj, HALF));
    VkSamplerCreateInfo si = {.sType=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter=VK_FILTER_LINEAR,
        .minFilter=VK_FILTER_LINEAR, .addressModeU=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    VkSampler sampler;
    TRY(c->CreateSampler(c->dev, &si, NULL, &sampler));
    c->sampler = sampler;
    for (unsigned i = 0; i < 6; ++i) TRY(make_pipeline(c,i));
    return p->preset == PC5_FSR4_AUTO ? VK_SUCCESS : load_network(c, p->preset);
}

VkResult pc5_fsr4_create(const Pc5Fsr4Create *info, Pc5Fsr4 **out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = NULL;
    if (!info || !info->gdpa || !info->gipa || !info->physical || !info->device ||
        (info->preset >= PC5_FSR4_PRESETS && info->preset != PC5_FSR4_AUTO))
        return VK_ERROR_INITIALIZATION_FAILED;
    Pc5Fsr4 *c = calloc(1, sizeof(*c));
    if (!c) return VK_ERROR_OUT_OF_HOST_MEMORY;
    c->cfg = *info;
    c->dev = info->device;
    VkResult result = opti_fsr4i8_compute_arena(info->width, info->height, &c->arena) ?
                      VK_ERROR_INITIALIZATION_FAILED : initialize(c);
    if (result != VK_SUCCESS) { pc5_fsr4_destroy(c); return result; }
    *out = c;
    return VK_SUCCESS;
}

static void release_views(Pc5Fsr4 *c, Slot *s)
{
    for (unsigned i = 0; i < INPUTS; ++i)
        if (s->views[i]) c->DestroyImageView(c->dev, s->views[i], NULL);
    *s = (Slot){0};
}

void pc5_fsr4_retire(Pc5Fsr4 *c, uint64_t completed)
{
    if (!c || completed > c->serial) return;
    for (unsigned i = 0; i < COUNT(c->slots); ++i)
        if (c->slots[i].serial && c->slots[i].serial <= completed) release_views(c, c->slots + i);
}

void pc5_fsr4_destroy(Pc5Fsr4 *c)
{
    if (!c) return;
    pc5_fsr4_retire(c, c->serial);
    for (unsigned i = 0; i < COUNT(c->pipeline); ++i)
        if (c->pipeline[i]) c->DestroyPipeline(c->dev, c->pipeline[i], NULL);
    for (unsigned i = 0; i < LAYOUTS; ++i) {
        if (c->layout[i]) c->DestroyPipelineLayout(c->dev, c->layout[i], NULL);
        if (c->set[i]) c->DestroyDescriptorSetLayout(c->dev, c->set[i], NULL);
    }
    if (c->sampler) c->DestroySampler(c->dev, c->sampler, NULL);
    Surface *images[] = {&c->hist, &c->rec, &c->reproj, &c->exposure};
    for (unsigned i = 0; i < COUNT(images); ++i) {
        Surface *s = images[i];
        if (s->view) c->DestroyImageView(c->dev, s->view, NULL);
        if (s->image) c->DestroyImage(c->dev, s->image, NULL);
        if (s->memory) c->FreeMemory(c->dev, s->memory, NULL);
    }
    for (unsigned i = 0; i < PC5_FSR4_PRESETS; ++i) free_buffer(c, &c->model[i].weights);
    free_buffer(c, &c->scratch);
    free_buffer(c, &c->constants);
    free(c);
}

uint64_t pc5_fsr4_allocated_bytes(const Pc5Fsr4 *c) { return c ? c->bytes : 0; }
unsigned pc5_fsr4_recorded_model(const Pc5Fsr4 *c)
{
    return c && c->serial ? c->last_preset : PC5_FSR4_AUTO;
}

static VkImageAspectFlags aspects(VkFormat fmt)
{
    switch (fmt) {
    case VK_FORMAT_D16_UNORM: case VK_FORMAT_X8_D24_UNORM_PACK32: case VK_FORMAT_D32_SFLOAT:
        return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_FORMAT_D16_UNORM_S8_UINT: case VK_FORMAT_D24_UNORM_S8_UINT: case VK_FORMAT_D32_SFLOAT_S8_UINT:
        return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    default: return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}

static VkImageMemoryBarrier transition(VkImage image, VkImageAspectFlags aspect, VkImageLayout old_layout,
                                      VkImageLayout new_layout, VkAccessFlags src, VkAccessFlags dst)
{
    return (VkImageMemoryBarrier){.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask=old_layout == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : src, .dstAccessMask=dst,
        .oldLayout=old_layout, .newLayout=new_layout,
        .srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,
        .image=image, .subresourceRange={aspect,0,1,0,1}};
}

static void descriptors(Pc5Fsr4 *c, VkCommandBuffer cmd, const Network *net,
                        const VkImageView views[INPUTS], unsigned group)
{
    VkDescriptorBufferInfo buffers[3] = {
        {net->weights.buffer,0,net->weights.bytes}, {c->scratch.buffer,0,c->scratch.bytes},
        {c->constants.buffer,0,sizeof(Constants)}
    };
    const VkImageView pre[] = {views[0],views[1],views[2],c->hist.view,c->rec.view,views[3],0,c->reproj.view};
    const VkImageView post[] = {views[0],c->reproj.view,views[3],0,views[4],c->hist.view,c->rec.view};
    const VkImageView exp[] = {views[0],c->exposure.view};
    const VkImageView rcas[] = {c->hist.view,views[3],views[4]};
    const VkImageView *images_for_pass[] = {pre,NULL,post,exp,rcas};
    VkWriteDescriptorSet writes[10];
    VkDescriptorImageInfo images[10];
    unsigned buf = group == EXPOSURE ? 2 : 0;
    for (unsigned i = 0; i < counts[group]; ++i) {
        VkDescriptorType type = bindings[group][i];
        writes[i] = (VkWriteDescriptorSet){.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding=i,
                                           .descriptorCount=1, .descriptorType=type};
        if (type == STORAGE || type == UNIFORM)
            writes[i].pBufferInfo = buffers + (type == UNIFORM ? 2 : buf++);
        else {
            images[i] = (VkDescriptorImageInfo){type == LINEAR ? c->sampler : VK_NULL_HANDLE,
                                                images_for_pass[group][i], GENERAL};
            writes[i].pImageInfo = images + i;
        }
    }
    c->CmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c->layout[group], 0, counts[group], writes);
}

static unsigned select_model(const Pc5Fsr4 *c, const Pc5Fsr4Frame *f)
{
    return pc5_fsr4_select_model(c->cfg.preset, c->cfg.width, c->cfg.height,
                                 f->render_width, f->render_height);
}

static Constants parameters(const Pc5Fsr4 *c, const Pc5Fsr4Frame *f, unsigned preset)
{
    const uint32_t w = c->cfg.width, h = c->cfg.height, rw = f->render_width, rh = f->render_height;
    const float mw = (float)(f->display_motion ? w : rw), mh = (float)(f->display_motion ? h : rh);
    const int reset = !c->serial || f->reset || c->last_preset != preset ||
                      !!f->auto_exposure != c->previous_auto;
    const int exposure = f->auto_exposure || f->exposure.image;
    float pre = f->pre_exposure > 0 ? f->pre_exposure : 1.0f;
    Constants u = {.inv_size={1.0f/w,1.0f/h}, .scale={(float)w/rw,(float)h/rh},
        .inv_scale={(float)rw/w,(float)rh/h}, .jitter={f->jitter_x,f->jitter_y},
        .mv_scale={f->mv_scale_x/mw,f->mv_scale_y/mh}, .tex_size={(float)w,(float)h},
        .max_render={(float)f->color.width,(float)f->color.height}, .width=w,.height=h,
        .reset=(uint32_t)reset,.width_lr=rw,.height_lr=rh,.pre=exposure ? pre : 1.0f/pre,
        .prev_pre=reset ? pre : c->previous.pre, .rcas_flags=(f->inverted_depth ? 4u : 0u) |
                (f->sharpness > 0.0f ? 1u : 0u), .sharpness=f->sharpness, .tag=1,
        .fsr_flags=(f->display_motion ? 1u : 0u) | (exposure ? 2u : 0u), .optimized=1};
    if (f->jittered_motion && !reset) {
        u.cancel[0] = (c->previous.jitter[0] - f->jitter_x) / mw;
        u.cancel[1] = (c->previous.jitter[1] - f->jitter_y) / mh;
    }
    return u;
}

VkResult pc5_fsr4_record(Pc5Fsr4 *c, const Pc5Fsr4Frame *f, uint64_t *serial)
{
    if (serial) *serial = 0;
    if (!c || !f || !f->cmd || !serial || !f->render_width || !f->render_height ||
        f->render_width > c->cfg.width || f->render_height > c->cfg.height ||
        !isfinite(f->jitter_x) || !isfinite(f->jitter_y) || !isfinite(f->mv_scale_x) ||
        !isfinite(f->mv_scale_y) || !isfinite(f->pre_exposure) || f->pre_exposure < 0 ||
        (f->pre_exposure > 0 && f->pre_exposure < 1e-6f) ||
        !isfinite(f->sharpness) || f->sharpness < 0 || f->sharpness > 1 ||
        fabsf(f->jitter_x) > 2 || fabsf(f->jitter_y) > 2 || c->serial == UINT64_MAX)
        return VK_ERROR_INITIALIZATION_FAILED;
    unsigned fmt;
    for (fmt = 0; fmt < COUNT(formats); ++fmt) if (formats[fmt] == f->output.format) break;
    if (fmt == COUNT(formats) || (fmt >= 3 && !c->cfg.extended_formats)) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    const Pc5Fsr4Image *ext[] = {&f->color, &f->depth, &f->motion, &f->exposure, &f->output};
    int own = 0;
    for (unsigned i = 0; i < INPUTS; ++i) {
        const Pc5Fsr4Image *e = ext[i];
        if (i == 3 && (!e->image || f->auto_exposure)) continue;
        int display = i == 4 || (i == 2 && f->display_motion);
        if (!e->image || !e->format || (i != 4 && !e->layout) ||
            e->width < (i == 3 ? 1 : display ? c->cfg.width : f->render_width) ||
            e->height < (i == 3 ? 1 : display ? c->cfg.height : f->render_height) ||
            (i != 1 && aspects(e->format) != VK_IMAGE_ASPECT_COLOR_BIT) ||
            e->layout == VK_IMAGE_LAYOUT_PREINITIALIZED || e->final_layout == VK_IMAGE_LAYOUT_PREINITIALIZED)
            return VK_ERROR_INITIALIZATION_FAILED;
        for (unsigned j = 0; j < i; ++j)
            if (!(j == 3 && f->auto_exposure) && e->image == ext[j]->image) return VK_ERROR_INITIALIZATION_FAILED;
        if (c->accepted[i] != e->format) {
            VkFormatFeatureFlags need = i == 4 ? VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT : VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
            if (!available(c, e->format, need)) return VK_ERROR_FORMAT_NOT_SUPPORTED;
            c->accepted[i] = e->format;
        }
        own |= !e->view;
    }
    Slot *slot = NULL;
    if (own) {
        for (unsigned i = 0; i < COUNT(c->slots); ++i)
            if (!c->slots[i].serial) { slot = &c->slots[i]; break; }
        if (!slot) return VK_NOT_READY;
    }
    unsigned preset = select_model(c, f);
    TRY(load_network(c, preset));
    TRY(make_pipeline(c, 5 + fmt));
    if (f->sharpness > 0.0f) TRY(make_pipeline(c, RCAS_ID + fmt));
    if (f->auto_exposure) {
        TRY(make_pipeline(c, EXP_ID));
        if (!c->exposure.image) {
            if (!available(c, VK_FORMAT_R32_SFLOAT,
                           VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
                return VK_ERROR_FORMAT_NOT_SUPPORTED;
            uint64_t original = c->bytes;
            VkResult rc = surface(c, &c->exposure, VK_FORMAT_R32_SFLOAT);
            if (rc != VK_SUCCESS) {
                if (c->exposure.image) c->DestroyImage(c->dev, c->exposure.image, NULL);
                if (c->exposure.memory) c->FreeMemory(c->dev, c->exposure.memory, NULL);
                c->exposure = (Surface){0};
                c->bytes = original;
                return rc;
            }
        }
    }
    VkImageView views[INPUTS];
    VkImageMemoryBarrier in[INPUTS + 4], out[INPUTS];
    unsigned count = 0;
    for (unsigned i = 0; i < INPUTS; ++i) {
        const Pc5Fsr4Image *e = ext[i];
        /* Auto-exposure disabled: occupy its descriptor with a valid
         * sampled color view. Neither shader fetches it in that mode. */
        if (i == 3 && f->auto_exposure) { views[i] = c->exposure.view; continue; }
        if (i == 3 && !e->image) { views[i] = views[0]; continue; }
        VkImageAspectFlags aspect = aspects(e->format);
        views[i] = e->view;
        if (!views[i]) {
            VkResult rc = make_view(c, e->image, e->format, aspect & ~VK_IMAGE_ASPECT_STENCIL_BIT, &slot->views[i]);
            if (rc != VK_SUCCESS) { release_views(c,slot); return rc; }
            views[i] = slot->views[i];
        }
        VkImageLayout final = e->final_layout ? e->final_layout : e->layout ? e->layout : GENERAL;
        VkAccessFlags access = i == 4 ? W : R;
        in[count] = transition(e->image, aspect, e->layout, GENERAL, RW, access);
        out[count] = transition(e->image, aspect, GENERAL, final, access, RW);
        ++count;
    }
    /* All fallible work is complete. One ordered queue owns the context.
     * PRE consumes the preceding POST before the current POST overwrites
     * history and recurrent features. This avoids a second image pair. */
    Constants values = parameters(c, f, preset);
    VkCommandBuffer cmd = f->cmd;
    VkImageLayout previous = c->serial ? GENERAL : VK_IMAGE_LAYOUT_UNDEFINED;
    in[count] = transition(c->hist.image, VK_IMAGE_ASPECT_COLOR_BIT, previous, GENERAL, W, R | W);
    in[count+1] = transition(c->rec.image, VK_IMAGE_ASPECT_COLOR_BIT, previous, GENERAL, W, R | W);
    in[count+2] = transition(c->reproj.image, VK_IMAGE_ASPECT_COLOR_BIT, previous, GENERAL, R, W);
    if (f->auto_exposure)
        in[count+3] = transition(c->exposure.image, VK_IMAGE_ASPECT_COLOR_BIT,
                                 c->previous_auto ? GENERAL : VK_IMAGE_LAYOUT_UNDEFINED, GENERAL, R | W, R | W);
    VkMemoryBarrier before = {.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask=R | W | VK_ACCESS_UNIFORM_READ_BIT, .dstAccessMask=R | W | VK_ACCESS_TRANSFER_WRITE_BIT};
    c->CmdPipelineBarrier(cmd, ALL, CS | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before, 0, NULL,
                          count + 3 + !!f->auto_exposure, in);
    c->CmdUpdateBuffer(cmd, c->constants.buffer, 0, sizeof(values), &values);
    VkMemoryBarrier upload = {.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask=VK_ACCESS_UNIFORM_READ_BIT | R};
    c->CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, CS, 0, 1, &upload, 0, NULL, 0, NULL);
    VkMemoryBarrier compute = {.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask=W, .dstAccessMask=R | W};
    const Network *net = &c->model[preset];
    if (f->auto_exposure) {
        c->CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c->pipeline[EXP_ID]);
        descriptors(c,cmd,net,views,EXPOSURE);
        c->CmdDispatch(cmd,1,1,1);
        c->CmdPipelineBarrier(cmd, CS, CS, 0, 1, &compute, 0, NULL, 0, NULL);
    }
    unsigned last = UINT32_MAX;
    for (unsigned i = 0; i < PASSES; ++i) {
        const OptiFsr4i8DispatchItem *it = &net->plan[i];
        unsigned group = !i ? PRE : i + 1 == PASSES ? POST : CORE;
        unsigned id = it->shader_id + (group == POST ? fmt : 0);
        if (i) c->CmdPipelineBarrier(cmd, CS, CS, 0, 1, &compute, 0, NULL, 0, NULL);
        if (id != last) c->CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c->pipeline[id]);
        last = id;
        if (i <= 1 || group == POST) descriptors(c, cmd, net, views, group);
        if (group == POST && f->sharpness > 0.0f) {
            OptiFsr4i8Push pc = it->pc;
            pc.flags |= OPTI_FSR4I8_PC_FLAG_RCAS_PIPE;
            c->CmdPushConstants(cmd, c->layout[group], VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        } else c->CmdPushConstants(cmd, c->layout[group], VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(it->pc), &it->pc);
        c->CmdDispatch(cmd, it->gx, it->gy, it->gz);
    }
    if (f->sharpness > 0.0f) {
        c->CmdPipelineBarrier(cmd, CS, CS, 0, 1, &compute, 0, NULL, 0, NULL);
        c->CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c->pipeline[RCAS_ID+fmt]);
        descriptors(c,cmd,net,views,SHARPEN);
        c->CmdDispatch(cmd,(c->cfg.width+7)/8,(c->cfg.height+7)/8,1);
    }
    c->CmdPipelineBarrier(cmd, CS, ALL, 0, 0, NULL, 0, NULL, count, out);
    c->previous = values;
    c->last_preset = preset;
    c->previous_auto = !!f->auto_exposure;
    *serial = ++c->serial;
    if (slot) slot->serial = c->serial;
    return VK_SUCCESS;
}
