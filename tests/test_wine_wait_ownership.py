#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the compiled Wine wait queue paths before and after 0331."""
import os
from pathlib import Path
import shlex
import statistics
import subprocess
import sys
import tempfile


def function(text, signature):
    pos = text.rindex(signature)
    return text[pos:text.index("\n}", pos) + 2]


def build(source, work, label):
    header = function(source, "struct thread_wait\n{") + ";"
    methods = [function(source, sig) for sig in (
        "static unsigned int end_wait(", "static int wait_on(", "static int wait_on_handles(")]
    own = "entry->obj = obj;" in methods[1]
    if own:
        assert "release_object( object );" not in source.split(
            "if (!wait_on( select_op, 1, &object, flags, when ))", 1)[1].split("break;", 1)[0]
        assert "free( thread->idle_wait );" in function(source, "static void thread_destroy(")
        assert "thread->idle_wait       = NULL;" in source
    (work / "wait.inc").write_text("\n\n".join([header, *methods]))
    binary = work / label
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-Wno-sign-compare", *shlex.split(os.environ.get("CFLAGS", "-O2")),
                    "-UNDEBUG", f"-DTRANSFER={int(own)}", "-I", str(work),
                    Path(__file__).with_suffix(".c"), "-o", binary], check=True, timeout=20)
    subprocess.run([binary], check=True, timeout=12)
    return binary


def main():
    rel = Path("server/thread.c")
    src = Path(sys.argv[1])
    patch = Path(__file__).resolve().parents[1] / "patches/prospero-win/0331-PC5-wait-ownership.patch"
    data = patch.read_text().split("@@ -0,0 +1,", 1)[1].splitlines(keepends=True)[1:]
    inner = "".join(line[1:] for line in data)
    with tempfile.TemporaryDirectory(prefix="pc5-wait-") as tmp:
        work = Path(tmp)
        (work / "server").mkdir()
        for name in ("thread.c", "thread.h"):
            (work / "server" / name).write_bytes((src / "server" / name).read_bytes())
        before = (work / rel).read_text()
        # Isolate the 0331 comparison from the later queue-free poll in
        # wait_on_handles. The live poll is covered by test_wine_zero_poll.
        if "poll_sync_objects(" in before:
            poll = patch.with_name("0348-PC5-native-zero-poll.patch")
            diff = poll.read_text().split("@@ -0,0 +1,", 1)[1].splitlines(keepends=True)[1:]
            subprocess.run(["git", "apply", "--reverse", "--include=server/thread.c", "-"],
                           cwd=work, input="".join(line[1:] for line in diff),
                           text=True, check=True, timeout=10)
            before = (work / rel).read_text()
        reverse = "thread->idle_wait" in before
        args = ["git", "apply", "--whitespace=nowarn"]
        if reverse:
            args.append("--reverse")
        subprocess.run(args + ["-"], cwd=work, input=inner, text=True, check=True, timeout=10)
        after = (work / rel).read_text()
        if reverse:
            before, after = after, before
        programs = [build(before, work, "old"), build(after, work, "new")]
        if sys.argv[2:] == ["--bench"]:
            timings = [[], []]
            for trial in range(10):
                for k in (trial % 2, 1 - trial % 2):
                    out = subprocess.check_output([programs[k], "--bench"], timeout=12, text=True)
                    if trial:
                        timings[k].append(list(map(float, out.split())))
            for i, count in enumerate((1, 4, 16, 64)):
                old, new = ([row[i] for row in group] for group in timings)
                wins = sum(b < a for a, b in zip(old, new))
                print(f"{count} handles, median ns/wait {statistics.median(old):.2f} -> "
                      f"{statistics.median(new):.2f}, wins {wins}/9")


if __name__ == "__main__":
    main()
