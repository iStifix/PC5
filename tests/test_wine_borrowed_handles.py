#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise locked Wine handle requests. Optionally benchmark against a prior source tree."""
import argparse
import os
from pathlib import Path
import shlex
import subprocess
import tempfile


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


def compile_handler(tree, target):
    source = (tree / "server/handle.c").read_text()
    parts = [
        function(source, "static struct handle_entry *get_handle("),
        function(source, "static inline struct object *get_magic_handle("),
        function(source, "struct object *get_handle_obj("),
        function(source, "unsigned int get_handle_access("),
    ]
    self_check = "int ps5_is_self_process_handle("
    if self_check in source:
        parts.append("#define HAVE_SELF_HANDLE 1")
        parts.append(function(source, self_check))
    helper = "static inline struct object *borrow_handle_object("
    if helper in source:
        parts.append(function(source, helper))
    parts += [
        function(source, "DECL_HANDLER(get_object_info)"),
        function(source, "DECL_HANDLER(compare_objects)"),
    ]
    (target.parent / "server.inc").write_text("\n\n".join(parts))
    flags = shlex.split(os.environ.get("CFLAGS", "-O2"))
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra",
                    "-Werror", *flags, "-UNDEBUG", "-DWINE_INPROCESS_SERVER",
                    "-I", target.parent, Path(__file__).with_suffix(".c"),
                    "-o", target], check=True)
    subprocess.run([target], check=True, timeout=15)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("wine_source", type=Path)
    parser.add_argument("--baseline", type=Path, help="run paired timings against this Wine source")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="wine-borrowed-") as tmp:
        work = Path(tmp)
        compile_handler(args.wine_source, work / "candidate")
        if not args.baseline:
            return
        compile_handler(args.baseline, work / "baseline")
        timings = {"baseline": [], "candidate": []}
        for i in range(9):
            order = ("baseline", "candidate")
            for variant in (order if i % 2 == 0 else reversed(order)):
                output = subprocess.check_output([work / variant, "--bench"],
                                                 text=True, timeout=15)
                timings[variant].append([float(v) for v in output.split()])
        for variant, samples in timings.items():
            values = [sorted(column)[len(samples) // 2] for column in zip(*samples)]
            print(variant, "median ns/call (alias, same, different, invalid, snapshot)", *values)


if __name__ == "__main__":
    main()
