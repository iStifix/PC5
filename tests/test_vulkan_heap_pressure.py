#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare R109 and the generated Vulkan-only allocator on the SDK host kernel."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    here = Path(__file__).resolve()
    pw, sdk = (Path(arg).resolve() for arg in sys.argv[1:3])
    platform = sdk / "platform"
    source = (pw / "wine/ps5/pw_vulkan_radv.c").read_text()
    start = source.index("extern int mspace_mallopt(")
    end = source.index("\n}", source.index("static void pc5_vulkan_heap_init(", start)) + 2
    constructor = source[start:end]
    assert "constructor(102)" in constructor and "4 << 20" in constructor
    compiler = os.environ.get("CC", "cc")
    flags = shlex.split(os.environ.get("CFLAGS", "-O2 -fsanitize=undefined -fno-sanitize-recover=all"))
    with tempfile.TemporaryDirectory(prefix="pc5-heap-pressure-") as tmp:
        work = Path(tmp)
        local = work / "local"
        (work / "init.inc").write_text(constructor + "\n")
        common = [compiler, "-std=gnu11", *flags, "-UNDEBUG", "-pthread", "-I", platform / "include",
                  "-I", platform / "src", "-I", platform / "tests", "-I", work]
        warnings = ["-Wall", "-Wextra", "-Werror"]
        for baseline in (True, False):
            if baseline:
                heap, mspace = platform / "src/heap.c", platform / "src/dlmalloc/mspace.c"
            else:
                script = here.parents[1] / "tools/build-vulkan-heap.sh"
                subprocess.run(["bash", script, sdk, local], check=True, timeout=30)
                heap, mspace = local / "heap.c", local / "mspace.c"
            objects = []
            for part in (mspace, heap, platform / "src/placement.c", platform / "tests/host_kernel.c"):
                obj = work / (part.stem + ".o")
                options = ["-w"] if part == mspace else warnings
                subprocess.run([*common, *options, "-c", part, "-o", obj], check=True, timeout=30)
                objects.append(obj)
            exe = work / ("r109" if baseline else "generated")
            options = ["-DBASELINE"] if baseline else []
            if not baseline:
                options.extend(["-Wl,--wrap=sceKernelMunmap", "-Wl,--wrap=sceKernelReleaseDirectMemory"])
            subprocess.run([*common, *warnings, *options, here.with_suffix(".c"), *objects,
                            "-Wl,--wrap=sceKernelAllocateDirectMemory", "-o", exe], check=True, timeout=30)
            cases = ("peer", "split") if baseline else (
                "peer", "split", "allocate", "map", "unmap", "reserve", "release")
            for case in cases:
                subprocess.run([exe, case], check=True, timeout=10)


if __name__ == "__main__":
    main()
