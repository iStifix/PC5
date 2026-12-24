/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PC5_FSR4_H
#define PC5_FSR4_H
#include <stdint.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Pc5Fsr4 Pc5Fsr4;
enum {
    PC5_FSR4_QUALITY, PC5_FSR4_BALANCED, PC5_FSR4_PERFORMANCE,
    PC5_FSR4_NATIVE, PC5_FSR4_DRS, PC5_FSR4_ULTRA_PERFORMANCE,
    PC5_FSR4_PRESETS, PC5_FSR4_AUTO = 255,
    PC5_FSR4_MAX_IN_FLIGHT = 16
};
typedef struct Pc5Fsr4Create {
    VkInstance instance;
    VkPhysicalDevice physical;
    VkDevice device;
    PFN_vkGetInstanceProcAddr gipa;
    PFN_vkGetDeviceProcAddr gdpa;
    uint32_t width, height;  /* Fixed output. Render size may change every frame. */
    uint32_t preset;         /* PC5_FSR4_* */
    VkBool32 extended_formats; /* shaderStorageImageExtendedFormats enabled on this device */
    VkBool32 core_push; /* Vulkan 1.4 pushDescriptor explicitly enabled by this device */
} Pc5Fsr4Create;

typedef struct Pc5Fsr4Image {
    VkImage image;
    VkImageView view;        /* Optional caller-owned, mip zero, layer zero, 2D, identity. */
    VkFormat format;
    uint32_t width, height;
    VkImageLayout layout;    /* Incoming and restored layout. May be UNDEFINED for output only. */
    VkImageLayout final_layout; /* Zero restores layout, or GENERAL for discarded output. */
} Pc5Fsr4Image;

typedef struct Pc5Fsr4Frame {
    VkCommandBuffer cmd;
    Pc5Fsr4Image color, depth, motion, exposure, output;
    uint32_t render_width, render_height;
    float jitter_x, jitter_y;  /* FFX render-pixel jitter */
    float mv_scale_x, mv_scale_y; /* FFX motionVectorScale in pixels */
    float pre_exposure;
    VkBool32 reset, inverted_depth, display_motion, jittered_motion;
    VkBool32 auto_exposure;   /* Compute exposure on GPU instead of using exposure.image */
    float sharpness;          /* 0 disables RCAS, otherwise (0,1] */
} Pc5Fsr4Frame;

/* Caller enables shaderFloat16 and VK_KHR_push_descriptor. Record outside
 * render passes, in submission order on one compute-capable queue. A
 * successful call modifies compute pipeline, push descriptors and push
 * constants. The caller must serialize access to this context. */
VkResult pc5_fsr4_create(const Pc5Fsr4Create *info, Pc5Fsr4 **out);
VkResult pc5_fsr4_record(Pc5Fsr4 *ctx, const Pc5Fsr4Frame *frame, uint64_t *serial);
/* After GPU completion retire up to and including serial. A raw image
 * without a view consumes a slot until retired. VK_NOT_READY leaves the
 * command buffer untouched. Borrowed views do not consume slots. */
void pc5_fsr4_retire(Pc5Fsr4 *ctx, uint64_t completed_serial);
/* Caller must guarantee no pending or reusable command buffer refers
 * to these resources. This function never waits on the device. */
void pc5_fsr4_destroy(Pc5Fsr4 *ctx);
uint64_t pc5_fsr4_allocated_bytes(const Pc5Fsr4 *ctx);
/* Last model for which recording succeeded, or AUTO before the first frame. */
unsigned pc5_fsr4_recorded_model(const Pc5Fsr4 *ctx);

#ifdef __cplusplus
}
#endif
#endif
