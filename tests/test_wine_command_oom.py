#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Inject client and host errors into WineVulkan's real PE allocation path."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    loader = (Path(sys.argv[1]) / "dlls/winevulkan/loader.c").read_text()
    functions = []
    for signature in ("static void *vulkan_client_object_create(",
                      "VkResult WINAPI vkAllocateCommandBuffers("):
        start = loader.index(signature)
        functions.append(loader[start:loader.index("\n}", start) + 2])
    with tempfile.TemporaryDirectory(prefix="pc5-wine-cmd-") as tmp:
        out = Path(tmp)
        (out / "functions.inc").write_text("\n".join(functions))
        flags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        exe = out / "commands"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", out, Path(__file__).with_suffix(".c"),
                        "-o", exe], check=True, timeout=30)
        subprocess.run([exe], check=True, timeout=6)


if __name__ == "__main__":
    main()
