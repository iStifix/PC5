#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare Wine's original and address-indexed split-page invalidation."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile


def functions(src):
    begin = src.index("#define SUBPAGE_HOT_STEPS")
    end = src.index("\n}", src.index("static BOOL subpage_whole(", begin)) + 2
    hot = src.index("static BOOL subpage_hot( char *page")
    return src[begin:end] + "\n" + src[hot:src.index("\n}", hot) + 2] + "\n"


def main():
    here = Path(__file__).resolve()
    rel = Path("dlls/ntdll/unix/virtual.c")
    source = (Path(sys.argv[1]) / rel).read_text()
    patch = here.parents[1] / "patches/prospero-win/0336-PC5-subpage-invalidation.patch"
    lines = patch.read_text().splitlines(keepends=True)
    first = next(i for i, line in enumerate(lines) if line.startswith("@@ -0,0 "))
    delta = "".join(line[1:] for line in lines[first + 1:])
    with tempfile.TemporaryDirectory(prefix="pc5-subpage-") as tmp:
        work = Path(tmp)
        (work / rel).parent.mkdir(parents=True)
        (work / rel).write_text(source)
        reverse = "subpage_slot(" in functions(source)
        args = ["git", "apply", "--whitespace=nowarn"]
        if reverse:
            args.append("--reverse")
        subprocess.run(args + ["-"], input=delta, text=True, cwd=work, check=True)
        other = (work / rel).read_text()
        old, new = (other, source) if reverse else (source, other)
        ref = functions(old).replace("subpage_", "old_subpage_").replace("SUBPAGE_HOT_STEPS", "OLD_HOT_STEPS")
        (work / "subpages.inc").write_text(ref + functions(new))
        flags = shlex.split(os.environ.get("CFLAGS", "-O2"))
        binary = work / "subpages"
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", tmp, here.with_suffix(".c"), "-o", binary], check=True)
        subprocess.run([binary], timeout=25, check=True)


if __name__ == "__main__":
    main()
