#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise Wine's file completion requests, dispatch gate and server handlers."""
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
    tree = Path(sys.argv[1])
    server = tree / "server"
    protocol = (tree / "include/wine/server_protocol.h").read_text()
    request = (server / "request.c").read_text()
    fd = (server / "fd.c").read_text()
    completion = (server / "completion.c").read_text()
    client = (tree / "dlls/ntdll/unix/file.c").read_text()
    gate = function(request, "static int is_direct_request(")
    ids = sorted(set(re.findall(r"\bREQ_\w+", gate)))
    code = ["enum request { " + ", ".join(ids) + " };", gate]
    names = ("set_completion_info", "set_fd_completion_mode", "add_fd_completion")
    for name in names:
        start = client.index("SERVER_START_REQ( " + name + " )")
        body = client[start:client.index("SERVER_END_REQ", start)]
        assert "wine_server_call( req )" in body
        assert "wine_server_add_data" not in body and "wine_server_set_reply" not in body
        for suffix in ("_request", "_reply"):
            struct = function(protocol, "struct " + name + suffix + "\n{")
            assert "VARARG" not in struct
            code.append(struct + ";")

    code.extend([
        function(fd, "static struct fd *get_handle_fd_obj("),
        function(fd, "int is_fd_overlapped("),
        function(fd, "void set_fd_signaled("),
        function(completion, "void add_completion("),
    ])
    for name in names:
        code.append(function(fd, "DECL_HANDLER(" + name + ")"))
    # The client helper and server queue insertion have the same C name.
    post = function(client, "static void add_completion( HANDLE")
    code.append(post.replace("static void add_completion(", "static void client_post("))

    with tempfile.TemporaryDirectory(prefix="pc5-file-completion-") as tmp:
        folder = Path(tmp)
        (folder / "file.inc").write_text("\n\n".join(code))
        flags = shlex.split(os.environ.get("CFLAGS", "-O2"))
        binary = folder / ("test.exe" if os.name == "nt" else "test")
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", tmp, "-I", str(tree / "include"),
                        Path(__file__).with_suffix(".c"), "-o", binary], check=True, timeout=20)
        subprocess.run([binary], check=True, timeout=10)


if __name__ == "__main__":
    main()
