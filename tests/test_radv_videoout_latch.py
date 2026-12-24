#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the actual VideoOut FIFO worker against a delayed scanout device."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def function(src, signature):
    start = src.index(signature)
    return src[start:src.index("\n}", start) + 2]


def main():
    root = Path(sys.argv[1]).resolve()
    src = (root / "src/vulkan/wsi/wsi_common_videoout.c").read_text()
    acq = function(src, "static VkResult\nvideoout_swapchain_acquire_next_image_impl(")
    assert acq.index("videoout_defer_generation_locked") < acq.index("out->buffer[index].held = true")
    reg = function(src, "uint32_t\nwsi_videoout_lsfg_register(")
    assert reg.index("memcpy(chain->generation") < reg.index("if (count >= base->image_count)")
    policy = src[src.index("/* PC5_SCANOUT_POLICY"):src.index("/* PC5_SCANOUT_END */")]
    pieces = [line for line in src.splitlines() if line.startswith((
        "#define VIDEOOUT_REFRESH_MILLIHERTZ ", "#define VIDEOOUT_HIGH_REFRESH_MILLIHERTZ ",
        "#define VIDEOOUT_BUFFERS ", "#define VIDEOOUT_SETS ", "#define VIDEOOUT_REFUSED "))]
    pieces += [function(src, "struct wsi_videoout_present {") + ";",
               function(src, "struct wsi_videoout_output {") + ";",
               "static struct wsi_videoout_output videoout_output;",
               function(src, "static uint32_t\nvideoout_cap_refreshes_locked("),
               policy,
               function(src, "static int\nvideoout_flip_thread(")]
    with tempfile.TemporaryDirectory(prefix="pc5-videoout-latch-") as tmp:
        work = Path(tmp)
        (work / "worker.inc").write_text("\n".join(pieces) + "\n")
        for defs in ([], ["-DPC5_NO_TELEMETRY=1"]):
            subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-Wno-unused-parameter", *shlex.split(os.getenv("CFLAGS", "-O2")),
                            "-UNDEBUG", *defs, "-I", work, Path(__file__).with_suffix(".c"), "-o", work / "worker"],
                           check=True, timeout=20)
            result = subprocess.run([work / "worker"], capture_output=True, text=True, timeout=8)
            if result.returncode:
                sys.stderr.write(result.stderr)
                result.check_returncode()
            reports = [line for line in result.stderr.splitlines() if line.startswith("PC5 scanout ")]
            assert len(reports) == (0 if defs else 2)
            for line in reports:
                assert "submitted=128 confirmed=127 delayed=127 stale=0 errors=0" in line
                assert "software_peak=3 native_peak=1 declined=0" in line
            print(result.stdout.strip())


if __name__ == "__main__":
    main()
