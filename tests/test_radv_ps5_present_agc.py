#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise VideoOut queueing, actual FIFO retirement and common throttle reuse."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile


def function(text, sig):
    i = text.index(sig)
    return text[i:text.index("\n}", i) + 2]


def main():
    wsi = Path(sys.argv[1]) / "src/vulkan/wsi"
    video = (wsi / "wsi_common_videoout.c").read_text()
    common = (wsi / "wsi_common.c").read_text()
    present = function(common, "VkResult\nwsi_common_queue_present(")
    assert present.index("wsi_wait_throttle_fence(") < present.index("wsi->ResetFences(")
    assert "if (!hidden)\n      chain->base.videoout_completed = chain->completed;" in video
    assert "while (chain->in_flight)" in function(video, "static VkResult\nvideoout_swapchain_destroy(")
    pieces = [line for line in video.splitlines() if line.startswith((
        "#define VIDEOOUT_BUFFERS ", "#define VIDEOOUT_SETS ", "#define VIDEOOUT_REFUSED "))]
    pieces += [
        function(video, "struct wsi_videoout_present {") + ";",
        function(video, "struct wsi_videoout_output {") + ";",
        "static struct wsi_videoout_output videoout_output;",
        function(common, "static inline VkResult\nwsi_wait_throttle_fence("),
        function(video, "static int\nvideoout_flip_thread("),
        function(video, "static VkResult\nvideoout_swapchain_queue_present_impl("),
    ]
    with tempfile.TemporaryDirectory(prefix="pc5-wsi-completion-") as tmp:
        work = Path(tmp)
        (work / "present.inc").write_text("\n".join(pieces) + "\n")
        for defs in ([], ["-DPC5_NO_TELEMETRY=1"]):
            subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-Wno-unused-parameter", *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG",
                            *defs, "-I", tmp, Path(__file__).with_suffix(".c"), "-o", work/"check"],
                           check=True, timeout=20)
            subprocess.run([work/"check"], check=True, timeout=8)


if __name__ == "__main__":
    main()
