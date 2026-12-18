#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the in-process server's APC poll against controlled thread and queue states."""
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
    root = Path(sys.argv[1]) / "server"
    thread = (root / "thread.c").read_text()
    request = (root / "request.c").read_text()
    obj = (root / "object.c").read_text()
    code = [body(request, "static const union apc_call *direct_user_apc("),
            body(thread, "int thread_can_fast_mutex("),
            body(thread, "int thread_try_empty_alert("),
            body(request, "DECLSPEC_EXPORT int pw_wineserver_try_empty_alert(")]
    with tempfile.TemporaryDirectory(prefix="pc5-apc-") as tmp:
        out = Path(tmp)
        (out / "poll.inc").write_text("\n\n".join(code))
        # Exercise the actual APC_USER branch. Process APCs have a separate
        # dispatcher and cannot pass direct_user_apc().
        handler = body(thread, "DECL_HANDLER(queue_apc)")
        handler = (handler[:handler.index("    case APC_VIRTUAL_ALLOC:")] +
                   handler[handler.index("    default:"):handler.index("    else if (process)")] +
                   handler[handler.rindex("    release_object( apc );"):])
        handler = handler.replace("    struct process *process = NULL;\n", "")
        handlers = [body(obj, "struct reserve *reserve_obj_associate_apc("),
                    body(obj, "void reserve_obj_unbind("),
                    body(thread, "static struct thread_apc *create_apc("), handler]
        (out / "user.inc").write_text("\n\n".join(handlers))
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-pthread", "-I", tmp,
                        Path(__file__).with_suffix(".c"), "-o", out / "test"], check=True)
        subprocess.run([out / "test"], check=True, timeout=10)


if __name__ == "__main__":
    main()
