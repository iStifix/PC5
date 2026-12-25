/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#define UNUSED __attribute__((unused))
#define ALWAYS_INLINE inline
#define ASSERTED
#define VKAPI_ATTR static
#define VKAPI_CALL
#define VK_FROM_HANDLE(t, n, h) struct t *n = h
#define UNREACHABLE(msg) abort()
#define likely(x) (x)
#define unlikely(x) (x)
#define MAX2(x,y) ((x) > (y) ? (x) : (y))
#define DIV_ROUND_UP(x,y) (((x) + (y) - 1) / (y))
#define ALIGN_NPOT(x,y) (DIV_ROUND_UP((x),(y)) * (y))
#define util_is_aligned(x,a) (!((x) & ((a) - 1)))
#define u_foreach_bit(i,mask) for (unsigned i = 0; i < 32; ++i) if ((mask) & (1u << i))
#define vk_foreach_multi_draw_indexed(d,i,p,n,s) \
    for (const VkMultiDrawIndexedInfoEXT *d = p; i < (n); ++i, d = (const void *)((const uint8_t *)d + (s)))
#define vk_foreach_multi_draw(d,i,p,n,s) \
    for (const VkMultiDrawInfoEXT *d = p; i < (n); ++i, d = (const void *)((const uint8_t *)d + (s)))
#include "packets.inc"

enum { V_028A7C_VGT_INDEX_16, V_028A7C_VGT_INDEX_32, V_028A7C_VGT_INDEX_8 };
enum { V_0287F0_DI_SRC_SEL_DMA = 0, V_0287F0_DI_SRC_SEL_AUTO_INDEX = 2 };
enum { GFX7 = 7, GFX10 = 10, GFX10_3 = 11, GFX12 = 12, RADV_QUEUE_GENERAL = 0, RADV_QUEUE_COMPUTE = 1 };
enum { R_00B810_COMPUTE_START_X = 0xb810, R_00B81C_COMPUTE_NUM_THREAD_X = 0xb81c };
enum { RADV_CMD_DIRTY_GRAPHICS_SHADERS = 1, AC_UD_CS_GRID_SIZE = 0 };
#define G_028A7C_INDEX_TYPE(x) ((x)&3u)
#define S_0287F0_NOT_EOP(x) ((unsigned)(x) << 5)
#define S_00B800_FORCE_START_AT_000(x) ((unsigned)(x) << 2)
#define S_00B800_ORDER_MODE(x) ((unsigned)(x) << 6)
#define S_00B800_CS_W32_EN(x) ((unsigned)(x) << 15)
#define S_00B800_USE_THREAD_DIMENSIONS(x) ((unsigned)(x) << 5)
#define S_00B800_PARTIAL_TG_EN(x) ((unsigned)(x) << 1)
#define S_00B81C_NUM_THREAD_FULL_GFX6(x) ((x)&0xffffu)
#define S_00B820_NUM_THREAD_FULL_GFX6(x) S_00B81C_NUM_THREAD_FULL_GFX6(x)
#define S_00B824_NUM_THREAD_FULL(x) S_00B81C_NUM_THREAD_FULL_GFX6(x)
#define S_00B81C_NUM_THREAD_FULL_GFX12(x) ((x)&0x1fffu)
#define S_00B820_NUM_THREAD_FULL_GFX12(x) S_00B81C_NUM_THREAD_FULL_GFX12(x)
#define S_00B81C_NUM_THREAD_PARTIAL(x) ((x)<<16)
#define S_00B820_NUM_THREAD_PARTIAL(x) S_00B81C_NUM_THREAD_PARTIAL(x)
#define S_00B824_NUM_THREAD_PARTIAL(x) S_00B81C_NUM_THREAD_PARTIAL(x)
typedef struct { uint32_t firstIndex, indexCount; int32_t vertexOffset; } VkMultiDrawIndexedInfoEXT;
typedef struct { uint32_t firstVertex, vertexCount; } VkMultiDrawInfoEXT;
typedef struct { uint32_t xyz[3]; } VkDispatchIndirectCommand;
struct ac_cmdbuf { uint32_t cdw, max_dw, reserved_dw, *buf, publications; };
struct radv_cmd_stream { struct ac_cmdbuf *b; };
struct radv_physical_device {
   struct { unsigned gfx_level; bool has_zero_index_buffer_bug, has_async_compute_threadgroup_bug;
            bool has_async_compute_align32_bug; } info;
   bool load_grid_size_from_user_sgpr;
};
struct radv_device {
   struct radv_physical_device physical;
   struct { bool bo; } sqtt;
   struct radeon_winsys *ws;
   uint64_t zero_bo;
   unsigned dispatch_initiator;
};
struct radv_shader { struct { unsigned wave_size; struct { unsigned block_size[3]; } cs; } info; unsigned grid; };
struct radv_cmd_state {
   uint32_t vtx_base_sgpr, vtx_emit_num, dirty, flush_bits;
   uint32_t last_drawid, last_first_instance, last_vertex_offset, last_num_instances;
   int32_t last_index_type;
   bool uses_drawid, uses_baseinstance, last_vertex_offset_valid;
   struct { uint32_t view_mask; } render;
   struct { uint64_t va; uint32_t max_index_count, index_type; } index_buffer;
   struct { bool enabled, mec_inv_pred_emitted; uint64_t mec_inv_pred_va; } cond_render;
};
struct radv_cmd_buffer {
   struct radv_cmd_state state;
   struct radv_cmd_stream *cs;
   struct radv_device *device;
   unsigned qf, actions;
   struct { uint64_t upload_bo; } upload;
   bool gs;
};
typedef struct radv_cmd_buffer *VkCommandBuffer;
#define radv_cmd_buffer_device(c) ((c)->device)
#define radv_device_physical(d) (&(d)->physical)
#define radv_buffer_get_va(b) (b)
#define radv_get_pm4_cs(c) ((c)->cs)
#define radv_get_user_sgpr_loc(s,k) ((s)->grid)
#define radeon_begin(cs) ac_cmdbuf_begin((cs)->b)
#define radeon_emit ac_cmdbuf_emit
#define radeon_set_sh_reg_seq ac_cmdbuf_set_sh_reg_seq
#define radeon_emit_64bit_pointer ac_cmdbuf_emit_64bit_pointer
#define radeon_set_sh_reg(r,n) do { radeon_set_sh_reg_seq((r),1); radeon_emit(n); } while (0)
#define radeon_end() do { ++__cs->publications; ac_cmdbuf_end(); } while (0)
#define radeon_check_space(w,b,n) ((void)(w), (b)->reserved_dw)
#define radv_ps5_reserve_draw(c,s,n,m,p) (*(p) = (s)->b->reserved_dw, true)
static void tag(struct ac_cmdbuf *b, uint32_t value)
{
   assert(b->cdw < b->max_dw);
   b->buf[b->cdw++] = value;
}
#define radv_check_stream_split(c) ((c)->actions |= 1u)
#define radv_gs_compute_draw(c,...) ((c)->gs)
#define radv_bind_graphics_shaders(c) ((c)->actions |= 2u)
#define radv_emit_all_graphics_states(c,...) ((c)->actions |= 4u)
#define radv_upload_graphics_shader_descriptors(c) ((c)->actions |= 8u)
#define radv_gfx12_emit_buffered_regs(d,s) tag((s)->b,0xdb00)
#define radv_emit_cache_flush(c) ((c)->actions |= 16u)
#define radv_emit_graphics_prefetch(c,...) ((c)->actions |= 32u)
#define radv_describe_draw(c,...) ((c)->actions |= 64u)
#define radv_after_draw(c) ((c)->actions |= 128u)
#define radv_emit_view_index(p,st,s,v) ((void)(p), tag((s)->b,0xac00u + (v)))
#define radv_gfx12_emit_wa(d,st,s) do { if ((d)->physical.info.gfx_level == GFX12) tag((s)->b,0xda00); } while (0)
#define radv_emit_thread_trace_marker(d,s,p) tag((s)->b,0xface00u + (p))
#define radv_describe_dispatch(c,i) ((c)->actions |= 256u)
#define radv_device_fault_detection_enabled(d) ((d)->sqtt.bo)
#define radv_save_dispatch_size(c,v) ((c)->actions |= 512u)
#define radv_cmd_buffer_uses_mec(c) ((c)->qf == RADV_QUEUE_COMPUTE)
#define radv_cmd_buffer_upload_alloc_aligned(c,n,a,o,m) (*(o) = 32u, true)
#define radv_cmd_buffer_upload_data(c,n,d,o) (*(o) = 64u, true)
#define ac_emit_cp_copy_data(b,src,dst,x,y,...) tag(b,(uint32_t)((x) ^ (y)))
#define radv_emit_indirect_buffer(s,v,m) tag((s)->b,(uint32_t)(v))
#define radv_cs_emit_compute_predication(d,st,s,va,p,n) \
    do { if ((st)->cond_render.enabled) { *(p) = true; tag((s)->b, 0xbad00u + (n)); } } while (0)

#include "common.inc"
#define radv_before_draw before_original
#define radv_CmdDraw draw_original
#define radv_CmdDrawIndexed indexed_original
#define radv_emit_dispatch_packets dispatch_original
#include "paths.inc"
#undef radv_before_draw
#undef radv_CmdDraw
#undef radv_CmdDrawIndexed
#undef radv_emit_dispatch_packets
#define RADV_PS5 1
#include "paths.inc"

static unsigned draws, grids, original_publications, packed_publications;
static void compare(struct radv_device *dev, struct radv_cmd_state state, unsigned mode, uint32_t first,
                    const struct radv_shader *shader, const struct radv_dispatch_info *dispatch)
{
   uint32_t words[2][64] = {{0}};
   struct ac_cmdbuf b[2] = {{3, 60, 60, words[0], 0}, {3, 60, 60, words[1], 0}};
   struct radv_cmd_stream cs[2] = {{&b[0]}, {&b[1]}};
   struct radv_cmd_buffer c[2] = {0};
   for (unsigned i = 0; i < 2; ++i) {
      c[i].state = state;
      c[i].cs = &cs[i];
      c[i].device = dev;
      c[i].upload.upload_bo = UINT64_C(0x2345678000);
      c[i].qf = mode & 1;
      c[i].gs = (mode & 8) != 0;
      if (dispatch) {
         if (i) radv_emit_dispatch_packets(&c[i], shader, dispatch);
         else dispatch_original(&c[i], shader, dispatch);
      } else {
         unsigned count = mode & 2 ? 0 : 19, instances = mode & 4 ? 0 : 7;
         if (mode & 1) {
            if (i) radv_CmdDrawIndexed(&c[i], count, instances, first, -42, 25);
            else indexed_original(&c[i], count, instances, first, -42, 25);
         } else {
            if (i) radv_CmdDraw(&c[i], count, instances, first, 25);
            else draw_original(&c[i], count, instances, first, 25);
         }
      }
   }
   assert(b[0].cdw == b[1].cdw && !memcmp(words[0], words[1], sizeof(words[0])));
   assert(!memcmp(&c[0].state, &c[1].state, sizeof(state)) && c[0].actions == c[1].actions);
   assert(b[1].publications <= b[0].publications);
   if (!dispatch && !state.render.view_mask && mode < 2) assert(b[1].publications == 1);
   if (dispatch && !dispatch->indirect_va && !dispatch->unaligned &&
       (!shader->grid || dev->physical.load_grid_size_from_user_sgpr) &&
       (!mode || (!state.cond_render.enabled && !dev->physical.info.has_async_compute_threadgroup_bug)))
      assert(b[1].publications == 1);
   original_publications += b[0].publications;
   packed_publications += b[1].publications;
   if (dispatch) ++grids;
   else ++draws;
}
int main(void)
{
   struct radv_device dev = {.zero_bo = UINT64_C(0x1fe0001000), .dispatch_initiator = 0x41};
   for (unsigned mask = 0; mask < 1024; ++mask) {
      struct radv_cmd_state s = {0};
      dev.physical.info.gfx_level = mask & 256 ? GFX12 : GFX10_3;
      dev.sqtt.bo = mask & 32;
      dev.physical.info.has_zero_index_buffer_bug = mask & 128;
      s.vtx_base_sgpr = 0xb200;
      s.uses_drawid = mask & 1;
      s.uses_baseinstance = mask & 2;
      s.vtx_emit_num = 1 + s.uses_drawid + s.uses_baseinstance;
      s.last_num_instances = mask & 4 ? 7 : UINT32_MAX;
      s.last_first_instance = mask & 8 ? 25 : 0;
      s.last_vertex_offset_valid = mask & 16;
      s.last_drawid = mask & 512 ? 13 : 0;
      s.cond_render.enabled = mask & 64;
      s.dirty = s.flush_bits = 1;
      s.index_buffer.va = UINT64_C(0x13fffffffc);
      s.index_buffer.max_index_count = 18;
      for (unsigned type = 0; type < 3; ++type) {
         s.index_buffer.index_type = type;
         for (unsigned j = 0; j < 4; ++j) {
            uint32_t first = (uint32_t[]){0, 17, 18, UINT32_MAX}[j];
            s.render.view_mask = j == 0 ? 5 : 0;
            s.last_vertex_offset = j == 3 ? 42u : first;
            compare(&dev, s, 0, first, NULL, NULL);
            s.last_vertex_offset = j == 3 ? 42u : (uint32_t)-42;
            compare(&dev, s, 1, first, NULL, NULL);
         }
      }
      for (unsigned mode = 2; mode < 10; ++mode) compare(&dev, s, mode, 5, NULL, NULL);
      struct radv_shader shader = {.info = {.wave_size = mask & 4 ? 32 : 64, .cs = {{8, 4, 2}}},
                                   .grid = mask & 2 ? 0xb900 : 0};
      dev.physical.load_grid_size_from_user_sgpr = mask & 1;
      dev.physical.info.has_async_compute_threadgroup_bug = mask & 8;
      dev.physical.info.has_async_compute_align32_bug = mask & 16;
      struct radv_dispatch_info d = {.blocks = {23, 35, 7}, .unaligned = mask & 128,
                                     .ordered = mask & 512};
      for (unsigned offset = 0; offset < 8; ++offset) {
         d.offsets[0] = offset & 1 ? 16 : 0;
         d.offsets[1] = offset & 2 ? 8 : 0;
         d.offsets[2] = offset & 4 ? 4 : 0;
         for (unsigned q = 0; q < 2; ++q) compare(&dev, s, q, 0, &shader, &d);
      }
      d.indirect_va = UINT64_C(0x1200000004);
      for (unsigned q = 0; q < 2; ++q) compare(&dev, s, q, 0, &shader, &d);
   }
   assert(packed_publications < original_publications);
   printf("RADV PM4 matched %u draws and %u dispatches, cursor writes %u -> %u\n",
          draws, grids, original_publications, packed_publications);
   return 0;
}
