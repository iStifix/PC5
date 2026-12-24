#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare the two CopyDescriptors entry points with the real SSE copy helpers."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    src = Path(sys.argv[1])
    device = (src / "libs/vkd3d/device.c").read_text()
    header = (src / "libs/vkd3d/vkd3d_private.h").read_text()
    packed = "d3d12_device_CopyDescriptors_embedded_64_16_packed"
    assert device.count(packed) == 2
    assert ("VKD3D_DECLARE_D3D12_DEVICE_VARIANT(embedded_64_16_packed, embedded, embedded_64_16_packed,\n"
            f"        {packed});") in device
    choose = device.index("static void d3d12_device_replace_vtable(")
    eligibility = device[choose:device.index("device->ID3D12Device_iface.lpVtbl = &d3d12_device_vtbl_embedded_64_16_packed", choose)]
    assert "if (vkd3d_descriptor_debug_active_descriptor_qa_checks())\n        return;" in eligibility
    assert "if (vkd3d_uses_profiling())\n        return;" in eligibility
    assert "VKD3D_BINDLESS_MUTABLE_EMBEDDED_PACKED_METADATA" in eligibility
    assert "descriptor_buffer_cbv_srv_uav_size == 64" in eligibility
    assert "descriptor_buffer_sampler_size == 16" in eligibility
    tag = next(line for line in header.splitlines() if line.startswith("#define VKD3D_RESOURCE_EMBEDDED_CACHED_MASK "))
    start = device.index("static inline D3D12_CPU_DESCRIPTOR_HANDLE d3d12_advance_cpu_descriptor_handle(")
    skip = device.index("static inline void d3d12_device_copy_descriptors_cbv_srv_uav_sampler(", start)
    resume = device.index("static inline void d3d12_device_copy_descriptors(", skip)
    end = device.index("static void STDMETHODCALLTYPE d3d12_device_CopyDescriptorsSimple_descriptor_buffer_16_16_4(", resume)
    simple = device.index("static void STDMETHODCALLTYPE d3d12_device_CopyDescriptorsSimple_embedded_64_16_packed(", end)
    planar = device.index("static void STDMETHODCALLTYPE d3d12_device_CopyDescriptorsSimple_embedded_32_16_planar(", simple)
    with tempfile.TemporaryDirectory(prefix="pc5-ranges-") as tmp:
        work = Path(tmp)
        (work / "ranges.inc").write_text(tag + "\n" + device[start:skip] + device[resume:end] + device[simple:planar])
        flags = shlex.split(os.environ.get("CFLAGS", "-O3"))
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", work, "-I", src / "include/private",
                        Path(__file__).with_suffix(".c"), "-o", work / "test"], check=True, timeout=30)
        subprocess.run([work / "test"], check=True, timeout=15)


if __name__ == "__main__":
    main()
