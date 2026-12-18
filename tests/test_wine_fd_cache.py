#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the handle-to-fd cache with concurrent consumers."""
import os
from pathlib import Path
import shlex
import statistics
import subprocess
import sys
import tempfile


def main():
    here = Path(__file__).resolve()
    path = Path("dlls/ntdll/unix/server.c")
    source = (Path(sys.argv[1]) / path).read_text()
    with tempfile.TemporaryDirectory(prefix="wine-fd-cache-") as tmp:
        work = Path(tmp)
        target = work / path
        target.parent.mkdir(parents=True)
        target.write_text(source)
        patch = here.parents[1] / "patches/prospero-win/0344-PC5-native-fd-cache.patch"
        lines = patch.read_text().split("@@ -0,0 +1,", 1)[1].splitlines(keepends=True)[1:]
        inner = "".join(line[1:] for line in lines)
        reverse = "__atomic_load_n( &fd_cache[entry]" in source
        cmd = ["git", "apply", "--whitespace=nowarn"]
        subprocess.run(cmd + (["--reverse"] if reverse else []) + ["-"], input=inner, text=True,
                       cwd=work, check=True, timeout=8)
        versions = [source, target.read_text()]
        if reverse:
            versions.reverse()
        binaries = []
        for index, text in enumerate(versions):
            start = text.index("union fd_cache_entry\n{")
            end = text.index("\n}", text.index("static int remove_fd_from_cache(", start)) + 2
            (work / "fd.inc").write_text(text[start:end])
            binary = work / str(index)
            subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", "-pthread",
                            "-I", work, here.with_suffix(".c"), "-o", binary], timeout=15, check=True)
            subprocess.run([binary], check=True, timeout=15)
            binaries.append(binary)
        if sys.argv[2:] == ["--bench"]:
            for threads in (1, 6):
                samples = [[], []]
                for trial in range(10):
                    for idx in (trial % 2, 1 - trial % 2):
                        result = subprocess.check_output([binaries[idx], str(threads)], text=True, timeout=10)
                        if trial:
                            samples[idx].append(float(result))
                old, new = map(statistics.median, samples)
                print(f"{threads} readers, median wall ns/read old={old:.3f} new={new:.3f}")


if __name__ == "__main__":
    main()
