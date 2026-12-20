/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "compiler/shader_enums.h"
#include "util/blob.h"
#include "util/mesa-blake3.h"
#include "vulkan/vulkan_core.h"

/* The driver owns the shader and arena types and all code under test. Only
 * device services and compiler metadata are stand-ins for host execution. */
#define RADV_SHADER_ALLOC_ALIGNMENT 256
enum { RADV_SHADER_TYPE_DEFAULT, RADV_SHADER_TYPE_GS_COPY, RADV_SHADER_TYPE_TRAP_HANDLER };
struct list_head { struct list_head *next, *prev; };
struct ac_shader_config { unsigned value; };
struct radv_shader_info { mesa_shader_stage stage; unsigned wave_size, type; };
struct radv_shader_regs { unsigned value; };
struct ac_shader_debug_info { unsigned pc; };
struct amd_stats { unsigned value; };
struct vk_pipeline_cache_object { unsigned refs; };
struct vk_device { unsigned unused; };
struct radv_device { struct vk_device vk; bool shader_use_invisible_vram; };
typedef bool simple_mtx_t;
#include "types.inc"

enum { BLOCK = 512, OFFSET = 256, CODE = 428 };
static _Alignas(RADV_SHADER_ALLOC_ALIGNMENT) char storage[2][BLOCK + 2 * OFFSET];
static struct radv_shader_arena arena[2];
static union radv_shader_arena_block block[2];
static struct radv_device device;
static unsigned allocations, releases, copies, waits;
static bool fail_alloc;

static void *code_alloc(size_t n, size_t size)
{
    assert(n == CODE && size == 1);
    allocations++;
    return fail_alloc ? NULL : calloc(n, size);
}

static void *copy(void *dest, const void *src, size_t n)
{
    assert(dest != src);
    copies++;
    return memcpy(dest, src, n);
}

static void release_block(union radv_shader_arena_block *b)
{
    assert(b == &block[0] || b == &block[1]);
    memset(b->arena->ptr + b->offset, 0xdd, b->size);
    releases++;
}

struct radv_shader_dma_submission { char ptr[BLOCK]; };
static struct radv_shader_dma_submission staging;
struct radv_serialized_shader_arena_block { uint64_t arena_va; };
struct radv_rt_capture_replay_handle {
    struct radv_serialized_shader_arena_block ahit_isec_alloc, recursive_shader_alloc;
};
struct radv_ray_tracing_stage { struct radv_shader *shader; };
struct radv_ray_tracing_group { unsigned recursive_shader; };
#define simple_mtx_lock(m) do { assert(!*(m)); *(m) = true; } while (0)
#define simple_mtx_unlock(m) do { assert(*(m)); *(m) = false; } while (0)
#define radv_shader_dma_get_submission(...) (&staging)
#define radv_shader_dma_submit(...) true
#define radv_shader_dma_push_submission(...) ((void)0)
#define radv_shader_wait_for_upload(...) (++waits)
#define radv_free_shader_memory(d, b) release_block(b)
#define radv_replay_shader_arena_block(...) (&block[1])
#define radv_buffer_get_va(...) 0
#define vk_pipeline_cache_object_finish(...) ((void)0)
#ifndef container_of
#define container_of(p, type, field) ((type *)((char *)(p) - offsetof(type, field)))
#endif
#define calloc code_alloc
#define memcpy copy
#include "paths.inc"
#undef memcpy
#undef calloc

static VkResult relocate(struct radv_shader *shader)
{
    const struct radv_rt_capture_replay_handle handle = {.recursive_shader_alloc.arena_va = 1};
    const VkRayTracingShaderGroupCreateInfoKHR group = {.pShaderGroupCaptureReplayHandle = &handle};
    const VkRayTracingPipelineCreateInfoKHR info = {.groupCount = 1, .pGroups = &group};
    const struct radv_ray_tracing_stage stage = {shader};
    const struct radv_ray_tracing_group library = {0};
    struct radv_serialized_shader_arena_block replay;
    VkResult result = radv_rt_init_capture_replay(&device, &info, &stage, &library, &replay);
    assert(!shader->replay_mtx);
    return result;
}

enum scenario {
    REGULAR, REPLAYABLE, REPLAYED, CAPTURED, DMA, SPECIAL, MISALIGNED, ALLOC_FAILURE, RTLD,
    SHORT_BLOCK, BAD_RANGE, SIZE_MISMATCH
};

static void exercise(mesa_shader_stage stage, enum scenario test)
{
    memset(storage, 0xa5, sizeof(storage));
    for (unsigned i = 0; i < 2; i++) {
        arena[i] = (struct radv_shader_arena){.ptr = storage[i], .size = sizeof(storage[i])};
        block[i] = (union radv_shader_arena_block){.arena = &arena[i], .offset = OFFSET, .size = BLOCK};
    }
    arena[1].type = RADV_SHADER_ARENA_REPLAYED;
    if (test == REPLAYABLE) arena[0].type = RADV_SHADER_ARENA_REPLAYABLE;
    if (test == REPLAYED) arena[0].type = RADV_SHADER_ARENA_REPLAYED;
    if (test == MISALIGNED) block[0].offset++;
    if (test == SHORT_BLOCK) block[0].size = CODE - 1;
    if (test == BAD_RANGE) arena[0].size = OFFSET + BLOCK - 1;
    device.shader_use_invisible_vram = test == DMA;
    char *dst = test == DMA ? staging.ptr : storage[0] + block[0].offset;

    const size_t total = sizeof(struct radv_shader_binary_legacy) + sizeof(struct amd_stats) + CODE;
    struct radv_shader_binary_legacy *bin = calloc(1, total);
    bin->base.type = test == RTLD ? RADV_BINARY_TYPE_RTLD : RADV_BINARY_TYPE_LEGACY;
    bin->base.info.stage = stage;
    bin->base.info.wave_size = 32;
    bin->base.info.type = test == SPECIAL ? RADV_SHADER_TYPE_TRAP_HANDLER : RADV_SHADER_TYPE_DEFAULT;
    bin->base.total_size = total;
    bin->stats_size = sizeof(struct amd_stats);
    bin->exec_size = CODE - 4;
    bin->code_size = CODE;
    for (unsigned i = 0; i < CODE + bin->stats_size; i++) bin->data[i] = i * 11 + 7;
    assert(radv_shader_binary_valid(&bin->base, total) == (test != RTLD));
    struct radv_shader *s = calloc(1, sizeof(*s));
    s->alloc = &block[0];
    s->has_replay_alloc = test == CAPTURED;
    s->code_size = test == SIZE_MISMATCH ? CODE - 4 : CODE;
    s->exec_size = bin->exec_size;
    s->info = bin->base.info;
    s->dbg.statistics = malloc(bin->stats_size);
    memcpy(s->dbg.statistics, bin->data, bin->stats_size);
    bool alias = false;
#ifdef RADV_PS5
    alias = test == REGULAR && (stage == MESA_SHADER_VERTEX || stage == MESA_SHADER_FRAGMENT ||
                                stage == MESA_SHADER_COMPUTE);
#endif
    allocations = releases = copies = waits = 0;
    fail_alloc = alias || test == ALLOC_FAILURE;
    bool ok = radv_shader_upload(&device, s, &bin->base);
    assert(ok == (test != RTLD && test != ALLOC_FAILURE && test < SHORT_BLOCK));
    if (ok) {
        assert((s->code == dst) == alias);
        assert(allocations == !alias && copies == (alias ? 1 : 2));
        assert(!memcmp(dst, bin->data + bin->stats_size, CODE));
        assert(!memcmp(s->code, dst, CODE));
        if (test != DMA) {
            assert((unsigned char)dst[-1] == 0xa5 && (unsigned char)dst[CODE] == 0xa5);
        }
        unsigned before = copies;
        if (!alias) memset(dst, 0, CODE);
        assert(radv_shader_reupload(&device, s));
        assert(copies == before + !alias && !memcmp(dst, s->code, CODE));
        if (alias) {
            assert(relocate(s) == VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS);
            assert(!releases && s->alloc == &block[0]);
        } else if (stage == MESA_SHADER_RAYGEN && test == REGULAR) {
            assert(relocate(s) == VK_SUCCESS && releases == 1);
            assert(s->alloc == &block[1] && !memcmp(storage[1] + OFFSET, s->code, CODE));
        }
        struct blob saved;
        blob_init(&saved);
        radv_shader_serialize(s, &saved);
        assert(saved.size == total && !memcmp(saved.data, bin, total));
        blob_finish(&saved);
    } else {
        assert(!copies);
    }
    unsigned before = releases;
    radv_shader_destroy(&device.vk, &s->base);
    assert(releases == before + 1 && (test != DMA || waits == 1));
    free(bin);
}

int main(void)
{
    for (int stage = MESA_SHADER_VERTEX; stage <= MESA_SHADER_CALLABLE; stage++)
        exercise(stage, REGULAR);
    for (int test = REPLAYABLE; test <= RTLD; test++)
        exercise(test == ALLOC_FAILURE ? MESA_SHADER_MISS : MESA_SHADER_COMPUTE, test);
#ifdef RADV_PS5
    for (int test = SHORT_BLOCK; test <= SIZE_MISMATCH; test++)
        exercise(MESA_SHADER_FRAGMENT, test);
    puts("PS5 shader arena lifetime, exact serialization, upload bounds, DMA and replay passed");
#else
    puts("Ordinary RADV shader upload and private ownership passed");
#endif
    return 0;
}
