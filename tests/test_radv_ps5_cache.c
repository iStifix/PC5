/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "compiler/shader_enums.h"
#include "util/blob.h"
#include "util/mesa-blake3.h"
#include "vulkan/vulkan_core.h"

#define GFX9 9
#define RADV_BINARY_TYPE_LEGACY 0
#define RADV_BINARY_TYPE_RTLD 1
#define RADV_SHADER_TYPE_DEFAULT 0
#define RADV_SHADER_TYPE_GS_COPY 1
#define mesa_to_vk_shader_stage(stage) (1u << (stage))
struct ac_shader_debug_info { unsigned pc; };
struct amd_stats { unsigned count; };
struct radv_ray_tracing_stage_info { unsigned mask; };
struct radv_serialized_shader_arena_block;
struct radv_pipeline_cache_object;
struct vk_pipeline_cache_object_ops { unsigned id; };
static const struct vk_pipeline_cache_object_ops radv_shader_ops = {1};
struct vk_pipeline_cache_object {
   const struct vk_pipeline_cache_object_ops *ops;
   unsigned refs, data_size;
};
struct vk_device { unsigned alloc; };
struct vk_pipeline_cache {
   struct { struct vk_device *device; } base;
   struct radv_pipeline_cache_object *entry;
};
struct hardware { int gfx_level; };
struct radv_compiler_info { struct hardware *ac; };
struct radv_device {
   struct vk_device vk;
   struct radv_compiler_info compiler_info;
   struct vk_pipeline_cache *mem_cache;
};
struct radv_shader_info { mesa_shader_stage stage; unsigned wave_size, type; bool is_ngg; };
struct radv_shader_binary { unsigned type, config; struct radv_shader_info info; unsigned total_size; };
struct radv_shader_binary_legacy {
   struct radv_shader_binary base;
   uint32_t code_size, exec_size, ir_size, disasm_size, stats_size, debug_info_size;
   uint8_t data[0];
};
struct radv_shader_debug_info {
   char *spirv, *nir_string, *args_string, *ir_string, *disasm_string;
   void *statistics, *debug_info;
   unsigned spirv_size, debug_info_count;
};
struct arena { unsigned bo; };
struct allocation { struct arena *arena; unsigned offset; };
struct radv_shader {
   struct vk_pipeline_cache_object base;
   struct radv_shader_info info;
   struct radv_shader_debug_info dbg;
   blake3_hash hash;
   unsigned code_size, exec_size, bo, va, config, max_waves;
   bool has_replay_alloc;
   struct allocation *alloc;
   void *code;
};
struct radv_pipeline {
   struct radv_shader *shaders[MESA_VULKAN_SHADER_STAGES], *gs_copy_shader;
   struct vk_pipeline_cache_object *cache_object;
};
struct radv_graphics_pipeline { struct radv_pipeline base; VkShaderStageFlags active_stages; };
struct radv_compute_pipeline { struct radv_pipeline base; };

static struct hardware gpu = {10};
static struct radv_device device = {.compiler_info.ac = &gpu};
static struct vk_pipeline_cache cache = {.base.device = &device.vk};
static struct radv_shader *lookup[2];
static unsigned uploads, frees, allocations, lookups, misses, hits;
static bool fail_code;
static uint8_t mapped[64];
static blake3_hash key;

static void *test_calloc(size_t n, size_t size)
{
   if (fail_code && n == sizeof(mapped) && size == 1)
      return NULL;
   return calloc(n, size);
}

static struct allocation *test_alloc(unsigned size)
{
   static struct arena arena;
   static struct allocation block = {&arena, 0};
   assert(size == sizeof(mapped));
   uploads++;
   return &block;
}

static struct radv_shader *radv_shader_ref(struct radv_shader *shader)
{
   assert(shader->base.refs);
   shader->base.refs++;
   return shader;
}

static void radv_shader_unref(struct radv_device *d, struct radv_shader *shader)
{
   assert(shader->base.refs);
   if (--shader->base.refs)
      return;
   if (shader->alloc)
      frees++;
   free(shader->code);
   free(shader->dbg.spirv);
   free(shader->dbg.nir_string);
   free(shader->dbg.args_string);
   free(shader->dbg.ir_string);
   free(shader->dbg.disasm_string);
   free(shader->dbg.debug_info);
   free(shader->dbg.statistics);
   free(shader);
}

#define calloc test_calloc
#define simple_mtx_init(...) ((void)0)
#define _mesa_blake3_compute(...) ((void)0)
#define radv_get_max_waves(...) 1
#define radv_replay_shader_arena_block(...) NULL
#define radv_alloc_shader_memory(d, size, ...) test_alloc(size)
#define radv_buffer_get_va(bo) 0
#define radv_precompute_registers(...) ((void)0)
#define vk_pipeline_cache_object_init(d, obj, operations, ...) \
   (*(obj) = (struct vk_pipeline_cache_object){.ops = operations, .refs = 1})
#define vk_pipeline_cache_object_finish(obj) ((void)0)
#define vk_alloc(a, size, ...) (allocations++, malloc(size))
#define vk_free(a, p) free(p)
#define radv_report_pso_cache_stats(d, p, hit) ((hit) ? hits++ : misses++)
#define radv_pipeline_cache_object_search(d, c, p, found) (*(found) = true, (c)->entry)
#define vk_pipeline_cache_invalidate_object(c, o) do { (c)->entry = NULL; } while (0)

static struct vk_pipeline_cache_object *vk_pipeline_cache_lookup_object(
   struct vk_pipeline_cache *c, const uint8_t *hash, size_t size,
   const struct vk_pipeline_cache_object_ops *ops, bool *found)
{
   assert(hash && size == sizeof(key) && hash[0] < 2);
   lookups++;
   struct radv_shader *shader = lookup[hash[0]];
   return shader ? &radv_shader_ref(shader)->base : NULL;
}

static void vk_pipeline_cache_object_unref(struct vk_device *d, struct vk_pipeline_cache_object *o);
#include "cache.inc"
#undef calloc

static void vk_pipeline_cache_object_unref(struct vk_device *d, struct vk_pipeline_cache_object *o)
{
   assert(o->refs);
   if (!--o->refs)
      radv_pipeline_cache_object_destroy(d, o);
}

static struct radv_shader *read_shader(void *data, size_t size, size_t key_size)
{
   struct blob_reader b;
   blob_reader_init(&b, data, size);
   return radv_shader_deserialize(&device, key, key_size, &b);
}

static void test_binary(void)
{
   struct {
      struct radv_shader_binary_legacy header;
      uint8_t data[sizeof(mapped)];
      unsigned spirv_size;
      char debug[8];
   } entry = {0};
   struct radv_shader_binary_legacy *bin = &entry.header;
   bin->code_size = bin->exec_size = sizeof(mapped);
   bin->base.info.wave_size = 32;
   bin->base.info.stage = MESA_SHADER_MESH;
   const unsigned n = bin->base.total_size = sizeof(*bin) + sizeof(mapped);
   for (unsigned i = 0; i < n; i++)
      assert(!read_shader(&entry, i, sizeof(key)));
   assert(!read_shader(&entry, n, 1));
   bin->base.info.stage = MESA_SHADER_NONE;
   assert(!read_shader(&entry, n, sizeof(key)));
   bin->base.info.stage = MESA_SHADER_MESH;
   bin->base.info.wave_size = 0;
   assert(!read_shader(&entry, n, sizeof(key)));
   bin->base.info.wave_size = 32;
   bin->stats_size = UINT32_MAX;
   assert(!read_shader(&entry, n, sizeof(key)));
   bin->stats_size = 0;
   bin->exec_size++;
   assert(!read_shader(&entry, n, sizeof(key)));
   bin->exec_size--;
   entry.spirv_size = UINT32_MAX;
   assert(!read_shader(&entry, sizeof(entry), sizeof(key)));
   entry.spirv_size = 4;
   memcpy(entry.debug, "src!x\0y", sizeof(entry.debug));
   for (unsigned i = n + 1; i < sizeof(entry); i++)
      assert(!read_shader(&entry, i, sizeof(key)));
   assert(!uploads && !frees);
   fail_code = true;
   assert(!read_shader(&entry, n, sizeof(key)));
   assert(uploads == 1 && frees == 1);
   fail_code = false;
   struct radv_shader *s = read_shader(&entry, sizeof(entry), sizeof(key));
   assert(s && s->dbg.spirv_size == 4 && !memcmp(s->dbg.spirv, "src!", 4));
   assert(!strcmp(s->dbg.nir_string, "x") && !strcmp(s->dbg.args_string, "y"));
   radv_shader_unref(&device, s);
   assert(uploads == 2 && frees == 2);
}

static struct radv_pipeline_cache_object *read_pipeline(void *data, size_t size)
{
   struct blob_reader b;
   blob_reader_init(&b, data, size);
   struct vk_pipeline_cache_object *object =
      radv_pipeline_cache_object_deserialize(&cache, key, sizeof(key), &b);
   return (struct radv_pipeline_cache_object *)object;
}

static struct radv_shader shader(mesa_shader_stage stage)
{
   return (struct radv_shader){.base = {&radv_shader_ops, 1, 0}, .info.stage = stage};
}

static void test_pipelines(void)
{
   struct radv_shader task = shader(MESA_SHADER_TASK), mesh = shader(MESA_SHADER_MESH);
   struct radv_shader cs = shader(MESA_SHADER_COMPUTE), vs = shader(MESA_SHADER_VERTEX);
   struct { unsigned count, size; blake3_hash hashes[2]; } record = {2, 0, {{0}, {1}}};
   for (unsigned i = 0; i < sizeof(record); ++i)
      assert(!read_pipeline(&record, i));
   record.count = UINT32_MAX;
   assert(!read_pipeline(&record, sizeof(record)));
   record.count = 2;
   assert(!allocations && !lookups);
   lookup[0] = &task;
   assert(!read_pipeline(&record, sizeof(record)));
   assert(task.base.refs == 1 && lookups == 2);
   lookup[1] = &mesh;
   bool hit;
   struct radv_graphics_pipeline p = {.active_stages = VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_MESH_BIT_EXT};
   p.base.shaders[MESA_SHADER_VERTEX] = &vs;
   record.count = 1;
   size_t one = sizeof(record) - sizeof(blake3_hash);
   cache.entry = read_pipeline(&record, one);
   assert(!radv_graphics_pipeline_cache_search(&device, &cache, &p, &hit));
   assert(!hit && !cache.entry && !p.base.cache_object && !p.base.shaders[MESA_SHADER_TASK]);
   assert(task.base.refs == 1 && p.base.shaders[MESA_SHADER_VERTEX] == &vs && vs.base.refs == 1);
   p.base.shaders[MESA_SHADER_VERTEX] = NULL;
   record.count = 2;
   cache.entry = read_pipeline(&record, sizeof(record));
   assert(radv_graphics_pipeline_cache_search(&device, &cache, &p, &hit));
   assert(hit && p.base.shaders[MESA_SHADER_MESH] == &mesh && p.base.shaders[MESA_SHADER_TASK] == &task);
   radv_shader_unref(&device, &task);
   radv_shader_unref(&device, &mesh);
   vk_pipeline_cache_object_unref(&device.vk, p.base.cache_object);
   struct radv_compute_pipeline c = {0};
   record.count = 1;
   cache.entry = read_pipeline(&record, one);
   assert(!radv_compute_pipeline_cache_search(&device, &cache, &c, &hit));
   assert(!hit && !cache.entry && !c.base.cache_object && !c.base.shaders[MESA_SHADER_COMPUTE]);
   lookup[0] = &cs;
   cache.entry = read_pipeline(&record, one);
   assert(radv_compute_pipeline_cache_search(&device, &cache, &c, &hit));
   assert(hit && c.base.shaders[MESA_SHADER_COMPUTE] == &cs);
   radv_shader_unref(&device, &cs);
   vk_pipeline_cache_object_unref(&device.vk, c.base.cache_object);
   assert(hits == 2 && misses == 2 && cs.base.refs == 1 && mesh.base.refs == 1 && task.base.refs == 1);
}

static void test_stages(void)
{
   struct radv_shader gs = shader(MESA_SHADER_GEOMETRY), copy = shader(MESA_SHADER_VERTEX);
   struct radv_shader tcs = shader(MESA_SHADER_TESS_CTRL), fs = shader(MESA_SHADER_FRAGMENT);
   struct radv_graphics_pipeline p = {.active_stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_GEOMETRY_BIT |
                                                     VK_SHADER_STAGE_FRAGMENT_BIT};
   struct radv_shader *set[] = {&gs, &fs, &copy};
   copy.info.type = RADV_SHADER_TYPE_GS_COPY;
   assert(radv_graphics_shader_set_valid(&device, &p, set, 3));
   assert(!radv_graphics_shader_set_valid(&device, &p, set, 2));
   assert(!radv_graphics_shader_set_valid(&device, &p, set + 1, 2));
   gs.info.is_ngg = true;
   assert(!radv_graphics_shader_set_valid(&device, &p, set, 3));
   assert(radv_graphics_shader_set_valid(&device, &p, set, 2));
   struct radv_shader *tess[] = {&tcs, &gs, &fs};
   p.active_stages |= VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT | VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
   assert(radv_graphics_shader_set_valid(&device, &p, tess, 3));
   tess[1] = &tcs;
   assert(!radv_graphics_shader_set_valid(&device, &p, tess, 3));
   tcs.info.stage = MESA_SHADER_NONE;
   assert(!radv_graphics_shader_set_valid(&device, &p, tess, 3));
}

int main(void)
{
   test_binary();
   test_pipelines();
   test_stages();
   puts("RADV pipeline cache, stage linkage and shader upload ownership passed");
   return 0;
}
