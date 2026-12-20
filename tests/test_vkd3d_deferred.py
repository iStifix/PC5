#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host test for VKD3D-Proton's deferred DXR collection linker.

    python3 tests/test_vkd3d_deferred.py .build/vkd3d-proton-source
"""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


# Only the fields used by the two extracted routines. Use fixed-capacity
# outputs and borrowed ASCII strings so this needs no Vulkan or Wine SDK.
FIXTURE = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define VKD3D_UNUSED
#define vkd3d_strdup(s) (s)
#define vkd3d_wstrdup(s) (s)
#define vkd3d_array_reserve(array, capacity, count, size) ((count) <= *(capacity))
#define d3d12_root_signature_inc_ref(rs) (++*(rs))
#define FIXME(...) (++warnings)
static unsigned warnings;
typedef const char *LPCWSTR;
typedef int HRESULT;
typedef struct { LPCWSTR Name, ExportToRename; } D3D12_EXPORT_DESC;
typedef struct { LPCWSTR HitGroupExport; } D3D12_HIT_GROUP_DESC;
enum { S_OK, E_OUTOFMEMORY, VKD3D_SHADER_SUBOBJECT_KIND_LOCAL_ROOT_SIGNATURE,
       VKD3D_SHADER_SUBOBJECT_KIND_GLOBAL_ROOT_SIGNATURE, VKD3D_ASSOCIATION_PRIORITY_EXPLICIT,
       VKD3D_ASSOCIATION_PRIORITY_DXIL_SUBOBJECT_ASSIGNMENT_EXPLICIT,
       VKD3D_ASSOCIATION_PRIORITY_INHERITED_COLLECTION };
struct vkd3d_shader_library_entry_point {
    LPCWSTR plain_entry_point, mangled_entry_point;
    unsigned identifier, stage_index, pipeline_variant_index;
    const char *real_entry_point, *debug_entry_point;
};
struct vkd3d_shader_library_subobject { LPCWSTR name; bool borrowed_payloads; };
struct d3d12_state_object_association { int kind, priority; int *root_signature; };
struct d3d12_rt_state_object_pipeline_data {
    struct vkd3d_shader_library_entry_point entry_points[4];
    const char *dxil_libraries[4];
    const D3D12_HIT_GROUP_DESC *hit_groups[4];
    struct vkd3d_shader_library_subobject subobjects[4];
    struct d3d12_state_object_association associations[4];
    size_t entry_points_size, dxil_libraries_size, hit_groups_size, subobjects_size, associations_size;
    size_t entry_points_count, dxil_libraries_count, hit_groups_count, subobjects_count, associations_count;
};
static bool vkd3d_export_strequal(LPCWSTR a, LPCWSTR b)
{
    return a && b && !strcmp(a, b);
}
"""

TEST = r"""
int main(void)
{
    const D3D12_HIT_GROUP_DESC hit[] = { {"hitA"}, {"hitB"}, {"hitC"} };
    struct d3d12_rt_state_object_pipeline_data src = {
        .entry_points = {{.plain_entry_point="A"}, {.plain_entry_point="B", .identifier=1},
                         {.plain_entry_point="C", .mangled_entry_point="?C", .identifier=2}},
        .dxil_libraries = {"libA", "libB", "libC"},
        .hit_groups = {&hit[0], &hit[1], &hit[2]},
        .subobjects = {{.name="sA"}, {.name="sB"}, {.name="sC"}},
        .entry_points_count=3, .dxil_libraries_count=3, .hit_groups_count=3, .subobjects_count=3
    };
    const struct d3d12_rt_state_object_pipeline_data empty = {
        .entry_points_size=4, .dxil_libraries_size=4, .hit_groups_size=4, .subobjects_size=4
    };
    struct d3d12_rt_state_object_pipeline_data dst = empty;
    const D3D12_EXPORT_DESC mixed[] = {{"hitC", NULL}, {"renamed", "?C"}, {"sB", NULL}, {"A", NULL}};
    const D3D12_EXPORT_DESC one[] = {{"B", NULL}};

    /* Each match is at a different index in the requested list. */
    assert(!d3d12_state_object_add_collection_deferred(&src, &dst, mixed, 4));
    assert(dst.entry_points_count == 2 && dst.dxil_libraries_count == 2);
    assert(!strcmp(dst.entry_points[0].plain_entry_point, "A"));
    assert(!strcmp(dst.entry_points[1].plain_entry_point, "renamed"));
    assert(dst.entry_points[1].identifier == 1 && dst.entry_points[1].stage_index == UINT32_MAX);
    assert(!strcmp(dst.dxil_libraries[1], "libC"));
    assert(dst.hit_groups_count == 1 && dst.hit_groups[0] == &hit[2]);
    assert(dst.subobjects_count == 1 && !strcmp(dst.subobjects[0].name, "sB"));
    assert(dst.subobjects[0].borrowed_payloads && !warnings);

    /* A request shorter than any source array. */
    dst = empty;
    assert(!d3d12_state_object_add_collection_deferred(&src, &dst, one, 1));
    assert(dst.entry_points_count == 1 && !strcmp(dst.entry_points[0].plain_entry_point, "B"));
    assert(!dst.hit_groups_count && !dst.subobjects_count);

    /* A zero count exports the entire collection. */
    dst = empty;
    assert(!d3d12_state_object_add_collection_deferred(&src, &dst, NULL, 0));
    assert(dst.entry_points_count == 3 && dst.hit_groups_count == 3 && dst.subobjects_count == 3);
    assert(!strcmp(dst.entry_points[2].mangled_entry_point, "?C"));
    puts("VKD3D deferred DXR collection export matching passed");
    return 0;
}
"""


def function(source, signature):
    text = source.read_text()
    start = text.index(signature)
    return text[start:text.index("\n}", start) + 2]


def main():
    root = Path(sys.argv[1]) / "libs/vkd3d"
    match = function(root / "state_object_common.c", "bool vkd3d_export_equal(")
    link = function(root / "raytracing_pipeline.c", "static HRESULT d3d12_state_object_add_collection_deferred(")
    with tempfile.TemporaryDirectory(prefix="pc5-vkd3d-deferred-") as temp:
        output = Path(temp) / "test"
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", *flags,
                        "-UNDEBUG", "-x", "c", "-", "-o", output],
                       input="\n".join((FIXTURE, match, link, TEST)), text=True, check=True)
        subprocess.run([output], check=True, timeout=10)


if __name__ == "__main__":
    main()
