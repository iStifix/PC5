/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "states.inc"
enum { GFX6 = 6, GFX10_3 = 11, GFX12 = 12 };
enum { MESA_SHADER_VERTEX, MESA_SHADER_TESS_CTRL, MESA_SHADER_MESH };
enum { VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT = 2, DRAW_EVENT = 100, DYNAMIC_EVENT, TESS_EVENT };
typedef unsigned VkLineRasterizationModeEXT;
struct radv_physical_device { struct { unsigned gfx_level; bool has_gfx9_scissor_bug; } info; };
struct radv_device { struct radv_physical_device physical; unsigned compiler_info; };
struct radv_draw_info { bool indexed; uint64_t indirect_va; };
struct radv_dynamic_state { struct { struct { unsigned patch_control_points; } ts; } vk; };
struct radv_shader {
    struct {
        struct { unsigned io_info, tcs_vertices_out; } tcs;
        struct { unsigned num_linked_outputs; } vs;
    } info;
};
struct pipeline { uint64_t needed_dynamic_state; };
struct buffer { bool context_roll; };
struct stream { struct buffer *b; };
struct radv_cmd_buffer {
    struct radv_device *device;
    struct stream *cs;
    struct {
        uint64_t dirty, dirty_dynamic;
        unsigned active_stages, tess_lds_size, tess_num_patches;
        unsigned vgt_outprim_type, line_rast_mode, num_rast_samples;
        const struct pipeline *graphics_pipeline;
        const struct radv_shader *shaders[3];
        struct radv_dynamic_state dynamic;
    } state;
    unsigned validated, draws, count;
    uint64_t dynamic_mask;
    unsigned events[64];
};
static void record(struct radv_cmd_buffer *cmd, unsigned event)
{
    assert(cmd->count < 64);
    cmd->events[cmd->count++] = event;
}
#define radv_cmd_buffer_device(c) ((c)->device)
#define radv_device_physical(d) (&(d)->physical)
#define radv_get_shader(shaders, stage) ((shaders)[stage])
#define radv_get_vgt_outprim_type(c) 2u
#define radv_get_line_mode(c) 1u
#define radv_get_rasterization_samples(c) 4u
#define radv_need_late_scissor_emission(c, i) ((c)->cs->b->context_roll)
static void radv_get_tess_wg_info(const unsigned *compiler, const unsigned *io, unsigned out,
                                  unsigned control, unsigned outputs, uint32_t *patches, uint32_t *lds)
{
    *patches = *compiler + *io + control + 1;
    *lds = out + outputs + 2;
}
static void radv_validate_dynamic_states(struct radv_cmd_buffer *cmd, uint64_t bits)
{
    record(cmd, DYNAMIC_EVENT);
    cmd->dynamic_mask = bits;
    cmd->state.dirty |= RADV_CMD_DIRTY_SCISSOR_STATE;
}
static void radv_emit_draw_registers(struct radv_cmd_buffer *cmd, const struct radv_draw_info *info)
{
    assert(info);
    ++cmd->draws;
    record(cmd, DRAW_EVENT);
}
#include "validation.inc"
#define radv_emit_all_graphics_states original
#include "draw.inc"
#undef radv_emit_all_graphics_states
#define RADV_PS5 1
#include "draw.inc"

static unsigned cases, clean;
static void compare(uint64_t dirty, uint64_t dynamic, uint64_t needed, unsigned mode, unsigned stage, bool bug)
{
    struct radv_device dev = {.physical.info = {GFX10_3, bug}};
    struct radv_draw_info info = {.indexed = mode & 1, .indirect_va = mode & 2 ? UINT64_C(1) << 36 : 0};
    struct pipeline pipeline = {needed};
    struct radv_shader shader = {0};
    struct buffer b[2] = {{true}, {true}};
    struct stream stream[2] = {{&b[0]}, {&b[1]}};
    struct radv_cmd_buffer ref = {.device = &dev, .cs = &stream[0]};
    ref.state.dirty = dirty;
    ref.state.dirty_dynamic = dynamic;
    ref.state.shaders[MESA_SHADER_VERTEX] = &shader;
    if (stage == 0) ref.state.graphics_pipeline = &pipeline;
    if (stage == 1) {
        ref.state.shaders[MESA_SHADER_TESS_CTRL] = &shader;
        ref.state.active_stages = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
    }
    if (stage == 2) ref.state.shaders[MESA_SHADER_MESH] = &shader;
    struct radv_cmd_buffer ps5 = ref;
    ps5.cs = &stream[1];
    original(&ref, &info);
    radv_emit_all_graphics_states(&ps5, &info);
    assert(ref.validated == 1 && ref.draws == 1 && ps5.draws == 1);
    assert(ref.count == ps5.count && !memcmp(ref.events, ps5.events, sizeof(ref.events)));
    assert(ref.state.dirty == ps5.state.dirty && ref.state.dirty_dynamic == ps5.state.dirty_dynamic);
    assert(ref.dynamic_mask == ps5.dynamic_mask && b[0].context_roll == b[1].context_roll);
    assert(ref.state.tess_num_patches == ps5.state.tess_num_patches && ref.state.tess_lds_size == ps5.state.tess_lds_size);
    if (bug) assert(ps5.validated && ps5.events[ps5.count - 1] == SCISSOR_EVENT && !b[1].context_roll);
    if (dirty & ~(uint64_t)RADV_CMD_DIRTY_ALL) assert(ps5.validated);
    if (!ps5.validated) {
        assert(!bug && ref.count == 1 && ref.events[0] == DRAW_EVENT);
        assert(ps5.state.dirty == dirty && ps5.state.dirty_dynamic == dynamic);
        ++clean;
    }
    if (stage == 0 && !bug && !dynamic && !(dirty & ~(uint64_t)RADV_CMD_DIRTY_ALL))
        assert(ps5.validated == (unsigned)(ref.count != 1));
    ++cases;
}
static void deferred_index(void)
{
    struct radv_device dev = {.physical.info = {GFX10_3, false}};
    struct radv_cmd_buffer cmd = {.device = &dev};
    struct radv_draw_info info = {.indexed = true};
    cmd.state.dirty = RADV_CMD_DIRTY_INDEX_BUFFER | RADV_CMD_DIRTY_VERTEX_BUFFER;
    cmd.state.dirty_dynamic = RADV_DYNAMIC_PRIMITIVE_RESTART_ENABLE;
    radv_emit_all_graphics_states(&cmd, &info);
    assert(!cmd.validated && cmd.draws == 1 && (cmd.state.dirty & RADV_CMD_DIRTY_INDEX_BUFFER));
    info.indirect_va = 4096;
    radv_emit_all_graphics_states(&cmd, &info);
    assert(cmd.validated == 1 && cmd.draws == 2 && cmd.count == 3);
    assert(cmd.events[1] == INDEX_EVENT && cmd.events[2] == DRAW_EVENT);
    assert(cmd.state.dirty == RADV_CMD_DIRTY_VERTEX_BUFFER);
    assert(cmd.state.dirty_dynamic == RADV_DYNAMIC_PRIMITIVE_RESTART_ENABLE);
}
int main(void)
{
    const uint64_t deferred = RADV_CMD_DIRTY_VERTEX_BUFFER | RADV_CMD_DIRTY_STREAMOUT_BUFFER |
                              RADV_CMD_DIRTY_COMPUTE_PIPELINE | RADV_CMD_DIRTY_RAY_TRACING_PIPELINE;
    for (unsigned mode = 0; mode < 4; ++mode) {
        for (unsigned stage = 0; stage < 4; ++stage) {
            for (unsigned bug = 0; bug < 2; ++bug) {
                compare(0, 0, 0, mode, stage, bug);
                compare(UINT64_MAX, UINT64_MAX, UINT64_MAX, mode, stage, bug);
                for (unsigned bit = 0; bit < 64; ++bit) {
                    uint64_t mask = UINT64_C(1) << bit;
                    compare(mask, 0, UINT64_MAX, mode, stage, bug);
                    compare(mask | deferred, 0, UINT64_MAX, mode, stage, bug);
                    compare(deferred, mask, UINT64_MAX, mode, stage, bug);
                    compare(deferred, mask, ~mask, mode, stage, bug);
                    compare(mask, mask, UINT64_MAX, mode, stage, bug);
                }
            }
        }
    }
    deferred_index();
    assert(clean > 0);
    printf("RADV graphics state matched %u cases, %u clean draws and deferred index reuse passed\n", cases, clean);
}
