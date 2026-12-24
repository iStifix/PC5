#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise RADV RT query packet boundaries against the actual PS5 recording allocator."""
import os
from pathlib import Path
import runpy
import shlex
import subprocess
import sys
import tempfile


def function(src, name):
    i = src.index(name)
    return src[i:src.index("\n}", i) + 2]


def main():
    radv = Path(sys.argv[1]) / "src/amd/vulkan"
    ps5 = radv / "winsys/ps5"
    cs = (ps5 / "radv_ps5_cs.c").read_text()
    ws = (ps5 / "radv_ps5_winsys.h").read_text()
    heap = runpy.run_path(str(Path(__file__).with_name("test_radv_ps5_recording.py")))["FIXTURE"]
    heap = heap[:heap.index("static void grow(")]
    initial = cs.index("#define RADV_PS5_CS_INITIAL_DW")
    start = cs.index("unsigned radv_ps5_cs_pressure;")
    recording = [
        ws[ws.index("struct radv_ps5_cs_chunk {"):ws.index("/* Pressure sampled by")],
        cs[initial:cs.index("/* The most words", initial)],
        cs[start:cs.index("static enum radeon_bo_domain", start)],
        function(cs, "static void\nradv_ps5_cs_grow("),
        function(cs, "static void\nradv_ps5_cs_reset("),
    ]
    source = "\n".join([
        heap.replace("@SOURCE@", "\n".join(recording)), HARNESS,
        function((radv / "radv_cs.h").read_text(), "static inline unsigned\nradeon_check_space("),
        function((radv / "../common/ac_cmdbuf_cp.c").read_text(), "void\nac_emit_cp_copy_data("),
        function((radv / "radv_query.c").read_text(),
                 "VKAPI_ATTR void VKAPI_CALL\nradv_CmdWriteAccelerationStructuresPropertiesKHR("),
        TESTS,
    ])
    with tempfile.TemporaryDirectory(prefix="pc5-rt-query-") as tmp:
        exe = Path(tmp) / "test"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", "-x", "c", "-", "-o", exe],
                       input=source, text=True, check=True, timeout=20)
        proc = subprocess.run([exe], text=True, stderr=subprocess.PIPE, timeout=10)
        if proc.returncode:
            sys.exit(proc.stderr or f"query test exited with {proc.returncode}")


HARNESS = r"""
#include <stddef.h>
#define RADV_PS5 1
#define VKAPI_ATTR
#define VKAPI_CALL
#define ASSERTED
#define unlikely(x) (x)
#define VK_FROM_HANDLE(type, name, handle) struct type *name = (handle)
#define UNREACHABLE(s) abort()
#define PC5_WS(ws, op) ((void)(ws), radv_ps5_##op)
struct radv_device { struct radeon_winsys *ws; };
struct radv_cmd_stream { struct ac_cmdbuf *b; };
struct radv_cmd_buffer { struct radv_cmd_stream *cs; VkResult vk; struct radv_device device; };
struct radv_query_pool { uint64_t bo; uint32_t stride; };
struct radv_accel_struct_header { uint64_t compacted_size, serialization_size, instance_count, size; };
struct vk_acceleration_structure { uint64_t va; };
typedef struct radv_cmd_buffer *VkCommandBuffer;
typedef struct radv_query_pool *VkQueryPool;
typedef struct vk_acceleration_structure *VkAccelerationStructureKHR;
typedef enum {
    VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR,
    VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_SIZE_KHR,
    VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_BOTTOM_LEVEL_POINTERS_KHR,
    VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SIZE_KHR
} VkQueryType;
static unsigned flushed, bound, emitted;
#define radv_cmd_buffer_device(cmd) (&(cmd)->device)
#define vk_command_buffer_set_error(obj, result) (*(obj) = (result))
#define radv_buffer_get_va(bo) (bo)
#define radv_cs_add_buffer(ws, b, bo) (++bound)
#define radv_emit_cache_flush(cmd) (++flushed)
#define vk_acceleration_structure_get_va(obj) ((obj)->va)
enum ac_cp_copy_data_flags { AC_CP_COPY_DATA_WR_CONFIRM=1, AC_CP_COPY_DATA_COUNT_SEL=2, AC_CP_COPY_DATA_ENGINE_PFP=4 };
enum { COPY_DATA_SRC_MEM=1, COPY_DATA_DST_MEM=2, COPY_DATA_REG=3, COPY_DATA_WR_CONFIRM=16,
       COPY_DATA_COUNT_SEL=32, COPY_DATA_ENGINE_PFP=64, PKT3_COPY_DATA=256 };
#define COPY_DATA_SRC_SEL(x) (x)
#define COPY_DATA_DST_SEL(x) ((x)<<2)
#define PKT3(op,count,pred) ((op) | (count) | (pred))
#define ac_cmdbuf_begin(cs) assert((cs)->cdw + 6 <= (cs)->reserved_dw && (cs)->cdw + 6 <= (cs)->max_dw)
#define ac_cmdbuf_emit(dw) (cs->buf[cs->cdw++] = (dw))
#define ac_cmdbuf_end() (++emitted)
"""

TESTS = r"""
enum { N = 24000 };
static struct vk_acceleration_structure objects[N];
static VkAccelerationStructureKHR handles[N];
static void check(uint32_t count, VkQueryType type, unsigned tail, unsigned fail)
{
    no_libc = true;
    available = MAX_DW * 4;
    struct radv_ps5_cs *cs = create();
    struct radv_cmd_stream stream = {&cs->base};
    struct radv_cmd_buffer cmd = {.cs = &stream};
    struct radv_query_pool pool = {UINT64_C(0xab12340000), 64};
    const unsigned first = 0x5000000;
    uint64_t dst = pool.bo + (uint64_t)pool.stride * first;
    const unsigned start = MIN_DW - tail;
    cs->base.cdw = cs->base.reserved_dw = start;
    if (fail == 1) available = 0;
    if (fail == 2) refuse_slot = true;
    if (fail == 3) cs->status = VK_ERROR_OUT_OF_HOST_MEMORY;
    flushed = bound = emitted = 0;
    radv_CmdWriteAccelerationStructuresPropertiesKHR(&cmd, count, handles, type, &pool, first);
    assert(flushed == 1 && bound == 1);
    if (fail) {
        assert(cmd.vk == VK_ERROR_OUT_OF_HOST_MEMORY && cs->status == cmd.vk);
        assert(emitted == (fail == 3 ? 0 : tail / 6));
    } else {
        assert(!cmd.vk && !cs->status && emitted == count);
        unsigned i = 0;
        for (unsigned k = 0; k <= cs->chunks.n; ++k) {
            const bool last = k == cs->chunks.n;
            uint32_t *w = last ? cs->base.buf : cs->chunks.data[k].words;
            unsigned n = last ? cs->base.cdw : cs->chunks.data[k].cdw;
            for (unsigned d = k ? 0 : start; d < n; d += 6) {
                assert(d + 6 <= n && i < count && w[d] == PKT3(PKT3_COPY_DATA, 4, false));
                assert(w[d+1] == (COPY_DATA_SRC_SEL(1) | COPY_DATA_DST_SEL(2) | 16 | 32));
                assert((w[d+2] | (uint64_t)w[d+3] << 32) == objects[i].va + 8 * type);
                assert((w[d+4] | (uint64_t)w[d+5] << 32) == dst);
                dst += pool.stride;
                ++i;
            }
        }
        assert(i == count);
    }
    refuse_slot = false;
    reset(cs, 1);
    radv_ps5_cs_destroy(&cs->base);
    radv_ps5_recording_pressure(0);
}
int main(void)
{
    for (unsigned i = 0; i < N; ++i) {
        objects[i].va = UINT64_C(0x432100000) + 4096u * i;
        handles[i] = &objects[i];
    }
    for (unsigned q = 0; q < 4; ++q) {
        check(0, q, MIN_DW, 0);
        check(1, q, 6, 0);
        check(N, q, 5, 0);
        check(N, q, MIN_DW, 0);
        check(N, q, MIN_DW, 1);
        check(N, q, 5, 2);
        check(1, q, MIN_DW, 3);
    }
    puts("RADV RT queries passed all four types, complete packets, 64-bit offsets and grow/metadata/stream failures");
}
"""

if __name__ == "__main__":
    main()
