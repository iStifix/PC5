#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise native server IPC with initially inaccessible private buffers."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile


def main():
    source = (Path(sys.argv[1]) / "dlls/ntdll/unix/server.c").read_text()
    signatures = ("static unsigned int send_request(", "static void read_reply_data(",
                  "static inline unsigned int wait_reply(", "static unsigned int server_call_transport(",
                  "static __attribute__((noinline)) unsigned int ps5_prepare_request(", "unsigned int server_call_unlocked(",
                  "unsigned int CDECL wine_server_call(", "NTSTATUS unixcall_wine_server_call(")
    with tempfile.TemporaryDirectory(prefix="pc5-server-io-") as tmp:
        work = Path(tmp)
        parts = []
        for signature in signatures:
            start = source.index(signature)
            parts.append(source[start:source.index("\n}", start) + 2])
        (work / "server_io.inc").write_text("\n".join(parts))
        flags = shlex.split(os.environ.get("CFLAGS", "-O2"))
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-pthread", "-I", work, Path(__file__).with_suffix(".c"),
                        "-o", work / "test"], check=True, timeout=30)
        subprocess.run([work / "test"], check=True, timeout=10)


if __name__ == "__main__":
    main()
