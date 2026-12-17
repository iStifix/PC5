#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare server sync reference ownership before and after patch 0334."""
import os
from pathlib import Path
import re
import shlex
import statistics
import subprocess
import sys
import tempfile


def functions(text):
    start = text.index("static void object_sync_satisfied(")
    return text[start:text.index("void signal_sync(", start)]


def main():
    here = Path(__file__).resolve()
    src = Path(sys.argv[1]) / "server"
    patch = here.parents[1] / "patches/prospero-win/0334-PC5-stable-wait-targets.patch"
    lines = patch.read_text().split("@@ -0,0 +1,", 1)[1].splitlines(keepends=True)[1:]
    inner = "".join(line[1:] for line in lines)
    with tempfile.TemporaryDirectory(prefix="pc5-wait-sync-") as tmp:
        work = Path(tmp)
        server = work / "server"
        server.mkdir()
        for name in re.findall(r"^--- a/server/([a-z_]+\.[ch])$", inner, re.M):
            (server / name).write_bytes((src / name).read_bytes())
        before = functions((server / "thread.c").read_text())
        reverse = "entry->wait_sync" in before
        args = ["git", "apply", "--whitespace=nowarn"]
        if reverse:
            args.append("--reverse")
        subprocess.run(args + ["-"], cwd=work, input=inner, text=True, check=True, timeout=10)
        after = functions((server / "thread.c").read_text())
        if reverse:
            before, after = after, before
        assert "entry->wait_sync" not in before and "entry->wait_sync" in after
        (work / "targets.inc").write_text(before.replace("object_sync_", "old_object_sync_") + after)
        # Compile the same wait registration and completion functions as the
        # candidate. The reference half still exercises the original callbacks.
        candidate = ((src if reverse else server) / "thread.c").read_text()
        parts = []
        for signature in ("struct thread_wait\n{", "static unsigned int end_wait(",
                          "static int wait_on(", "static int wait_on_handles("):
            start = candidate.rindex(signature)
            body = candidate[start:candidate.index("\n}", start) + 2]
            parts.append(body + (";" if signature.startswith("struct ") else ""))
        (work / "wait_queue.inc").write_text("\n\n".join(parts))
        binary = work / "targets"
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-sign-compare",
                        *shlex.split(os.environ.get("CFLAGS", "-O2")), "-UNDEBUG", "-I", str(work),
                        str(here.with_suffix(".c")), "-o", binary], timeout=20, check=True)
        subprocess.run([binary], check=True, timeout=10)
        if sys.argv[2:] == ["--bench"]:
            samples = [[], []]
            for trial in range(10):
                for k in (trial % 2, 1 - trial % 2):
                    result = subprocess.check_output([binary, str(k)], text=True, timeout=10)
                    if trial:
                        samples[k].append([float(value) for value in result.split()])
            for i, name in enumerate(("fixed, 1 poll", "fixed, 8 polls", "dynamic, 1 poll")):
                a, b = ([row[i] for row in group] for group in samples)
                wins = sum(y < x for x, y in zip(a, b))
                print(f"{name}: median ns/cycle {statistics.median(a):.2f} -> "
                      f"{statistics.median(b):.2f}, wins {wins}/9")


if __name__ == "__main__":
    main()
