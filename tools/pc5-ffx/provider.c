/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Optional upscaling path for the application's original AMD FFX API.
 * The application keeps its original FFX context for its entire lifetime.
 * Unsupported requests are forwarded byte-for-byte to that provider. */
#ifdef _WIN32
#include <vkd3d_win32.h>
#endif
#include "provider.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef PC5_TELEMETRY
#define PC5_TELEMETRY 1
#endif

enum { MAX_FRAMES = PC5_FSR4_MAX_IN_FLIGHT, UNSUPPORTED = -1 };
struct FrameEnd { VkEvent event; uint64_t serial; };
struct Context {
    struct Context *next;
    void *owner;
    Pc5Fsr4Create create;
    Pc5Fsr4 *engine;
    uint32_t flags, max_width, max_height;
    unsigned busy, original_only, first, used, recorded, attempted;
    unsigned reported_models, current_model, transitions;
    uint64_t accounted;
    struct FrameEnd frames[MAX_FRAMES];
    PFN_vkCreateEvent create_event;
    PFN_vkDestroyEvent destroy_event;
    PFN_vkGetEventStatus event_status;
    PFN_vkResetEvent reset_event;
    PFN_vkCmdSetEvent set_event;
#ifdef _WIN32
    ID3D12DXVKInteropDevice1 *interop;
#endif
};
static Pc5FfxApi original;
static void *binding;
static struct Context *contexts;
static Pc5FfxStats totals;
/* Single process-wide report per outcome. No file handles or pointers
 * are emitted. Unrelated FFX effects do not consume the sample. */
enum { NOTICE_CONFIG, NOTICE_CONFIG_OTHER, NOTICE_REJECT, NOTICE_UNUSED, NOTICE_FALLBACK,
       NOTICE_FIRST, NOTICE_NO_CONTEXT, NOTICE_OWNER, NOTICE_IMAGE, NOTICE_FEATURES,
       NOTICE_MISSING, NOTICE_CHAIN, NOTICE_COUNT };
static unsigned notices[NOTICE_COUNT];

#ifdef _WIN32
static SRWLOCK mutex = SRWLOCK_INIT;
static void lock_table(void) { AcquireSRWLockExclusive(&mutex); }
static void unlock_table(void) { ReleaseSRWLockExclusive(&mutex); }
static void note(const char *s)
{
    if (!PC5_TELEMETRY) return;
    DWORD n;
    HANDLE file = GetStdHandle(STD_ERROR_HANDLE);
    if (file && file != INVALID_HANDLE_VALUE) WriteFile(file, s, (DWORD)strlen(s), &n, NULL);
}
#else
#include <pthread.h>
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static void lock_table(void) { pthread_mutex_lock(&mutex); }
static void unlock_table(void) { pthread_mutex_unlock(&mutex); }
static void note(const char *s) { fputs(s,stderr); }
/* Test harness supplies its own live VkInstance, enabled device and mask. */
extern unsigned pc5_test_features(VkDevice, VkPhysicalDevice, VkInstance *);
#endif

static void report_once(unsigned event, const char *reason, uint64_t detail, uint64_t value)
{
    if (!PC5_TELEMETRY || __atomic_load_n(&notices[event],__ATOMIC_RELAXED) ||
        __atomic_exchange_n(&notices[event],1,__ATOMIC_RELAXED)) return;
    char buf[160];
    snprintf(buf,sizeof(buf),"PC5 FFX FSR4 event=%s detail=%llu value=%llu\n",reason,
             (unsigned long long)detail,(unsigned long long)value);
    note(buf);
}

/* Bind once, after Wine has resolved the complete set of original PE
 * exports. Wine keeps both modules loaded. No calls while holding the
 * table lock, including allocation, Vulkan and original FFX callbacks. */
uint32_t pc5FfxBind(void *module, const void *const table[5])
{
    if (!module || !table) return PC5_FFX_NO_PROVIDER;
    Pc5FfxApi candidate;
    memcpy(&candidate, table, sizeof(candidate));
    if (!candidate.create || !candidate.destroy || !candidate.dispatch || !candidate.query ||
        !candidate.configure || candidate.create == ffxCreateContext || candidate.destroy == ffxDestroyContext ||
        candidate.dispatch == ffxDispatch || candidate.query == ffxQuery || candidate.configure == ffxConfigure)
        return PC5_FFX_NO_PROVIDER;
    lock_table();
    if (!binding) {
        original = candidate;
        binding = module;
    }
    int same = binding == module && !memcmp(&candidate, &original, sizeof(original));
    unlock_table();
    return same ? 0 : PC5_FFX_NO_PROVIDER;
}

uint32_t pc5FfxStats(Pc5FfxStats *out, uint32_t bytes)
{
    if (!out || bytes != sizeof(*out)) return 6;
    lock_table();
    *out = totals;
    unlock_table();
    return 0;
}

static void add(uint64_t *counter, uint64_t amount)
{
    if (!PC5_TELEMETRY) return;
    lock_table();
    *counter += amount;
    unlock_table();
}

#ifdef _WIN32
static PFN_vkVoidFunction VKAPI_CALL wine_instance(VkInstance instance, const char *name)
{
    (void)instance;
    HMODULE module = GetModuleHandleW(L"winevulkan.dll");
    return module ? (PFN_vkVoidFunction)(void *)GetProcAddress(module,name) : NULL;
}
#endif

static int backend(struct Context *c, const Pc5Upscale *desc)
{
    /* Unknown creation extensions, explicit version overrides and
     * custom resource allocators belong exclusively to the owner. */
    if ((desc->flags & ~0x7fu) || !desc->render.w || !desc->render.h ||
        !desc->display.w || !desc->display.h) return 0;
    const Pc5Header *backend = NULL;
    unsigned version = 0;
    for (const Pc5Header *p = desc->header.next; p; p = p->next) {
        if (p->type == PC5_FFX_VERSION && !version) {
            struct Version { Pc5Header header; uint32_t version; };
            uint32_t major = ((const struct Version *)p)->version >> 22;
            if (major != 3 && major != 4) {
                report_once(NOTICE_CHAIN,"version_rejected",p->type,major);
                return 0;
            }
            version = 1;
        } else if (!backend && (p->type == PC5_FFX_VK || p->type == PC5_FFX_VK_OLD ||
                                p->type == PC5_FFX_DX12)) backend = p;
        else {
            report_once(NOTICE_CHAIN,"extension_rejected",p->type,desc->flags);
            return 0;
        }
    }
    if (!backend) return 0;
    c->flags = desc->flags;
    c->max_width = desc->render.w;
    c->max_height = desc->render.h;
    Pc5Fsr4Create *cfg = &c->create;
    cfg->width = desc->display.w;
    cfg->height = desc->display.h;
    cfg->preset = (desc->flags & 64u) ? PC5_FSR4_DRS : PC5_FSR4_AUTO;
    if (backend->type != PC5_FFX_DX12) {
        const Pc5BackendVk *b = (const Pc5BackendVk *)backend;
        cfg->device = b->device;
        cfg->physical = b->physical;
        cfg->gdpa = b->get_device;
    } else {
#ifdef _WIN32
        ID3D12Device *device = ((const Pc5BackendDx *)backend)->device;
        if (!device || FAILED(ID3D12Device_QueryInterface(device, &IID_ID3D12DXVKInteropDevice1,
                                                          (void **)&c->interop))) return 0;
        if (FAILED(ID3D12DXVKInteropDevice1_GetVulkanHandles(c->interop, &cfg->instance, &cfg->physical,
                                                            &cfg->device))) return 0;
#else
        return 0;
#endif
    }
    if (!cfg->device || !cfg->physical) return 0;
    unsigned enabled;
#ifdef _WIN32
    HMODULE wine = GetModuleHandleW(L"winevulkan.dll");
    if (!wine) return 0;
    typedef unsigned (WINAPI *Features)(VkDevice,VkPhysicalDevice);
    Features features = (Features)(void *)GetProcAddress(wine, "__wine_pc5_fsr4_features");
    if (!features) return 0;
    enabled = features(cfg->device, cfg->physical);
    /* Both backends must refer to this loader's PE-wrapped device.
     * FFX Vulkan supplies no instance. Use its core PE exports. */
    cfg->gipa = wine_instance;
    if (!cfg->gdpa)
        cfg->gdpa = (PFN_vkGetDeviceProcAddr)(void *)GetProcAddress(wine, "vkGetDeviceProcAddr");
#else
    enabled = pc5_test_features(cfg->device, cfg->physical, &cfg->instance);
    cfg->gipa = vkGetInstanceProcAddr;
#endif
    report_once(NOTICE_FEATURES,"features",enabled,backend->type);
    /* Wine records KHR, FP16, extended storage, core push and the
     * device-pair match. Keep existing KHR providers compatible. */
    if (!(enabled & 2) || !(enabled & (1|8)) || !cfg->gdpa) {
        report_once(NOTICE_MISSING,"features_missing",enabled,backend->type);
        return 0;
    }
    cfg->core_push = !(enabled & 1);
    if (!cfg->gdpa(cfg->device,cfg->core_push ? "vkCmdPushDescriptorSet" : "vkCmdPushDescriptorSetKHR")) {
        report_once(NOTICE_MISSING,"push_missing",enabled,backend->type);
        return 0;
    }
    cfg->extended_formats = !!(enabled & 4);
#define LOOKUP(field, name) c->field = (PFN_vk##name)cfg->gdpa(cfg->device, "vk" #name); if (!c->field) return 0
    LOOKUP(create_event, CreateEvent);
    LOOKUP(destroy_event, DestroyEvent);
    LOOKUP(event_status, GetEventStatus);
    LOOKUP(reset_event, ResetEvent);
    LOOKUP(set_event, CmdSetEvent);
#undef LOOKUP
    return 1;
}

static void release_engine(struct Context *c)
{
    if (!c->engine) return;
    pc5_fsr4_destroy(c->engine);
    c->engine = NULL;
    if (PC5_TELEMETRY) {
        lock_table();
        totals.gpu_bytes -= c->accounted;
        c->accounted = 0;
        unlock_table();
    }
}

static void release(struct Context *c)
{
    if (!c) return;
    /* As required for destroying the owner's FFX context, callers have
     * finished using the commands and all resources that refer to it. */
    for (unsigned i = 0; i < MAX_FRAMES; ++i)
        if (c->frames[i].event) c->destroy_event(c->create.device,c->frames[i].event,NULL);
    release_engine(c);
#ifdef _WIN32
    if (c->interop) ID3D12DXVKInteropDevice1_Release(c->interop);
#endif
    free(c);
}

uint32_t ffxCreateContext(void **ctx, Pc5Header *desc, const Pc5Alloc *allocator)
{
    if (!original.create) return PC5_FFX_NO_PROVIDER;
    uint32_t rc = original.create(ctx,desc,allocator);
    if (rc || !ctx || !*ctx || !desc || desc->type != PC5_FFX_CREATE) return rc;
    struct Context *c = calloc(1,sizeof(*c));
    if (!c) return rc;
    if (!backend(c,(const Pc5Upscale *)desc)) {
        add(&totals.device_rejections,1);
        report_once(NOTICE_REJECT,"device_rejected",((const Pc5Upscale *)desc)->flags,
                    desc->next ? desc->next->type : 0);
        release(c);
        return rc;
    }
    c->owner = *ctx;
    lock_table();
    c->next = contexts;
    contexts = c;
    if (PC5_TELEMETRY) ++totals.candidates;
    int first = totals.candidates == 1;
    unlock_table();
    if (first) note("PC5 FFX FSR4 compatible device, awaiting upscale inputs\n");
    return rc;
}

static struct Context *lookup(void *owner)
{
    for (struct Context *c = contexts; c; c = c->next)
        if (c->owner == owner) return c;
    return NULL;
}

uint32_t ffxDestroyContext(void **ctx, const Pc5Alloc *allocator)
{
    if (!original.destroy) return PC5_FFX_NO_PROVIDER;
    if (!ctx || !*ctx) return original.destroy(ctx,allocator);
    lock_table();
    struct Context *c = lookup(*ctx);
    if (c && c->busy) {
        unlock_table();
        return PC5_FFX_RUNTIME_ERROR;
    }
    if (c) c->busy = 1;
    unlock_table();
    uint32_t rc = original.destroy(ctx,allocator);
    if (!c) return rc;
    lock_table();
    if (!rc) {
        struct Context **slot = &contexts;
        while (*slot != c) slot = &(*slot)->next;
        *slot = c->next;
    } else c->busy = 0;
    unlock_table();
    if (!rc) {
        if (!c->attempted) report_once(NOTICE_UNUSED,"unused",c->flags,c->original_only);
        release(c);
    }
    return rc;
}

uint32_t ffxConfigure(void **ctx, const Pc5Header *desc)
{
    if (!original.configure) return PC5_FFX_NO_PROVIDER;
    uint32_t rc = original.configure(ctx,desc);
    if (!rc && ctx && *ctx) {
        /* FFX 4 v07 accepts these five legacy upscaler tuning keys
         * without modifying its graph. Apply them to the original
         * context as usual. Unknown extensions require the owner. */
        const uint64_t key = desc && desc->type == PC5_FFX_KEY && !desc->next ?
                             ((const Pc5UpscaleKey *)desc)->key : UINT64_MAX;
        const int compatible = key <= 4;
        lock_table();
        struct Context *c = lookup(*ctx);
        int known = c != NULL;
        if (known && !compatible) c->original_only = 1;
        unlock_table();
        if (known) report_once(compatible ? NOTICE_CONFIG : NOTICE_CONFIG_OTHER,
                               compatible ? "config_known" : "config_owner",
                               desc ? desc->type : 0,key);
    }
    return rc;
}

uint32_t ffxQuery(void **ctx, Pc5Header *desc)
{
    return original.query ? original.query(ctx,desc) : PC5_FFX_NO_PROVIDER;
}

/* AMD FfxApiSurfaceFormat tags. Vulkan supplies a raw image plus FFX
 * format and usage. Depth is distinct from a single-channel color image. */
static VkFormat vk_format(uint32_t tag, uint32_t usage)
{
    if (usage & 4) {
        if (tag == 28) return (usage & 32) ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_D32_SFLOAT;
        if (tag == 23) return (usage & 32) ? VK_FORMAT_D16_UNORM_S8_UINT : VK_FORMAT_D16_UNORM;
        if (tag == 8 && (usage & 32)) return VK_FORMAT_D24_UNORM_S8_UINT;
        return VK_FORMAT_UNDEFINED;
    }
    switch (tag) {
    case 3: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case 4: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case 6: return VK_FORMAT_R32G32_SFLOAT;
    case 10: return VK_FORMAT_R8G8B8A8_UNORM;
    case 11: return VK_FORMAT_R8G8B8A8_SNORM;
    case 12: return VK_FORMAT_R8G8B8A8_SRGB;
    case 14: return VK_FORMAT_B8G8R8A8_UNORM;
    case 15: return VK_FORMAT_B8G8R8A8_SRGB;
    case 16: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case 17: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case 18: return VK_FORMAT_R16G16_SFLOAT;
    case 21: return VK_FORMAT_R16_SFLOAT;
    case 23: return VK_FORMAT_R16_UNORM;
    case 25: return VK_FORMAT_R8_UNORM;
    case 26: return VK_FORMAT_R8G8_UNORM;
    case 28: return VK_FORMAT_R32_SFLOAT;
    default: return VK_FORMAT_UNDEFINED;
    }
}

#ifdef _WIN32
/* VKD3D supplies the actual image format, including the backing format
 * for a typeless D3D12 input. Restrict this path to floating-point
 * texture sampling without format reinterpretation. */
static bool sampleable(VkFormat fmt)
{
    switch (fmt) {
    case VK_FORMAT_D16_UNORM:
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_D16_UNORM_S8_UINT:
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
    case VK_FORMAT_X8_D24_UNORM_PACK32:
    case VK_FORMAT_R16G16_SNORM:
    case VK_FORMAT_R16G16_UNORM:
    case VK_FORMAT_R32G32B32A32_SFLOAT:
    case VK_FORMAT_R16G16B16A16_SFLOAT:
    case VK_FORMAT_R32G32_SFLOAT:
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
    case VK_FORMAT_R16G16_SFLOAT:
    case VK_FORMAT_R16_SFLOAT:
    case VK_FORMAT_R16_UNORM:
    case VK_FORMAT_R8_UNORM:
    case VK_FORMAT_R8G8_UNORM:
    case VK_FORMAT_R32_SFLOAT:
        return true;
    default:
        return false;
    }
}
#endif

static int physical_image(struct Context *c, const Pc5Resource *r, Pc5Fsr4Image *image, bool output)
{
    if (!r->handle || r->type != 2 || !r->w || !r->h || r->depth != 1 ||
        (r->usage & 16) || (r->flags & ~1u)) return 0;
    image->width = r->w;
    image->height = r->h;
    VkImageLayout layout;
    uint32_t d3d;
    switch (r->state) {
    case 1:   layout = VK_IMAGE_LAYOUT_GENERAL; d3d = 0; break;
    case 2:   layout = VK_IMAGE_LAYOUT_GENERAL; d3d = 8; break;
    case 4:   layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; d3d = 64; break;
    case 8:   layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; d3d = 128; break;
    case 12:  layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; d3d = 192; break;
    case 16:  layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; d3d = 2048; break;
    case 20:  layout = VK_IMAGE_LAYOUT_GENERAL; d3d = 2755; break;
    case 32:  layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; d3d = 1024; break;
    case 256: layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; d3d = 4; break;
    case 512: layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL; d3d = 16; break;
    default: return 0;
    }
#ifdef _WIN32
    if (c->interop) {
        ID3D12Resource *resource = (ID3D12Resource *)r->handle;
        D3D12_RESOURCE_DESC actual = ID3D12Resource_GetDesc(resource);
        if (actual.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || actual.SampleDesc.Count != 1 ||
            actual.DepthOrArraySize != 1 || actual.Width != r->w || actual.Height != r->h ||
            (output ? !(actual.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)
                    : !!(actual.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE))) return 0;
        UINT64 handle = 0, offset = 0;
        if (FAILED(ID3D12DXVKInteropDevice1_GetVulkanResourceInfo1(c->interop, resource, &handle,
                                                                   &offset, &image->format)) ||
            !handle || offset || image->format == VK_FORMAT_UNDEFINED) return 0;
        if (!output && !sampleable(image->format)) return 0;
        image->image = (VkImage)(uintptr_t)handle;
        ID3D12DXVKInteropDevice1_GetVulkanImageLayout(c->interop,resource,
                                                      (D3D12_RESOURCE_STATES)d3d,&image->layout);
        return image->layout != VK_IMAGE_LAYOUT_UNDEFINED;
    }
#else
    (void)c;
    (void)d3d;
#endif
    if (output && !(r->usage & 2)) return 0;
    image->layout = layout;
    image->format = vk_format(r->format,r->usage);
    image->image = (VkImage)(uintptr_t)r->handle;
    return image->format != VK_FORMAT_UNDEFINED;
}

static int make_frame(struct Context *c, const Pc5Dispatch *d, Pc5Fsr4Frame *f)
{
    /* FSR4 v07 consumes color, depth, motion and exposure only. Reactive
     * mask generation is a distinct operation handled by the owner. */
    if (!d->cmd || d->header.next || d->flags ||
        !d->render.w || !d->render.h || d->render.w > c->max_width || d->render.h > c->max_height ||
        (d->display.w && d->display.w != c->create.width) ||
        (d->display.h && d->display.h != c->create.height) ||
        d->output.w != c->create.width || d->output.h != c->create.height ||
        !isfinite(d->pre_exposure) || d->pre_exposure <= 0 ||
        (d->sharpen && (!isfinite(d->sharpness) || d->sharpness < 0 || d->sharpness > 1))) return 0;
    f->render_width = d->render.w;
    f->render_height = d->render.h;
    f->mv_scale_x = d->motion_scale.x;
    f->mv_scale_y = d->motion_scale.y;
    f->jitter_x = d->jitter.x;
    f->jitter_y = d->jitter.y;
    f->pre_exposure = d->pre_exposure;
    f->reset = d->reset;
    f->inverted_depth = !!(c->flags & 8);
    f->display_motion = !!(c->flags & 2);
    f->jittered_motion = !!(c->flags & 4);
    f->auto_exposure = !!(c->flags & 32);
    f->sharpness = d->sharpen ? d->sharpness : 0;
    const Pc5Resource *inputs[] = {&d->color,&d->depth,&d->motion,&d->output,&d->exposure};
    Pc5Fsr4Image *images[] = {&f->color,&f->depth,&f->motion,&f->output,&f->exposure};
    unsigned count = !f->auto_exposure && d->exposure.handle ? 5 : 4;
    for (unsigned i=0; i<count; ++i) {
        if (physical_image(c,inputs[i],images[i],i==3)) continue;
        /* A numeric role, format and state are enough to reproduce an
         * unsupported view. Do not put game addresses into the log. */
        report_once(NOTICE_IMAGE,"image_rejected",i,((uint64_t)images[i]->format << 32) | inputs[i]->state);
        return 0;
    }
    return 1;
}

/* No queue submission, fence wait, or inferred frame count. The event
 * follows the final use of our temporary views in a one-shot command
 * list. Poll in recording order. A missing completion never frees a view. */
static struct FrameEnd *next_frame(struct Context *c)
{
    VkDevice device = c->create.device;
    while (c->used) {
        struct FrameEnd *head = c->frames + c->first;
        VkResult status = c->event_status(device,head->event);
        if (status == VK_EVENT_RESET) break;
        if (status != VK_EVENT_SET || c->reset_event(device,head->event) != VK_SUCCESS) return NULL;
        pc5_fsr4_retire(c->engine,head->serial);
        c->first = (c->first + 1) % MAX_FRAMES;
        --c->used;
    }
    if (c->used == MAX_FRAMES) return NULL;
    struct FrameEnd *tail = c->frames + ((c->first + c->used) % MAX_FRAMES);
    if (!tail->event) {
        VkEventCreateInfo info = {.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
        VkEvent event = VK_NULL_HANDLE;
        if (c->create_event(device,&info,NULL,&event) != VK_SUCCESS) return NULL;
        tail->event = event;
    }
    return tail;
}

/* After handback no more PC5 commands are recorded for this context.
 * Each one-shot list ends its private work with a BOTTOM_OF_PIPE event.
 * Observe every outstanding list, even if they completed out of order.
 * A reset, unsubmitted list or failed status query leaves the graph live.
 * Keep the events themselves and the owner's interop reference until the
 * owner tears down the context. Do not allocate or reset events here. */
static void drain_handed_back(struct Context *c)
{
    if (!c->engine) return;
    while (c->used) {
        const struct FrameEnd *head = c->frames + c->first;
        if (c->event_status(c->create.device,head->event) != VK_EVENT_SET) return;
        c->first = (c->first + 1) % MAX_FRAMES;
        --c->used;
    }
    release_engine(c);
}

static int try_record(struct Context *c, const Pc5Dispatch *d)
{
    Pc5Fsr4Frame frame = {0};
    if (!make_frame(c,d,&frame)) {
        add(&totals.resource_rejections,1);
        report_once(NOTICE_FALLBACK,"frame_rejected",d->header.next ? d->header.next->type : d->flags,
                    ((uint64_t)d->output.format<<32) | d->output.state);
        return UNSUPPORTED;
    }
    if (!c->engine) {
        VkResult status = pc5_fsr4_create(&c->create,&c->engine);
        if (status != VK_SUCCESS) {
            add(&totals.device_rejections,1);
            report_once(NOTICE_FALLBACK,"setup_failed",(uint32_t)status,frame.output.format);
            return UNSUPPORTED;
        }
        add(&totals.initializations,1);
    }
    struct FrameEnd *tail = next_frame(c);
    if (!tail) {
        add(&totals.backpressure,1);
        report_once(NOTICE_FALLBACK,"no_slot",c->used,MAX_FRAMES);
        return UNSUPPORTED;
    }
#ifdef _WIN32
    if (c->interop) {
        ID3D12CommandList *cmd = d->cmd;
        D3D12_COMMAND_LIST_TYPE type = ID3D12CommandList_GetType(cmd);
        if ((type != D3D12_COMMAND_LIST_TYPE_DIRECT && type != D3D12_COMMAND_LIST_TYPE_COMPUTE) ||
            FAILED(ID3D12DXVKInteropDevice1_BeginVkCommandBufferInterop(c->interop,cmd,&frame.cmd))) {
            report_once(NOTICE_FALLBACK,"interop_failed",type,0);
            return UNSUPPORTED;
        }
    } else
#endif
        frame.cmd = (VkCommandBuffer)d->cmd;
    uint64_t serial = 0;
    VkResult rc = pc5_fsr4_record(c->engine,&frame,&serial);
    if (rc == VK_SUCCESS) {
        c->set_event(frame.cmd,tail->event,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        tail->serial = serial;
        ++c->used;
    }
#ifdef _WIN32
    if (c->interop && FAILED(ID3D12DXVKInteropDevice1_EndVkCommandBufferInterop(
            c->interop,(ID3D12CommandList *)d->cmd))) return PC5_FFX_RUNTIME_ERROR;
#endif
    /* Failed preparation never records commands in pc5_fsr4_record.
     * Never issue an original dispatch on top of an emitted graph. */
    if (rc != VK_SUCCESS) {
        add(&totals.resource_rejections,1);
        report_once(NOTICE_FALLBACK,"record_failed",(uint32_t)rc,frame.output.format);
        return UNSUPPORTED;
    }
    /* This context is exclusively owned until ffxDispatch clears busy. */
    if (!PC5_TELEMETRY) {
        c->recorded = 1;
        return 0;
    }
    /* Report transitions, including returning to a previous preset.
     * Bound oscillating DRS and keep steady frames free of formatting. */
    const unsigned model = pc5_fsr4_recorded_model(c->engine);
    if (model < PC5_FSR4_PRESETS && (!(c->reported_models & (1u << model)) ||
        (c->current_model != model && c->transitions < 16))) {
        static const char *const names[PC5_FSR4_PRESETS] = {
            "quality", "balanced", "performance", "native", "drs", "ultra_performance"
        };
        char msg[304];
        c->reported_models |= 1u << model;
        c->current_model = model;
        ++c->transitions;
        snprintf(msg,sizeof(msg),"PC5 FFX FSR4 model=%s render=%ux%u output=%ux%u mv=%ux%u flags=%u "
                 "fmt=%u,%u,%u,%u mv_scale=%.3f,%.3f jitter=%.4f,%.4f z_history=1\n",
                 names[model],frame.render_width,frame.render_height,c->create.width,c->create.height,
                 frame.motion.width,frame.motion.height,c->flags,(unsigned)frame.color.format,
                 (unsigned)frame.depth.format,(unsigned)frame.motion.format,(unsigned)frame.output.format,
                 frame.mv_scale_x,frame.mv_scale_y,frame.jitter_x,frame.jitter_y);
        note(msg);
    }
    uint64_t bytes = pc5_fsr4_allocated_bytes(c->engine);
    lock_table();
    c->recorded = 1;
    totals.gpu_bytes += bytes - c->accounted;
    c->accounted = bytes;
    ++totals.accelerated;
    int first = totals.accelerated == 1;
    unlock_table();
    if (first) {
#ifdef _WIN32
        if (c->interop) note("PC5 FFX FSR4 first recorded graph via VKD3D-Proton interop\n");
        else
#endif
            note("PC5 FFX FSR4 first recorded graph via Vulkan\n");
    }
    return 0;
}

uint32_t ffxDispatch(void **ctx, const Pc5Header *desc)
{
    if (!original.dispatch) return PC5_FFX_NO_PROVIDER;
    if (!ctx || !*ctx || !desc || desc->type != PC5_FFX_DISPATCH)
        return original.dispatch(ctx,desc);
    lock_table();
    struct Context *c = lookup(*ctx);
    if (!c) {
        if (PC5_TELEMETRY) ++totals.delegated;
        unlock_table();
        report_once(NOTICE_NO_CONTEXT,"no_context",desc->type,0);
        return original.dispatch(ctx,desc);
    }
    if (c->busy) {
        unlock_table();
        return PC5_FFX_RUNTIME_ERROR;
    }
    c->busy = 1;
    unsigned original_only = c->original_only;
    unsigned first = !c->attempted;
    c->attempted = 1;
    unlock_table();
    if (original_only && !c->recorded) {
        /* The busy claim covers polling, release and the owner's callback.
         * No driver or provider call holds the table lock. */
        report_once(NOTICE_OWNER,"owner_dispatch",desc->type,0);
        drain_handed_back(c);
        uint32_t rc = original.dispatch(ctx,desc);
        lock_table();
        if (PC5_TELEMETRY) ++totals.delegated;
        c->busy = 0;
        unlock_table();
        return rc;
    }
    if (first) report_once(NOTICE_FIRST,"dispatch",c->flags,original_only);
    int result = original_only ? UNSUPPORTED : try_record(c,(const Pc5Dispatch *)desc);
    lock_table();
    if (result != UNSUPPORTED) {
        c->busy = 0;
        unlock_table();
        return (uint32_t)result;
    }
    /* After an accelerated frame the owner's temporal history is stale.
     * Reset once on successful handback. Keep the caller's descriptor,
     * extension chain and actual context completely intact. */
    c->original_only = 1;
    unsigned reset = c->recorded;
    if (PC5_TELEMETRY) ++totals.delegated;
    unlock_table();
    if (!original_only) note("PC5 FFX FSR4 delegating remaining frames to original provider\n");
    /* A preparation failure needs no reset. A failed interop end can
     * still have emitted commands and recorded an event, so always
     * check ownership even before the first successful dispatch. */
    if (!reset) drain_handed_back(c);
    Pc5Dispatch local;
    if (reset) {
        memcpy(&local,desc,sizeof(local));
        local.reset = true;
        desc = &local.header;
    }
    uint32_t rc = original.dispatch(ctx,desc);
    if (!rc && reset) drain_handed_back(c);
    lock_table();
    if (!rc) c->recorded = 0;
    c->busy = 0;
    unlock_table();
    return rc;
}
