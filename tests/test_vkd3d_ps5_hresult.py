#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Inject errors into terminal D3D12 calls in a patched VKD3D source tree."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def function(text, name):
    start = text.rindex("static HRESULT STDMETHODCALLTYPE " + name + "(")
    return text[start:text.index("\n}", start) + 2] + "\n"


def main():
    source = Path(sys.argv[1]) / "libs/vkd3d"
    device = (source / "device.c").read_text()
    command = (source / "command.c").read_text()
    utils = (source / "utils.c").read_text()
    start = utils.index("static bool pc5_api_reserve(")
    end = utils.index("HRESULT hresult_from_vkd3d_result(", start)
    code = utils[start:end]

    # These methods delegate to the instrumented version. Never count them twice.
    for name in ("CommittedResource", "CommittedResource1", "PlacedResource", "ReservedResource", "Heap"):
        wrapper = function(device, "d3d12_device_Create" + name)
        assert "return d3d12_device_Create" in wrapper and "PC5_API_RETURN" not in wrapper
    for name in ("CommittedResource2", "CommittedResource3", "PlacedResource1", "PlacedResource2",
                 "ReservedResource1", "ReservedResource2", "Heap1", "DescriptorHeap", "Fence",
                 "PipelineState", "ComputePipelineState", "GraphicsPipelineState", "StateObject",
                 "CommandAllocator", "CommandList1", "RootSignature", "QueryHeap"):
        method = function(device, "d3d12_device_Create" + name)
        assert "return hr;" not in method and "return return_interface(" not in method
        assert "PC5_API_RETURN(hr," in method and "PC5_API_RETURN(return_interface(" in method
        if name in ("CommittedResource2", "Heap1", "DescriptorHeap", "PipelineState", "Fence"):
            code += method
    code += function(command, "d3d12_command_list_Close")
    with tempfile.TemporaryDirectory(prefix="pc5-vkd3d-api-") as directory:
        work = Path(directory)
        (work / "api.inc").write_text(code)
        flags = shlex.split(os.environ.get("CFLAGS", "-O2 -fsanitize=undefined -fno-sanitize-recover=all"))
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-Wno-unused-parameter", *flags, "-UNDEBUG", "-pthread", "-I", work,
                        "-I", source, Path(__file__).with_suffix(".c"), "-o", work / "test"],
                       check=True, timeout=30)
        subprocess.run([work / "test"], check=True, timeout=20)


if __name__ == "__main__":
    main()
