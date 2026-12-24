#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check real VideoOut selection and enumeration with public and private images."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile


def function(source, sig):
    i = source.index(sig)
    return source[i:source.index("\n}", i)+2]


def main():
    wsi = Path(sys.argv[1]) / "src/vulkan/wsi"
    video = (wsi / "wsi_common_videoout.c").read_text()
    common = (wsi / "wsi_common.c").read_text()
    enum = function(common, "VKAPI_ATTR VkResult VKAPI_CALL\nwsi_GetSwapchainImagesKHR(")
    assert "count = wsi_videoout_public_images(swapchain);" in enum
    assert "i < count;" in enum
    assert "videoout_image_count(pCreateInfo->minImageCount," in video
    code = [function(video, x) for x in (
        "static int64_t\nvideoout_shown_argument_locked(",
        "static inline uint32_t\nvideoout_select_range_locked(",
        "static inline uint32_t\nvideoout_select_buffer_locked(",
        "static uint32_t\nvideoout_free_buffer_locked(", "static uint32_t\nvideoout_acquire_count(",
        "static VkResult\nvideoout_swapchain_acquire_next_image_impl(",
        "static VkResult\nvideoout_swapchain_acquire_next_image(",
        "static uint32_t\nvideoout_image_count(", "uint32_t\nwsi_videoout_public_images(",
        "uint32_t\nwsi_videoout_lsfg_register(") if "videoout_select_" not in x or x in video]
    with tempfile.TemporaryDirectory(prefix="pc5-wsi-") as tmp:
        out = Path(tmp)
        (out / "video.inc").write_text("\n".join(code))
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC","cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", *flags,
                        "-UNDEBUG", "-I", tmp, Path(__file__).with_suffix(".c"), "-o", out/"wsi"], check=True)
        subprocess.run([out/"wsi"], check=True, timeout=8)


if __name__ == "__main__":
    main()
