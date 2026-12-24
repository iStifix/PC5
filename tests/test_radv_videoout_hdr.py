#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise real VideoOut format negotiation, including both Vulkan enumerators."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def block(text, start, stop):
    begin = text.index(start)
    return text[begin:text.index(stop, begin)]


def main():
    root = Path(sys.argv[1]).resolve()
    wsi = root / "src/vulkan/wsi"
    video = (wsi / "wsi_common_videoout.c").read_text()
    util = (wsi.parent / "util/vk_util.h").read_text()
    common = (wsi / "wsi_common.c").read_text()
    header = (wsi / "wsi_common.h").read_text()
    create = block(video, "videoout_surface_create_swapchain(", "   chain->base.destroy =")
    assert create.index("videoout_format_accepted(") < create.index("videoout_hdr_display_locked(")
    assert create.index("videoout_hdr_display_locked(") < create.index("videoout_register_locked(target, hdr, &set)")
    assert "videoout_scanout_extent_locked(extent, hdr)" in create and ".scaled = scaled && !hidden" in create
    assert ".format = info->create.format" in block(video, "videoout_finish_create_scaled(", "wsi_videoout_configure_image(")
    helpers = [
        block(util, "struct __vk_outarray {", "static inline void *\n__vk_find_struct("),
        block(common, "VkImageUsageFlags\nwsi_caps_get_image_usage(void)", "\nbool\nwsi_device_supports_explicit_sync("),
        block(header, "static inline VkImageUsageFlags2KHR\nvk_swapchain_usage_flags(", "\n#define wsi_common_vk_warn_once"),
        block(video, "/* PC5_HDR_POLICY */", "static VkResult\nvideoout_surface_get_present_modes("),
    ]
    with tempfile.TemporaryDirectory(prefix="pc5-hdr-") as tmp:
        path = Path(tmp)
        (path / "video.inc").write_text("\n".join(helpers))
        for console in (0, 1):
            compiler = [os.getenv("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                        "-Wno-unused-parameter", *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG",
                        "-I", path, "-I", wsi, "-I", root / "include"]
            if console:
                compiler.append("-D__PROSPERO__")
            exe = path / "test"
            subprocess.run([*compiler, Path(__file__).with_suffix(".c"), "-o", exe], check=True, timeout=25)
            subprocess.run([exe], check=True, timeout=6)


if __name__ == "__main__":
    main()
