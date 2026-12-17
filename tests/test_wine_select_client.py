#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run Wine's select client and native gatherer against a controlled server."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def body(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


def build(src, folder, name):
    abi = (src / "include/wine/server.h").read_text()
    protocol = (src / "include/wine/server_protocol.h").read_text()
    server = (src / "server/request.c").read_text()
    client = (src / "dlls/ntdll/unix/server.c").read_text()
    if "static void invoke_system_apc(" in client:
        invoke = body(client, "static void invoke_system_apc(")
        assert "memset( result, 0, sizeof(*result) );" in invoke
    frames = [body(protocol, signature) + ";" for signature in (
        "union select_op\n{", "struct select_request\n{", "struct select_reply\n{")]
    frames += ["union generic_request { struct request_header request_header; "
               "struct select_request select_request; uint64_t pad[8]; };",
               "union generic_reply { struct reply_header reply_header; "
               "struct select_reply select_reply; uint64_t pad[8]; };",
               abi[abi.index("struct __server_iovec\n{"):abi.index("NTSYSAPI unsigned int CDECL wine_server_call(")]]
    frames += [body(abi, "static inline " + sig) for sig in (
        "data_size_t wine_server_reply_size(", "void wine_server_add_data(",
        "void wine_server_set_reply(", "client_ptr_t wine_server_client_ptr(")]
    frames.append(abi[abi.index("#define SERVER_START_REQ("):abi.index("#endif  /* __WINE_WINE_SERVER_H */")])
    (folder / "select_types.inc").write_text("\n".join(frames))
    (folder / "select_gather.inc").write_text(
        body(server, "static inline const union select_op *direct_wait_op(") + "\n" +
        body(server, "static __attribute__((noinline)) int gather_direct_request("))
    (folder / "select_client.inc").write_text(body(client, "unsigned int server_select("))
    binary = folder / name
    flags = shlex.split(os.getenv("CFLAGS", "-O2"))
    subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                    *flags, "-UNDEBUG", "-I", str(folder), str(Path(__file__).with_suffix(".c")),
                    "-o", str(binary)], check=True, timeout=15)
    return binary


def main():
    with tempfile.TemporaryDirectory(prefix="pc5-select-client-") as tmp:
        binary = build(Path(sys.argv[1]), Path(tmp), "select-test")
        subprocess.run([binary], check=True, timeout=10)


if __name__ == "__main__":
    main()
