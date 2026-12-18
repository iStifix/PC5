#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise Wine's actual routing predicate and fixed-size query handlers."""
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile


def function(text, signature):
    start = text.index(signature)
    return text[start:text.index("\n}", start) + 2]


def main():
    source = Path(sys.argv[1])
    server = source / "server"
    protocol = (source / "include/wine/server_protocol.h").read_text()
    request = (server / "request.c").read_text()
    gate = function(request, "static int is_direct_request(")
    assert "if (!is_direct_request( req, info )) return 1;" in request
    names = sorted(set(re.findall(r"\bREQ_\w+", gate)) |
                   {"REQ_get_file_info", "REQ_alloc_file_handle", "REQ_get_thread_context"})
    code = ["enum request { " + ", ".join(names) + " };", gate]
    fd = (server / "fd.c").read_text()
    code.append(fd[fd.index("struct ps5_loan\n{"):fd.index("static struct ps5_loan *ps5_lend_fd(")])
    code.append(function(fd, "static void ps5_return_loan("))
    code.append(function(fd, "static void inprocess_timeout_added("))
    timer = (server / "timer.c").read_text()
    code.append(function(timer, "static int cancel_timer("))
    code.append(function(timer, "static int set_timer("))
    for module, name in (("completion", "query_completion"), ("timer", "get_timer_info"),
                         ("timer", "set_timer"), ("timer", "cancel_timer"),
                         ("thread", "get_thread_times"), ("mapping", "map_view"),
                         ("mapping", "unmap_view"), ("fd", "release_fd_loan")):
        for kind in ("request", "reply"):
            definition = function(protocol, "struct " + name + "_" + kind + "\n{")
            assert "VARARG" not in definition
            code.append(definition + ";")
        code.append(function((server / (module + ".c")).read_text(), "DECL_HANDLER(" + name + ")"))

    with tempfile.TemporaryDirectory(prefix="pc5-object-") as tmp:
        folder = Path(tmp)
        (folder / "list.inc").write_text((source / "include/wine/list.h").read_text())
        (folder / "queries.inc").write_text("\n\n".join(code))
        binary = folder / ("queries.exe" if os.name == "nt" else "queries")
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", tmp, str(Path(__file__).with_suffix(".c")),
                        "-o", str(binary)], check=True, timeout=20)
        subprocess.run([binary], check=True, timeout=10)


if __name__ == "__main__":
    main()
