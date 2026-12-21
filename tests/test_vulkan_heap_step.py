#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Measure the Vulkan PRX constructor against the SDK's real heap and host kernel."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    pw = Path(sys.argv[1]).resolve()
    platform = Path(sys.argv[2]).resolve() / "platform"
    source = (pw / "wine/ps5/pw_vulkan_radv.c").read_text()
    descriptor = (pw / "tools/gen_prx_descriptor.py").read_text()
    link = (pw / "tools/link_radv_prx.sh").read_text()
    assert "constructor(101)" in descriptor and "mspace_mallopt" not in descriptor
    assert "-Bsymbolic" in link and "pw_vulkan_radv.o" in link
    start = source.index("extern int mspace_mallopt(")
    end = source.index("\n}", source.index("static void pc5_vulkan_heap_init(", start)) + 2
    constructor = source[start:end]
    assert 'visibility("hidden")' in constructor and "constructor(102)" in constructor
    assert ".hidden mspace_mallopt" in constructor
    assert source.count("mspace_mallopt(") == 2
    cc = os.getenv("CC", "cc")
    flags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=undefined -fno-sanitize-recover=all"))
    with tempfile.TemporaryDirectory(prefix="pc5-vulkan-heap-") as tmp:
        work = Path(tmp)
        (work / "init.inc").write_text(constructor + "\n")
        common = [cc, "-std=gnu11", *flags, "-UNDEBUG", "-pthread", "-I", platform / "include",
                  "-I", platform / "src", "-I", platform / "tests", "-I", work]
        # The SDK builds the imported dlmalloc translation unit with -w.
        objects = []
        for part in ("src/dlmalloc/mspace.c", "src/heap.c", "src/placement.c", "tests/host_kernel.c"):
            obj = work / (Path(part).stem + ".o")
            options = ["-w"] if part.endswith("mspace.c") else ["-Wall", "-Wextra", "-Werror"]
            subprocess.run([*common, *options, "-c", platform / part, "-o", obj], check=True, timeout=30)
            objects.append(obj)
        for mib in (16, 4):
            subprocess.run([*common, "-Wall", "-Wextra", "-Werror", f"-DSTEP_MIB={mib}",
                            Path(__file__).with_suffix(".c"), *objects, "-o", work / "heap"],
                           check=True, timeout=30)
            # No live process ever changes its allocator policy.
            subprocess.run([work / "heap"], check=True, timeout=20)


if __name__ == "__main__":
    main()
