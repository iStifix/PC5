#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise WineVulkan's feature registry against the Vulkan ABI in the same Wine tree."""
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile


def main():
    root = Path(sys.argv[1])
    loader = (root / "dlls/winevulkan/loader.c").read_text()
    header = (root / "include/wine/vulkan.h").read_text()
    begin = loader.index("static SRWLOCK pc5_fsr_lock")
    registry = loader[begin:loader.index("VkResult WINAPI vkCreateDevice(", begin)]
    assert "if (!params.result) pc5_fsr_register(device, physical_device, create_info);" in loader
    assert "if (device) pc5_fsr_forget(device);\n    UNIX_CALL_CHECKED(vkDestroyDevice," in loader
    types = ["enum {"]
    for name in ("DEVICE_CREATE_INFO", "PHYSICAL_DEVICE_FEATURES_2",
                 "PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES",
                 "PHYSICAL_DEVICE_VULKAN_1_2_FEATURES", "PHYSICAL_DEVICE_VULKAN_1_4_FEATURES"):
        types.append(re.search(r"^    VK_STRUCTURE_TYPE_" + name + r" = \d+,", header, re.M)[0])
    types.append("};")
    types.append(re.search(r"^#define VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME .*", header, re.M)[0])
    for name in ("VkBaseInStructure", "VkPhysicalDeviceFeatures", "VkDeviceCreateInfo",
                 "VkPhysicalDeviceFeatures2", "VkPhysicalDeviceShaderFloat16Int8Features",
                 "VkPhysicalDeviceVulkan12Features", "VkPhysicalDeviceVulkan14Features"):
        start = header.index("typedef struct " + name + "\n")
        end = "} " + name + ";"
        types.append(header[start:header.index(end, start) + len(end)])
    with tempfile.TemporaryDirectory(prefix="pc5-ffx-features-") as tmp:
        out = Path(tmp)
        (out / "registry.inc").write_text("\n".join(types + [registry]))
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        exe = out / "features"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-pthread", "-I", out, Path(__file__).with_suffix(".c"),
                        "-o", exe], check=True)
        subprocess.run([exe], timeout=6, check=True)


if __name__ == "__main__":
    main()
