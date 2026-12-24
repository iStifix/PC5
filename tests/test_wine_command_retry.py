#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the Unix WineVulkan command pool and single-buffer retry under OOM."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def function(src, name):
    i = src.index(name)
    return src[i:src.index("\n}", i)+2]


def main():
    unix = Path(sys.argv[1]) / "dlls/winevulkan"
    src = (unix / "vulkan.c").read_text()
    alloc = function(src, "VkResult wine_vkAllocateCommandBuffers(")
    assert "sizeof(struct wine_cmd_buffer)" in alloc and "((struct wine_cmd_buffer *)buffer)->pool = pool;" in alloc
    pieces = [
        function(src, "static void wine_vk_free_command_buffers("),
        function(src, "struct pc5_command_pool\n{") + ";",
        function(src, "static BOOL pc5_command_retryable("),
        function(src, "VkResult wine_vkCreateCommandPool("),
        function(src, "void wine_vkDestroyCommandPool("), alloc,
    ]
    with tempfile.TemporaryDirectory(prefix="pc5-wine-command-") as tmp:
        folder = Path(tmp)
        (folder / "commands.inc").write_text("\n".join(pieces))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", "-I", folder,
                        Path(__file__).with_suffix(".c"), "-o", folder / "test"], check=True, timeout=20)
        subprocess.run([folder / "test"], check=True, timeout=8)


if __name__ == "__main__":
    main()
