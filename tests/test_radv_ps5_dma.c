/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test_radv_ps5_submit.py uses the real DMA and barrier logic. Only the
 * packet sinks model the effect of a false conditional-rendering predicate. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

enum amd_gfx_level { GFX7 = 7, GFX9 = 9, GFX10_3 = 10 };
enum { CHIP_CARRIZO = 1, CHIP_STONEY, CHIP_NAVI21, RADV_QUEUE_GENERAL = 0, RADV_CMD_FLAG_INV_L2 = 1 };
typedef uint32_t VkPipelineStageFlags2;
enum {
    VK_PIPELINE_STAGE_2_COPY_BIT = 1, VK_PIPELINE_STAGE_2_CLEAR_BIT = 2,
    VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT = 4, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT = 8,
    VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT = 16
};
struct radv_cond_render_state { bool enabled, enabled_save, suspended; };
struct radv_cmd_stream { int *b; };
struct radv_cmd_buffer {
    struct { struct radv_cond_render_state cond_render; unsigned flush_bits; bool dma_is_busy; } state;
    int qf;
    struct radv_cmd_stream *cs;
};
struct radv_device { int flag; };
struct radv_physical_device {
    struct { enum amd_gfx_level gfx_level; int family; bool cp_dma_use_L2; } info;
};
static struct radv_device device;
static const struct radv_physical_device physical = { { GFX10_3, CHIP_NAVI21, true } };
static bool predicate, pending, payload_predicated;
static unsigned drains, fences, executions;
static struct radv_device *radv_cmd_buffer_device(struct radv_cmd_buffer *p) { assert(p); return &device; }
static const struct radv_physical_device *radv_device_physical(struct radv_device *p)
{
    assert(p == &device);
    return &physical;
}
#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#define radv_device_fault_detection_enabled(d) ((d)->flag)
#define radv_cmd_buffer_trace_emit(p) assert(0)
#define radv_utrace_begin_cp_dma_copy_memory(p,s) ((void)0)
#define radv_utrace_end_cp_dma_copy_memory(p) ((void)0)
#define cp_dma_max_byte_count(g) (assert((g) == GFX10_3), 0x1fffe0u)
#define radv_cp_dma_realign_engine(c,v) assert(0)
#define radv_emit_cache_flush(c) ((c)->state.flush_bits = 0)
static void radv_cs_emit_cp_dma(struct radv_device *dev, struct radv_cmd_stream *cs, bool pred, uint64_t dst,
                                uint64_t src, unsigned size, unsigned flags)
{
    assert(dev == &device && cs);
    if (size) {
        assert(dst && src);
        payload_predicated = pred;
        if (!pred || predicate) {
            executions++;
            pending = !(flags & 1);
        }
    } else {
        assert((flags & 1) && !dst && !src && !pred);
        drains++;
        pending = false;
    }
}
static void ac_emit_cp_pfp_sync_me(int *b, bool pred)
{
    assert(!b);
    if (!pred || predicate)
        fences++;
}
#include "dma.inc"

int main(void)
{
    struct radv_cmd_stream cs = {0};
    for (unsigned mode = 0; mode < 3; mode++) {
        for (unsigned stage = 1; stage <= 16; stage <<= 1) {
            struct radv_cmd_buffer cmd = { .cs = &cs };
            cmd.state.cond_render.enabled = mode != 0;
            predicate = mode == 1;
            drains = fences = executions = 0;
            pending = false;
            radv_suspend_conditional_rendering(&cmd);
            radv_cp_dma_copy_memory(&cmd, 0x1000, 0x2000, 64);
            radv_resume_conditional_rendering(&cmd);
            assert(cmd.state.dma_is_busy && pending && !payload_predicated && executions == 1);
            radv_cp_dma_wait_for_stages(&cmd, 0);
            assert(cmd.state.dma_is_busy && pending && !drains);
            radv_cp_dma_wait_for_stages(&cmd, stage);
            radv_cp_dma_wait_for_idle(&cmd);
            assert(!cmd.state.dma_is_busy && !pending && drains == 1 && fences == 1);
            assert(cmd.state.cond_render.enabled == (mode != 0));
        }
    }
    struct radv_cmd_buffer cmd = { .cs = &cs };
    radv_cp_dma_copy_memory(&cmd, 0x1000, 0x2000, 64);
    cmd.state.cond_render.enabled = true;
    predicate = false;
    radv_emit_cp_dma(&cmd, 0x2000, 0x3000, 4, CP_DMA_SYNC);
    assert(pending && payload_predicated && cmd.state.dma_is_busy);
    radv_cp_dma_wait_for_idle(&cmd);
    assert(!pending && !cmd.state.dma_is_busy);
    puts("CP DMA passed 15 predicate/stage combinations and a skipped conditional payload");
}
