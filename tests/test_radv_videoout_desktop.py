#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the staged PS5 WSI desktop path against a delayed VideoOut device."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def function(text, signature):
    start = text.index(signature)
    return text[start:text.index("\n}", start) + 2]


def main():
    root = Path(sys.argv[1]).resolve()
    wsi = root / "src/vulkan/wsi"
    source = (wsi / "wsi_common_videoout.c").read_text()
    scale = (wsi / "wsi_common_videoout_scale.h").read_text()
    sdk = Path(os.environ.get("PC5_BUILD_DIR", root.parents[3])) / "PS5_PayloadSDK/platform/include"
    if not (sdk / "ps5platform/videoout.h").is_file():
        raise SystemExit("Missing PS5_PayloadSDK/platform/include under PC5_BUILD_DIR")
    constants = ("BUFFERS", "CPU_BUFFERS", "REFUSED", "SETS", "TILE_PIXELS", "TILE_BYTES", "HDR10_FORMAT",
                 "BUFFER_ALIGNMENT", "CPU_IDLE_NS")
    layout = [line for line in source.splitlines()
              if line.startswith(tuple("#define VIDEOOUT_" + key + " " for key in constants))]
    assert len(layout) == len(constants)
    layout.append(function(source, "struct wsi_videoout_output {") + ";")
    functions = [function(scale, "static inline bool\nwsi_videoout_extent_equal(")]
    for signature in ("static uint64_t\nvideoout_buffer_bytes(",
                      "static VkResult\nvideoout_register_kind_locked(",
                      "static VkResult\nvideoout_register_locked(",
                      "static int64_t\nvideoout_shown_argument_locked(",
                      "static bool\nvideoout_cpu_idle_locked(",
                      "bool\nwsi_videoout_idle(",
                      "static inline uint32_t\nvideoout_select_range_locked(",
                      "static inline uint32_t\nvideoout_select_buffer_locked(",
                      "static uint32_t\nvideoout_free_buffer_locked(",
                      "int\nwsi_videoout_show_tiled("):
        if "videoout_select_" in signature and signature not in source:
            continue
        functions.append(function(source, signature))
    with tempfile.TemporaryDirectory(prefix="pc5-videoout-desktop-") as tmp:
        work = Path(tmp)
        (work / "output.inc").write_text("\n".join(layout) + "\n")
        (work / "desktop.inc").write_text("\n\n".join(functions) + "\n")
        compiler = os.getenv("CC", "cc")
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        binary = work / "test"
        subprocess.run([compiler, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-D__PROSPERO__",
                        *flags, "-UNDEBUG", "-I", work, "-I", sdk,
                        Path(__file__).with_suffix(".c"), "-o", binary], check=True, timeout=30)
        subprocess.run([binary], check=True, timeout=30)


if __name__ == "__main__":
    main()
