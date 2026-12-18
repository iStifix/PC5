#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the Wine server's shared handle resolution and object ownership."""
import argparse
import os
from pathlib import Path
import shlex
import subprocess
import tempfile


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


def compile_test(tree, executable, count):
    server = tree / "server"
    handles = (server / "handle.c").read_text()
    mutex = (server / "mutex.c").read_text()
    request = (server / "request.c").read_text()
    lookup = function(handles, "static struct handle_entry *get_handle(")
    if count:
        lookup = lookup.replace("    int index;", "    int index;\n    ++lookups;")
        assert "++lookups" in lookup
    pieces = [
        lookup,
        function(handles, "static inline struct object *get_magic_handle("),
        function(handles, "struct object *get_handle_obj("),
        function(handles, "unsigned int get_handle_access("),
    ]
    helper = "struct object *ps5_borrow_sync_handle("
    if helper in handles:
        pieces += ["#define SNAPSHOT 1",
                   function(handles, "static inline struct object *borrow_handle_object("),
                   function(handles, helper)]
    else:
        pieces += ["#define SNAPSHOT 0", function(mutex, "int ps5_get_mutex_word(")]
    pieces += [
        function(mutex, "int ps5_describe_mutex_word("),
        function(request, "static int get_shared_sync_word("),
    ]
    (executable.parent / "shared.inc").write_text("\n\n".join(pieces))
    flags = shlex.split(os.environ.get("CFLAGS", "-O2"))
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-pthread", "-UNDEBUG", *flags, f"-DCOUNT_LOOKUPS={int(count)}",
                    "-I", tree / "include", "-I", executable.parent,
                    Path(__file__).with_suffix(".c"), "-o", executable], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("--baseline", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="wine-shared-handles-") as tmp:
        work = Path(tmp)
        trees = {"candidate": args.source}
        if args.baseline:
            trees["baseline"] = args.baseline
        for name, tree in trees.items():
            compile_test(tree, work / name, True)
            subprocess.run([work / name], check=True, timeout=10)
            if args.baseline:
                compile_test(tree, work / name, False)
        if args.baseline:
            samples = {name: [] for name in trees}
            for i in range(9):
                for name in (trees if i % 2 else reversed(trees)):
                    data = subprocess.check_output([work / name, "--bench"], text=True, timeout=10)
                    samples[name].append([float(x) for x in data.split()])
            for name, values in samples.items():
                print(name, "median ns/lookup (mutex, event, semaphore)",
                      *[sorted(column)[4] for column in zip(*values)])


if __name__ == "__main__":
    main()
