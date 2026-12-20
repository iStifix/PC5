#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the two generated 64-bit Wine Vulkan halves with a mock native driver."""
import os
from pathlib import Path
import re
import shlex
import statistics
import subprocess
import sys
import tempfile

ARRAY_CALLS = {"vkCmdSetDescriptorBufferOffsetsEXT"} | {
    name + suffix for name in ("vkCmdBindVertexBuffers2", "vkCmdSetViewportWithCount", "vkCmdSetScissorWithCount")
    for suffix in ("", "EXT")
}


def part(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]


def benchmark_code(entries, replay):
    """Rebuild the old packed-parameter path from the pinned loader fallbacks."""
    before = []
    names = {"vkCmdDrawIndexed", "vkCmdBindPipeline", "vkCmdBindDescriptorSets",
             "vkCmdBindVertexBuffers", "vkCmdSetCullMode", "vkCmdSetFrontFace",
             "vkCmdSetDepthTestEnable", "vkCmdSetPrimitiveTopology"}
    for entry in entries:
        signature, body = entry.split("\n{\n", 1)
        name = signature.split("(", 1)[0].split()[-1]
        if name not in names:
            continue
        declaration, body = body.split("\n", 1)
        assert declaration == f"    struct {name}_params params;"
        fallback = declaration + "\n" + body.split("#endif\n", 1)[1]
        fallback = re.sub(r"#ifdef _WIN64\n.*?\n#else\n(.*?)\n#endif", r"\1", fallback, flags=re.S)
        assert f"UNIX_CALL({name}," in fallback and "record->" not in fallback, name
        before.append(signature.replace(name + "(", "old_" + name + "(") + "\n{\n" + fallback)
    assert len(before) == len(names)
    # The old Unix path redispatched all scalar commands after preflight.
    first = replay.rindex("        case unix_vkCmdSetScissor:")
    start = replay.index("\n        }", first) + len("\n        }")
    end = replay.index("\n        }\n    }\n    /* A tail error", start)
    assert replay[start:end].count("device->p_") == 124
    previous = replay[:start] + """
        default:
            last_index = NULL;
            pw_vk_batch_dispatch_native(record->code, (void *)&record->args, cb);
            break;""" + replay[end:]
    before.append(previous.replace("replay_draws(", "before_replay("))
    return "\n".join(before)


def run_benchmark(work, code, entries, replay):
    source = Path(__file__).with_name("bench_wine_vk_draw.c").read_text()
    start = source.index("static void emit_commands(")
    end = source.index("\n}", start) + 2
    emit = source[start:end]
    old = re.sub(r"\b(vkCmd\w+)\(", r"old_\1(", emit.replace("emit_commands(", "emit_before("))
    (work / "draw.inc").write_text(code + "\n" + benchmark_code(entries, replay))
    (work / "bench.c").write_text(source[:start] + old + "\n" + source[start:])
    binary = work / "bench"
    subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-Wno-unused-function", *shlex.split(os.getenv("CFLAGS", "-O2")),
                    "-DPC5_TRACE=0", "-UNDEBUG", "-pthread", work / "bench.c", "-o", binary],
                   check=True, timeout=30)
    rows = {}
    for line in subprocess.check_output([binary], text=True, timeout=45).splitlines():
        threads, profile, length, old_ns, new_ns = line.split()
        rows.setdefault((threads, profile, length), []).append((float(old_ns), float(new_ns)))
    assert len(rows) == 18
    print("threads workload size before_ns after_ns time_change wins")
    for (threads, profile, length), pairs in rows.items():
        assert len(pairs) == 9
        old_ns, new_ns = map(statistics.median, zip(*pairs))
        label = ("draw", "mixed", "state")[int(profile)]
        wins = sum(b < a for a, b in pairs)
        print(threads, label, length, f"{old_ns:.3f} {new_ns:.3f} {100 * (new_ns / old_ns - 1):+.2f}% {wins}/9")


def main():
    base = Path(sys.argv[1]) / "dlls/winevulkan"
    thunks = (base / "loader_thunks.h").read_text()
    pe = (base / "pw_vk_batch_pe.c").read_text()
    encoder = (base / "pw_vk_draw_pe.h").read_text()
    unix = (base / "pw_vk_batch_unix.c").read_text()
    header = (base / "pw_vk_batch.h").read_text()
    init = part(pe, "static BOOL CALLBACK draw_init(", "NTSTATUS pw_vk_draw_boundary(")
    assert "GetModuleFileName" not in init and "PW_VK_DRAW_PROBE" in init
    body = part(header, "#define PW_VK_DRAW_PROBE", "#endif")
    names = re.findall(r"struct (vkCmd\w+)_params ", body)
    assert len(names) == 136 + len(ARRAY_CALLS) and len(set(names)) == len(names)
    assert ARRAY_CALLS <= set(names) and "#define PW_VK_DRAW_LIST  0x44524c36u" in body
    assert "probe.status == PW_VK_DRAW_LIST" in init and "p->status = PW_VK_DRAW_LIST" in unix
    native = (base / "vulkan_thunks.c").read_text().split("NTSTATUS pw_vk_batch_dispatch_native(")[1]
    direct = re.findall(r"cb->device->p_(vkCmd\w+)\(", native)
    commands = set(re.findall(r"^    unix_(vkCmd\w+),", thunks, re.M))
    assert len(direct) == 311 and set(direct) == commands
    assert set(names).issubset(direct)
    assert "pw_vk_batch_dispatch_native(record->code" not in unix
    original = (base / "vulkan_thunks.c").read_text().split("NTSTATUS pw_vk_batch_dispatch_native(")[0]
    for name in commands | {"vkEndCommandBuffer"}:
        signature = f"thunk64_{name}(void *args)\n{{"
        thunk_body = part(original, signature, "\n}").removeprefix(signature).strip()
        expected = thunk_body.replace("vulkan_command_buffer_from_handle(params->commandBuffer)", "cb")
        branch = native.split("case unix_" + name + ":", 1)[1].split("case unix_", 1)[0]
        if any(field in thunk_body for field in ("params->result =", "conversion_context", "params->stateCommandBuffer")):
            assert " ".join(expected.split()) in " ".join(branch.split()), name
        else:
            assert expected.splitlines()[-1].strip() in branch, name
    assert "vkCmdPipelineBarrier" not in names and "vkCmdBuildAccelerationStructuresKHR" not in names
    # Exercise the staged native branches using the exact generated signatures.
    types = set()
    cases = []
    samples = []
    members = []
    loader = (base / "loader_thunks.c").read_text()
    entries = []
    direct_samples = []
    stubs = []
    functions = []
    for index, name in enumerate(names):
        fields = part(thunks, "struct " + name + "_params\n", "};").split("{", 1)[1]
        fields = [line.strip().replace(" DECLSPEC_ALIGN(8)", "").rstrip(";")
                  for line in fields.splitlines() if line.strip()]
        args = ", ".join(fields)
        values = [re.search(r"(\w+)$", field)[1] for field in fields]
        expected = "cb->device->p_" + name + "(cb->host.command_buffer" + "".join(
            ", params->" + field for field in values[1:]) + ");"
        branch = part(native, "case unix_" + name + ":", "#else").split("#ifdef _WIN64")[1]
        assert expected in " ".join(branch.split()), name
        direct_call = expected.replace("cb->device->", "device->").replace("cb->host.command_buffer", "host")
        assert direct_call in " ".join(unix.split()), name
        scalar = index >= 12 and name not in ARRAY_CALLS
        if scalar:
            assert all("*" not in field for field in fields), name
            types.update(field.split()[0] for field in fields[1:] if field.startswith("Vk"))
            cases.append(f"case unix_{name}:\n{branch}\nreturn STATUS_SUCCESS;")
            samples.append(f"    struct {name}_params p{index} = {{.commandBuffer = x}};\n"
                           f"    assert(!pw_vk_draw_call(unix_{name}, &p{index}));")
        signature = f"void WINAPI {name}("
        if signature in loader:
            entry = part(loader, signature, "\n}") + "\n}"
            if "struct pw_vk_draw_record *record" in entry:
                entries.append(entry)
                if name in ARRAY_CALLS:
                    fallback = entry.split("#endif\n", 1)[1]
                    assert f"pw_vk_draw_boundary(unix_{name}, &params, FALSE);" in fallback, name
                    assert f"#else\n    UNIX_CALL({name}, &params);\n#endif" in fallback, name
                    assert f"#else\n            thunk32_{name}(args);" in native, name
                if scalar:
                    arguments = ", ".join(["x"] + ["0"] * (len(values) - 1))
                    direct_samples.append(f"    {name}({arguments});")
        members.append(f"    void (*p_{name})({args});")
        functions.append(f"    .p_{name} = mock_{name},")
        init = ", ".join("." + field + " = " + field for field in values)
        stubs.append(f"static void mock_{name}({args}) {{\n"
                     f"    struct {name}_params params = {{{init}}};\n"
                     f"    assert(!mock_device(unix_{name}, &params));\n}}")
    assert len(entries) == len(names) and len(direct_samples) == 124
    known = {"VkBuffer", "VkPipeline", "VkPipelineLayout", "VkDeviceSize", "VkIndexType",
             "VkShaderStageFlags", "VkPipelineBindPoint"}
    wide = {"VkAccelerationStructureNV", "VkDeviceAddress", "VkEvent", "VkGpaSessionAMD",
            "VkImageView", "VkMemoryDecompressionMethodFlagsEXT", "VkPipelineStageFlags2",
            "VkQueryPool", "VkShaderInstrumentationARM"}
    aliases = [f"typedef {'uint64_t' if t in wide else 'uint32_t'} {t};" for t in sorted(types - known)]
    replay = part(unix, "static NTSTATUS replay_draws(", "#endif")
    assert sorted(re.findall(r"\[unix_(vkCmd\w+)\] = 1,", replay)) == sorted(names)
    code = "\n".join([
        '#include "draw_types.h"', *aliases,
        part(thunks, "enum unix_call", "};") + "};",
        *(part(thunks, "struct " + name + "_params\n", "};") + "};" for name in names),
        body,
        "static NTSTATUS mock_device(unsigned int, void *);",
        "struct vulkan_device {", *members, "};", *stubs,
        "static struct vulkan_device driver = {", *functions, "};",
        "struct vulkan_command_buffer { struct vulkan_device *device; struct { VkCommandBuffer command_buffer; } host; };",
        "static _Thread_local struct vulkan_command_buffer resolved;",
        "static struct vulkan_command_buffer *vulkan_command_buffer_from_handle(VkCommandBuffer handle) {",
        "    resolved.device = &driver; resolved.host.command_buffer = handle; return &resolved; }",
        "static NTSTATUS pw_vk_batch_dispatch_native(unsigned int code, void *args, struct vulkan_command_buffer *cb) {",
        "    assert(cb && cb->host.command_buffer == *(VkCommandBuffer *)args);",
        "    switch (code) {", *cases, "    default: return mock_device(code, args); } }",
        replay,
        "static NTSTATUS mock_unix(unsigned int, void *);",
        encoder,
        part(pe, "#if PC5_TRACE\n/* Inspect only batches", "NTSTATUS pw_vk_draw_boundary("),
        part(pe, "NTSTATUS pw_vk_draw_boundary(", "\n}\n#endif") + "\n}",
        "#define _WIN64 1",
        "#define WINAPI __attribute__((ms_abi, noinline))",
        "#define UNIX_CALL(name, params) pw_vk_draw_call(unix_ ## name, params)",
        *entries,
        "static void emit_scalar_records(VkCommandBuffer x) {", *samples, "}",
        "static void emit_direct_records(VkCommandBuffer x) {", *direct_samples, "}",
    ])
    with tempfile.TemporaryDirectory(prefix="pc5-draw-") as td:
        work = Path(td)
        (work / "draw.inc").write_text(code)
        source = Path(__file__).with_suffix(".c").read_text()
        defs, fixture = source.split('/* Generated command records */')
        (work / "draw_types.h").write_text(defs)
        if sys.argv[2:] == ["--bench"]:
            run_benchmark(work, code, entries, replay)
            return
        (work / "test.c").write_text(fixture)
        for trace in (0, 1):
            binary = work / "test"
            subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", "-pthread", f"-DPC5_TRACE={trace}",
                            work / "test.c", "-o", binary], check=True)
            subprocess.run([binary], check=True, timeout=10)


if __name__ == "__main__":
    main()
