#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the actual PS5 zero-time wait dispatcher and primitive callbacks."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def function(text, signature):
    pos = text.rindex(signature)
    return text[pos:text.index("\n}", pos) + 2]


def main():
    source = Path(sys.argv[1])
    server = source / "server"
    thread = (server / "thread.c").read_text()
    code = [function(thread, "int thread_can_fast_mutex(")]
    for kind in ("event", "semaphore"):
        text = (server / (kind + ".c")).read_text()
        code.extend([function(text, f"static int {kind}_sync_signaled("),
                     function(text, f"static void {kind}_sync_satisfied("),
                     function(text, f"struct object *ps5_poll_{kind}_sync(")])
    code.extend([function(thread, "static __attribute__((noinline)) int poll_sync_objects("),
                 function(thread, "static int wait_on_handles(")])
    with tempfile.TemporaryDirectory(prefix="pc5-poll-") as tmp:
        work = Path(tmp)
        (work / "poll.inc").write_text("\n\n".join(code))
        binary = work / "poll"
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-Wno-unused-parameter", *shlex.split(os.getenv("CFLAGS", "-O2")),
                        "-UNDEBUG", "-I", work, "-I", source / "include",
                        Path(__file__).with_suffix(".c"), "-o", binary], check=True, timeout=15)
        subprocess.run([binary], check=True, timeout=10)


if __name__ == "__main__":
    main()
