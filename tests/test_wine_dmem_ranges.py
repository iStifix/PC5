#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare PC5's native DMEM allocator and protect_range before and after 0318."""
from pathlib import Path
from statistics import median
import os
import shlex
import subprocess
import sys
import tempfile


def main():
    here = Path(__file__).resolve()
    src = Path(sys.argv[1]).resolve() / "wine/ps5"
    patch = here.parents[1] / "patches/prospero-win/0318-PC5-dmem-ranges.patch"
    with tempfile.TemporaryDirectory(prefix="pc5-dmem-ranges-") as tmp:
        root = Path(tmp)
        folder = root / "wine/ps5"
        folder.mkdir(parents=True)
        for name in ("pw_wine_dmem.c", "pw_wine_dmem_ps5.c"):
            (folder / name).write_bytes((src / name).read_bytes())
        # Isolate the historical 0318 comparison in this temporary tree.
        if "static int drop_blocks(" in (folder / "pw_wine_dmem.c").read_text():
            subprocess.run(["git", "apply", "--reverse", "--whitespace=nowarn",
                            patch.with_name("0360-PC5-dmem-rollback-ownership.patch")], cwd=root, check=True)
        # 0357 intentionally stages gaps before changing live protections.
        if "back_gap(" in (folder / "pw_wine_dmem.c").read_text():
            subprocess.run(["git", "apply", "--reverse", "--whitespace=nowarn",
                            patch.with_name("0357-PC5-dmem-pressure.patch")], cwd=root, check=True)
        patched = "pw_wine_dmem_protect_piece(" in (folder / "pw_wine_dmem.c").read_text()
        flags = shlex.split(os.environ.get("CFLAGS", "-O2"))
        for which in (int(patched), int(not patched)):
            code = (folder / "pw_wine_dmem_ps5.c").read_text()
            first = code.index("static uintptr_t page_down(")
            prefix = code[first:code.index("\n}", first) + 2]
            first = code.index("static int protect_range(")
            body = code[first:code.index("\n}", first) + 2]
            (root / "adapter.inc").write_text(prefix + "\n" + body)
            subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            *flags, "-UNDEBUG", "-I", str(root), "-I", str(folder), "-I", str(src),
                            here.with_suffix(".c"), "-o", root / str(which)], check=True)
            if which == patched:
                args = ["git", "apply", "--whitespace=nowarn"]
                if patched:
                    args.append("--reverse")
                subprocess.run(args + [patch], cwd=root, check=True)
        samples = [[], []]
        checks = set()
        for trial in range(7):
            for k in (trial % 2, 1 - trial % 2):
                result = subprocess.run([root / str(k)], capture_output=True, text=True, timeout=15)
                if result.returncode:
                    sys.exit(result.stderr or f"run {k} exited {result.returncode}")
                checksum, *times = result.stdout.split()
                checks.add(checksum)
                samples[k].append(list(map(float, times)))
        assert len(checks) == 1, checks
        print("Matched kernel call order, return values, failures, run tables and accounting", checks.pop())
        for index, name in enumerate(("one region", "32 regions", "external", "replace")):
            before, after = (median(row[index] for row in series) for series in samples)
            print(f"{name}: median ns/op before={before:.2f} after={after:.2f}")


if __name__ == "__main__":
    main()
