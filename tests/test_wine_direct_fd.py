#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the actual ntdll cache-miss and local server descriptor paths."""
import os
from pathlib import Path
import resource
import shlex
import subprocess
import sys
import tempfile


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


def main():
    src = Path(sys.argv[1])
    server = (src / "server/fd.c").read_text()
    request = (src / "server/request.c").read_text()
    file = (src / "server/file.c").read_text()
    client = (src / "dlls/ntdll/unix/server.c").read_text()
    signal = (src / "dlls/ntdll/unix/signal_x86_64.c").read_text()
    # The initial CONTEXT and the later continuation carry the same RIP.
    # Exercise the actual call in init_syscall_frame before NtContinue.
    init = function(signal, "void init_syscall_frame(")
    prepare, redirect = init.split("frame->rip = (ULONG64)pLdrInitializeThunk;", 1)
    assert "server_finish_bootstrap(" not in init and "set_full_context(" not in redirect
    startup_call, = [line for line in prepare.splitlines() if "set_full_context( ctx" in line]
    helper = "static inline NTSTATUS set_full_context("
    symbol = "pw_wineserver_get_handle_fd_v1"
    assert f'get_local_fd = dlsym( module, "{symbol}" )' in client
    with tempfile.TemporaryDirectory(prefix="pc5-direct-fd-") as tmp:
        work = Path(tmp)
        (work / "server.inc").write_text("\n".join([
            function(server, "int duplicate_client_fd("),
            function(file, "void alloc_client_file_handle("),
            function(file, "DECL_HANDLER(alloc_file_handle)"),
            function(server, "void get_client_handle_fd("),
            function(server, "DECL_HANDLER(get_handle_fd)"),
            function(request, "struct local_fd_call\n{") + ";",
            function(request, "static int begin_local_fd_call("),
            function(request, "static unsigned int end_local_fd_call("),
            function(request, "DECLSPEC_EXPORT int " + symbol + "("),
            function(request, "DECLSPEC_EXPORT int pw_wineserver_alloc_file_handle_v1("),
        ]))
        (work / "client.inc").write_text("\n".join([
            function(client, "static inline int local_io_enabled("),
            function(client, "void server_finish_bootstrap("),
            function(client, "unsigned int server_call_view("),
            function(signal, helper) if helper in signal else "",
            function(signal, "NTSTATUS signal_set_full_context("),
            "static void prepare_initial_frame(CONTEXT *ctx) { " + startup_call + " }",
            function(client, "static void ps5_take_loan("),
            function(client, "void server_put_unix_fd("),
            function(client, "static NTSTATUS request_handle_fd("),
            function(client, "int server_get_unix_fd("),
            function(client, "NTSTATUS CDECL wine_server_fd_to_handle("),
        ]))
        binary = work / "test"
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *shlex.split(os.environ.get("CFLAGS", "-O2")), "-UNDEBUG", "-I", work,
                        Path(__file__).with_suffix(".c"), "-o", binary], check=True, timeout=20)
        resource.setrlimit(resource.RLIMIT_NOFILE, (64, 64))
        subprocess.run([binary], check=True, timeout=10)


if __name__ == "__main__":
    main()
