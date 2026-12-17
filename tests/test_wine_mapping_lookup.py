#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare the Wine server mapping code before and after PC5 patch 0315.

    python3 tests/test_wine_mapping_lookup.py /path/to/wine/source
"""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile


def section(source, start, stop):
    i = source.index(start)
    return source[i:source.index(stop, i)]


def extract(source, original):
    lookup = section(source, "/* find a memory view from its base address */",
                     "/* get the main exe memory view */")
    ranges = section(source, "/* add a range to the committed list */",
                     "/* allocate and fill the temp file")
    if original:
        code = lookup + ranges
        for func in ("find_mapped_view", "find_mapped_addr", "is_valid_view_addr",
                     "add_committed_range", "find_committed_range"):
            code = code.replace(func + "(", "old_" + func + "(")
        return code
    return (section(source, "/* The list is in load order", "/* find a memory view") + lookup
            + section(source, "/* get the main exe memory view */", "/* find the shared PE mapping")
            + section(source, "/* Intervals are sorted and merged", "/* add a range to the committed list */")
            + ranges)


def main():
    wine = Path(sys.argv[1]).resolve()
    here = Path(__file__).resolve()
    patch = here.parents[1] / "patches/prospero-win/0315-PC5-mapping-lookup.patch"
    lines = patch.read_text().splitlines(keepends=True)
    first = next(i for i, line in enumerate(lines) if line.startswith("@@ -0,0 "))
    diff = "".join(line[1:] for line in lines[first + 1:])
    with tempfile.TemporaryDirectory(prefix="pc5-mapping-") as tmp:
        work = Path(tmp)
        (work / "server").mkdir()
        for name in ("server/mapping.c", "server/process.c", "server/process.h"):
            (work / name).write_bytes((wine / name).read_bytes())
        mapping = work / "server/mapping.c"
        before = mapping.read_text()
        reverse = "committed_search_start(" in before
        args = ["git", "apply", "--whitespace=nowarn"]
        if reverse:
            args.append("--reverse")
        subprocess.run(args + ["-"], input=diff, text=True, cwd=work, check=True)
        after = mapping.read_text()
        if reverse:
            before, after = after, before
        (work / "mapping.inc").write_text(extract(before, True) + "\n" + extract(after, False))
        flags = shlex.split(os.environ.get("CFLAGS", "-O2"))
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", tmp, "-I", str(wine / "include"),
                        str(here.with_suffix(".c")), "-o", str(work / "mapping")], check=True)
        subprocess.run([work / "mapping"], check=True, timeout=45)


if __name__ == "__main__":
    main()
