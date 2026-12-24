/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "limits.inc"

_Static_assert(MAX_SETS == 32 && MAX_BIND_POINTS == 3, "slot mask or domain layout changed");
#define ALWAYS_INLINE inline
#define VKAPI_ATTR
#define VKAPI_CALL
#define VK_FROM_HANDLE(type, var, handle) struct type *var = (handle)
enum {
   VK_PIPELINE_BIND_POINT_GRAPHICS, VK_PIPELINE_BIND_POINT_COMPUTE,
   VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR = 1000165000,
   VK_STRUCTURE_TYPE_SET_DESCRIPTOR_BUFFER_OFFSETS_INFO_EXT = 1,
   RADV_GRAPHICS_STAGE_BITS = 1, VK_SHADER_STAGE_COMPUTE_BIT = 32, RADV_RT_STAGE_BITS = 256,
   RADV_META_SAVE_DESCRIPTOR_BUFFER_ADDR0 = 1,
   RADV_META_SAVE_GRAPHICS_DESCRIPTORS = 2, RADV_META_SAVE_COMPUTE_DESCRIPTORS = 4,
};
typedef unsigned VkPipelineBindPoint;
typedef uint64_t VkPipelineLayout, VkDeviceSize;
typedef struct radv_cmd_buffer *VkCommandBuffer;
typedef struct { uint64_t address; } VkDescriptorBufferBindingInfoEXT;
typedef struct {
   uint32_t sType, stageFlags, firstSet, setCount;
   VkPipelineLayout layout;
   const uint32_t *pBufferIndices;
   const VkDeviceSize *pOffsets;
} VkSetDescriptorBufferOffsetsInfoEXT;
struct radv_descriptor_set { struct { uint64_t va; } header; };
struct radv_descriptor_state {
   struct radv_descriptor_set *sets[MAX_SETS];
   uint32_t dirty, valid, dynamic_offset_count;
   bool dirty_dynamic;
   uint64_t descriptor_buffers[MAX_SETS], indirect_descriptor_sets_va;
   uint8_t dirty_heaps, valid_heaps;
};
struct saved {
   unsigned flags;
   uint64_t old_descriptor_buffer_addr0;
   struct {
      struct radv_descriptor_set *old_descriptor_set0;
      bool old_descriptor_set0_valid;
      uint64_t old_descriptor_buffer0;
      uint8_t old_descriptor_heaps_dirty;
   } graphics_descriptors, compute_descriptors;
};
struct radv_cmd_buffer {
   struct radv_descriptor_state descriptors[MAX_BIND_POINTS];
   uint64_t descriptor_buffers[MAX_SETS];
   struct { uint64_t upload_bo; } upload;
   uint32_t table[MAX_SETS], uploads;
};
static unsigned util_last_bit(uint32_t v) { return v ? 32u - __builtin_clz(v) : 0; }
static uint64_t radv_buffer_get_va(uint64_t bo) { return bo; }
static bool radv_cmd_buffer_upload_alloc(VkCommandBuffer cb, unsigned bytes, uint32_t *off, void **ptr)
{
   assert(bytes <= sizeof(cb->table));
   *ptr = cb->table;
   *off = 0;
   ++cb->uploads;
   return true;
}
#include "common.inc"
/* Build the same setter and restore blocks twice, with the PS5 changes
 * disabled and enabled, and feed them identical commands. */
#define radv_set_descriptor_buffer_offsets baseline_offsets
#define restore baseline_restore
#include "slots.inc"
#undef restore
#undef radv_set_descriptor_buffer_offsets
#define RADV_PS5 1
#include "slots.inc"
#include "entries.inc"

static const VkPipelineBindPoint domains[] = {VK_PIPELINE_BIND_POINT_GRAPHICS,
   VK_PIPELINE_BIND_POINT_COMPUTE, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR};

static void bind_one(VkCommandBuffer cb, VkPipelineBindPoint bp, uint32_t slot, uint64_t offset)
{
   radv_CmdSetDescriptorBufferOffsetsEXT(cb, bp, 1, slot, 1, &(uint32_t){0}, &offset);
}

static void check_slot_sources(void)
{
   struct radv_cmd_buffer cb = {0};
   const VkDescriptorBufferBindingInfoEXT bases[] = {{0x100000000ull}, {0x200000000ull}};
   uint32_t index = 1;
   uint64_t offset = 16;
   VkSetDescriptorBufferOffsetsInfoEXT info = {
      .stageFlags = RADV_GRAPHICS_STAGE_BITS | VK_SHADER_STAGE_COMPUTE_BIT | RADV_RT_STAGE_BITS,
      .firstSet = 31, .setCount = 1, .pBufferIndices = &index, .pOffsets = &offset,
   };
   const uint32_t bit = 1u << 31;
   radv_CmdBindDescriptorBuffersEXT(&cb, 2, bases);
   radv_CmdSetDescriptorBufferOffsets2EXT(&cb, &info);
   for (unsigned i = 0; i < MAX_BIND_POINTS; ++i) {
      struct radv_descriptor_state *s = &cb.descriptors[i];
      assert(s->valid == bit && s->dirty == bit);
      assert(radv_descriptor_get_va(s, 31) == bases[1].address + offset);
      s->dirty = 0;
   }
   radv_CmdSetDescriptorBufferOffsets2EXT(&cb, &info);
   for (unsigned i = 0; i < MAX_BIND_POINTS; ++i) {
      struct radv_descriptor_state *s = &cb.descriptors[i];
      VkPipelineBindPoint bp = domains[i];
      assert(!s->dirty);
      /* Same low dword, different buffer. Then the same VA via another base. */
      bind_one(&cb, bp, 31, offset);
      assert(s->dirty == bit && radv_descriptor_get_va(s, 31) == bases[0].address + offset);
      s->dirty = 0;
      radv_CmdBindDescriptorBuffersEXT(&cb, 1, &(VkDescriptorBufferBindingInfoEXT){bases[0].address - 16});
      bind_one(&cb, bp, 31, offset + 16);
      assert(!s->dirty);
      radv_CmdBindDescriptorBuffersEXT(&cb, 2, bases);
      /* A regular or push descriptor hides the previous buffer address. */
      struct radv_descriptor_set set = {.header.va = 0xf000};
      radv_set_descriptor_set(&cb, bp, &set, 31);
      s->dirty = 0;
      bind_one(&cb, bp, 31, offset);
      assert(!s->sets[31] && s->dirty == bit);
      s->dirty = 0;
      s->valid_heaps = 3;
      s->dynamic_offset_count = 1;
      radv_mark_descriptors_dirty(&cb, bp);
      bind_one(&cb, bp, 31, offset);
      assert(s->dirty == bit && s->dirty_heaps == 3 && s->dirty_dynamic);
   }
   reset(&cb);
   bind_one(&cb, domains[0], 31, offset);
   assert(cb.descriptors[0].dirty == bit && !cb.descriptors[1].dirty && !cb.descriptors[2].dirty);
   /* A zero-initialized address alone cannot establish validity. */
   cb.descriptor_buffers[0] = 0;
   bind_one(&cb, domains[1], 0, 0);
   assert(cb.descriptors[1].dirty == 1 && cb.descriptors[1].valid == 1);
}

static void check_meta(unsigned domain, bool baseline)
{
   struct radv_cmd_buffer cb = {0};
   struct radv_descriptor_state *s = &cb.descriptors[domain];
   struct saved saved = {.flags = RADV_META_SAVE_DESCRIPTOR_BUFFER_ADDR0 |
      (domain ? RADV_META_SAVE_COMPUTE_DESCRIPTORS : RADV_META_SAVE_GRAPHICS_DESCRIPTORS)};
   struct radv_descriptor_set set = {.header.va = 0x3000};
   void (*end)(VkCommandBuffer, struct saved *) = baseline ? baseline_restore : restore;
   cb.descriptor_buffers[0] = 0x1000;
   bind_one(&cb, domain, 0, 0);
   reset(&cb);
   for (unsigned source = 0; source < 3; ++source) {
      /* Resolve first use after reset, then restore a valid buffer and a set. */
      if (source == 2) radv_set_descriptor_set(&cb, domain, &set, 0);
      bind_one(&cb, domain, 5, source * 16);
      save(&cb, &saved);
      cb.descriptor_buffers[0] = 0x2000;
      bind_one(&cb, domain, 0, 0);
      assert(radv_descriptor_get_va(s, 0) == 0x2000);
      s->dirty &= ~1u;
      end(&cb, &saved);
      assert(cb.descriptor_buffers[0] == 0x1000 && (s->dirty & (1u << 5)));
      if (!source) {
         assert(!!(s->valid & 1) == baseline);
         if (baseline) return;
         bind_one(&cb, domain, 0, 0);
      }
      assert((s->valid & 1) && (s->dirty & 1));
      assert(s->sets[0] == (source == 2 ? &set : NULL));
      assert(radv_descriptor_get_va(s, 0) == (source == 2 ? 0x3000 : 0x1000));
      s->dirty = 0;
   }
}

static void compare_uploads(void)
{
   struct radv_cmd_buffer old = {0}, now = {0};
   uint32_t indices[MAX_SETS];
   uint64_t offsets[MAX_SETS];
   for (unsigned i = 0; i < MAX_SETS; ++i) {
      old.descriptor_buffers[i] = now.descriptor_buffers[i] = 0x100000000ull + i * 4096;
      indices[i] = (i * 7) % MAX_SETS;
      offsets[i] = i * 16;
   }
   for (unsigned first = 0; first < MAX_SETS; ++first) {
      for (unsigned count = 1; count <= MAX_SETS - first; ++count) {
         reset(&old);
         reset(&now);
         VkSetDescriptorBufferOffsetsInfoEXT info = {
            .firstSet = first, .setCount = count, .pBufferIndices = indices, .pOffsets = offsets,
         };
         const uint32_t range = (UINT32_MAX >> (32 - count)) << first;
         struct radv_descriptor_state *a = &old.descriptors[0], *b = &now.descriptors[0];
         for (unsigned n = 0; n < 16; ++n) {
            if (n == 6) offsets[count - 1] += 16;
            if (n == 12) radv_mark_descriptors_dirty(&now, domains[0]);
            baseline_offsets(&old, &info, domains[0]);
            radv_set_descriptor_buffer_offsets(&now, &info, domains[0]);
            assert(a->valid == range && b->valid == range && a->dirty == range);
            assert(b->dirty == (n == 0 || n == 12 ? range : n == 6 ? 1u << (first + count - 1) : 0u));
            radv_upload_indirect_descriptor_sets(&old, a);
            if (b->dirty) radv_upload_indirect_descriptor_sets(&now, b);
            assert(!memcmp(old.table, now.table, (first + count) * sizeof(uint32_t)));
            a->dirty = b->dirty = 0;
         }
      }
   }
   assert(old.uploads == 8448 && now.uploads == 1584);
   printf("RADV descriptor offsets: 528 ranges, indirect uploads %u -> %u in repeated-bind fixture\n",
          old.uploads, now.uploads);
}

int main(void)
{
   check_slot_sources();
   for (unsigned i = 0; i < 2; ++i) {
      check_meta(i, true);
      check_meta(i, false);
   }
   compare_uploads();
   return 0;
}
