#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify CPU packet reservations and full indirect GPU counts on PS5."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def function(src, name):
    i = src.index(name)
    return src[i:src.index("\n}", i) + 2]


def main():
    radv = Path(sys.argv[1]) / "src/amd/vulkan"
    src = (radv / "radv_cmd_buffer.c").read_text()
    direct = function(src, "\nradv_before_draw(")
    mesh = function(src, "\nradv_before_taskmesh_draw(")
    assert direct.index("radv_ps5_reserve_draw(cmd_buffer, cs, drawCount, false") < direct.index("radv_emit_all_graphics_states(")
    assert mesh.index("radv_ps5_reserve_draw(cmd_buffer, cs, drawCount, true") < mesh.index("radv_emit_all_graphics_states(")
    assert mesh.index("radv_ps5_reserve_draw(cmd_buffer, ace_cs, drawCount, true") < mesh.index("radv_emit_all_graphics_states(")
    for name in ("radv_emit_indirect_mesh_draw_packets", "radv_emit_mesh_draw_records_packets",
                 "radv_emit_indirect_taskmesh_draw_packets"):
        emitter = function(src, "\n" + name + "(")
        assert "info->count, info->count_va" in emitter
    for name, count in (("radv_CmdDrawMeshTasksIndirect2EXT", "drawCount"),
                        ("radv_CmdDrawMeshTasksIndirectCount2EXT", "maxDrawCount")):
        assert "info.count = pInfo->" + count in function(src, "\n" + name + "(")
    assert "first_draw += draws;" in function(src, "\nradv_task_emu_draw_indirect(")
    for name in ("radv_task_emu_dispatch", "radv_task_emu_draw_chunk"):
        assert "radeon_check_space(" in function(src, "\n" + name + "(")
    source = "\n".join((
        HARNESS,
        function((radv / "radv_cs.h").read_text(), "static inline unsigned\nradeon_check_space("),
        function(src, "ALWAYS_INLINE static bool\nradv_ps5_reserve_draw("),
        TESTS,
    ))
    with tempfile.TemporaryDirectory(prefix="pc5-multidraw-") as tmp:
        exe = Path(tmp) / "test"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", "-x", "c", "-", "-o", exe],
                       input=source, text=True, check=True, timeout=20)
        subprocess.run([exe], check=True, timeout=10)


HARNESS = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#define ALWAYS_INLINE inline
#define unlikely(x) (x)
#define MAX2(a,b) ((a) > (b) ? (a) : (b))
#define PC5_WS(ws, op) ((void)(ws), op)
#define radv_cmd_buffer_device(cmd) (&(cmd)->device)
#define radv_ps5_cs(b) (b)
#define vk_command_buffer_set_error(dst,err) (*(dst) = (err))
enum { VK_SUCCESS, VK_ERROR_OUT_OF_HOST_MEMORY = -1, VK_ERROR_FEATURE_NOT_PRESENT = -8, INITIAL = 20480 };
struct radeon_winsys;
struct ac_cmdbuf { unsigned cdw, max_dw, reserved_dw; int status; };
struct radv_cmd_stream { struct ac_cmdbuf *b; };
struct radv_cmd_buffer { int vk; struct { struct radeon_winsys *ws; } device; };
static unsigned grows, request;
static bool refused;
static void cs_grow(struct ac_cmdbuf *b, unsigned needed)
{
    assert(needed <= UINT32_MAX - 16u && needed > b->max_dw - b->cdw);
    ++grows;
    request = needed;
    b->cdw = 0;
    if (refused) {
        b->status = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    b->max_dw = MAX2(needed + 16, INITIAL);
    b->reserved_dw = 0;
}
"""

TESTS = r"""
static void check(unsigned count, bool mesh, unsigned tail, bool fail)
{
    struct ac_cmdbuf b = {INITIAL - tail, INITIAL, INITIAL - tail, VK_SUCCESS};
    struct radv_cmd_stream stream = {&b};
    struct radv_cmd_buffer cmd = {0};
    const uint64_t need = mesh ? 4096 : 3968 + (uint64_t)count * 128;
    unsigned end = 0;
    request = grows = 0;
    refused = fail;
    bool ok = radv_ps5_reserve_draw(&cmd, &stream, count, mesh, &end);
    if (need + 16 > UINT32_MAX) {
        assert(!ok && cmd.vk == VK_ERROR_OUT_OF_HOST_MEMORY && !grows);
    } else if (need > tail && fail) {
        assert(!ok && cmd.vk == VK_ERROR_OUT_OF_HOST_MEMORY && b.status == cmd.vk);
        assert(grows == 1 && request == need && b.max_dw == INITIAL);
    } else {
        assert(ok && !cmd.vk && !b.status && b.cdw + need == end && end <= b.max_dw);
        assert(b.reserved_dw == end && grows == (need > tail));
        assert(!grows || request == need);
    }
}
int main(void)
{
    const unsigned limit = (UINT32_MAX - 16u - 3968u) / 128u;
    const unsigned cases[] = {1, 2, 128, 129, 130, 2048, 65536, limit, limit + 1, 1u << 25, UINT32_MAX};
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        const unsigned count = cases[i];
        check(count, false, INITIAL, false);
        check(count, false, 0, false);
        check(count, true, 4096, true);
        check(count, true, 0, false);
        if (count > 1) {
            check(count, false, 4095, true);
            check(count, true, 4095, true);
        }
    }
    struct ac_cmdbuf b = {0, INITIAL, 0, VK_ERROR_FEATURE_NOT_PRESENT};
    struct radv_cmd_stream stream = {&b};
    struct radv_cmd_buffer cmd = {0};
    unsigned end;
    assert(!radv_ps5_reserve_draw(&cmd, &stream, 2, true, &end));
    assert(cmd.vk == VK_ERROR_FEATURE_NOT_PRESENT);
    puts("RADV multi-draw passed direct size limits, grow refusals, mesh count through UINT32_MAX and stream errors");
}
"""

if __name__ == "__main__":
    main()
