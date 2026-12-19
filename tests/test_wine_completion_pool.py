#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise Wine's own packet lifetime and IOCP reply code with a failing heap."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def body(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


def main():
    root = Path(sys.argv[1])
    port = (root / "server/completion.c").read_text()
    fd = (root / "server/fd.c").read_text()
    helpers = port[port.index("struct comp_msg\n{"):port.index("static void completion_wait_dump(")]
    assert "pc5_completion_pool" in helpers
    handlers = [body(port, name) for name in (
        "static void completion_wait_destroy( struct object *obj )\n{",
        "static int completion_wait_signaled( struct object *obj, struct wait_queue_entry *entry )\n{",
        "static void completion_wait_satisfied( struct object *obj, struct wait_queue_entry *entry )\n{",
        "static void completion_destroy( struct object *obj)\n{",
        "static int completion_close_handle( struct object *obj, struct process *process, obj_handle_t handle )\n{",
        "void cleanup_thread_completion(", "void add_completion(", "DECL_HANDLER(add_completion)",
        "DECL_HANDLER(remove_completion)", "DECL_HANDLER(get_thread_completion)")]
    handlers.append(body(fd, "DECL_HANDLER(add_fd_completion)"))
    with tempfile.TemporaryDirectory(prefix="pc5-iocp-") as tmp:
        work = Path(tmp)
        (work / "types.inc").write_text(helpers)
        (work / "handlers.inc").write_text("\n".join(handlers))
        flags = shlex.split(os.environ.get("CFLAGS", "-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all"))
        for mode in (0, 1):
            subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-Wno-unused-parameter", *flags, "-UNDEBUG", f"-DPOOL_TEST={mode}",
                            "-I", tmp, "-I", str(root / "include"), str(Path(__file__).with_suffix(".c")),
                            "-o", str(work / "test")], check=True, timeout=20)
            subprocess.run([work / "test"], check=True, timeout=15)


if __name__ == "__main__":
    main()
