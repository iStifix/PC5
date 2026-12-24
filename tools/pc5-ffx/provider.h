/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PC5_FFX_PROVIDER_H
#define PC5_FFX_PROVIDER_H
#include "pc5_fsr4.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Binary layout of AMD's public x64 FidelityFX API. Only the supported
 * descriptors are inspected. Unknown headers and the original context
 * always travel unmodified to their owner. */
typedef struct Pc5Header {
    uint64_t type;
    struct Pc5Header *next;
} Pc5Header;
typedef struct {
    void *user;
    void *(*allocate)(void *, uint64_t);
    void (*deallocate)(void *, void *);
} Pc5Alloc;
typedef struct { uint32_t w, h; } Pc5Extent;
typedef struct { float x, y; } Pc5XY;
typedef struct {
    Pc5Header header;
    uint32_t flags;
    Pc5Extent render, display;
    void (*message)(uint32_t, const uint16_t *);
} Pc5Upscale;
typedef struct {
    Pc5Header header;
    uint64_t key, value;
    void *ptr;
} Pc5UpscaleKey;
_Static_assert(sizeof(Pc5UpscaleKey) == 40 && offsetof(Pc5UpscaleKey, key) == 16, "FFX configure ABI");
typedef struct {
    Pc5Header header;
    VkDevice device;
    VkPhysicalDevice physical;
    PFN_vkGetDeviceProcAddr get_device;
} Pc5BackendVk;
typedef struct { Pc5Header header; void *device; } Pc5BackendDx;
typedef struct {
    void *handle;
    uint32_t type, format, w, h, depth, levels, flags, usage, state;
} Pc5Resource;
typedef struct {
    Pc5Header header;
    void *cmd;
    Pc5Resource color, depth, motion, exposure, reactive, composition, output;
    Pc5XY jitter, motion_scale;
    Pc5Extent render, display;
    bool sharpen;
    float sharpness, elapsed_ms, pre_exposure;
    bool reset;
    float near_plane, far_plane, fov, meters;
    uint32_t flags;
} Pc5Dispatch;

_Static_assert(sizeof(void *) == 8 && sizeof(Pc5Header) == 16 && sizeof(Pc5Alloc) == 24, "x64 FFX API");
_Static_assert(sizeof(Pc5BackendVk) == 40 && sizeof(Pc5BackendDx) == 24 &&
               sizeof(Pc5Upscale) == 48 && offsetof(Pc5Upscale, display) == 28, "FFX context ABI");
_Static_assert(sizeof(Pc5Resource) == 48 && offsetof(Pc5Resource, state) == 40, "FFX resource ABI");
_Static_assert(sizeof(Pc5Dispatch) == 432 && offsetof(Pc5Dispatch, output) == 312 &&
               offsetof(Pc5Dispatch, jitter) == 360 && offsetof(Pc5Dispatch, pre_exposure) == 404 &&
               offsetof(Pc5Dispatch, reset) == 408 && offsetof(Pc5Dispatch, flags) == 428, "FFX dispatch ABI");

enum {
    PC5_FFX_CREATE = 0x10000, PC5_FFX_DISPATCH = 0x10001, PC5_FFX_KEY = 0x10007, PC5_FFX_VERSION = 0x1000b,
    PC5_FFX_VK = 0x1000003, PC5_FFX_VK_OLD = 3, PC5_FFX_DX12 = 2,
    PC5_FFX_NO_PROVIDER = 4, PC5_FFX_RUNTIME_ERROR = 3
};
typedef uint32_t (*Pc5CreateFn)(void **, Pc5Header *, const Pc5Alloc *);
typedef uint32_t (*Pc5DestroyFn)(void **, const Pc5Alloc *);
typedef uint32_t (*Pc5DispatchFn)(void **, const Pc5Header *);
typedef uint32_t (*Pc5QueryFn)(void **, Pc5Header *);
typedef uint32_t (*Pc5ConfigureFn)(void **, const Pc5Header *);
typedef struct {
    Pc5CreateFn create;
    Pc5DestroyFn destroy;
    Pc5DispatchFn dispatch;
    Pc5QueryFn query;
    Pc5ConfigureFn configure;
} Pc5FfxApi;
_Static_assert(sizeof(Pc5FfxApi) == 5 * sizeof(void *), "bridge vtable");
typedef struct {
    uint64_t candidates, accelerated, delegated, resource_rejections, device_rejections;
    uint64_t backpressure, initializations, gpu_bytes;
} Pc5FfxStats;
#ifdef _WIN32
#define PC5_API __declspec(dllexport)
#else
#define PC5_API
#endif
PC5_API uint32_t pc5FfxBind(void *module, const void *const table[5]);
PC5_API uint32_t pc5FfxStats(Pc5FfxStats *out, uint32_t bytes);
PC5_API uint32_t ffxCreateContext(void **ctx, Pc5Header *, const Pc5Alloc *);
PC5_API uint32_t ffxDestroyContext(void **ctx, const Pc5Alloc *);
PC5_API uint32_t ffxQuery(void **ctx, Pc5Header *);
PC5_API uint32_t ffxConfigure(void **ctx, const Pc5Header *);
PC5_API uint32_t ffxDispatch(void **ctx, const Pc5Header *);
#endif
