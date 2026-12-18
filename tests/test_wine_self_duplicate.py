#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise real Wine duplicate/transfer paths against an isolated handle table."""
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
    root = Path(sys.argv[1]) / "dlls/ntdll/unix"
    sync = (root / "sync.c").read_text()
    server = (root / "server.c").read_text()
    code = [sync[sync.index("#define PS5_FSEM_SLOTS"):sync.index("static void ps5_fast_sem_wake_links(")],
            body(sync, "static void ps5_fast_sem_wake_links("),
            body(sync, "void ps5_fast_sem_close("),
            body(sync, "NTSTATUS ps5_fast_sem_demote("),
            body(server, "NTSTATUS WINAPI NtCompareObjects(")]
    helper = "static NTSTATUS ps5_prepare_duplicate_source("
    if helper in server:
        code.append(body(server, helper))
    code.append(body(server, "NTSTATUS WINAPI NtDuplicateObject("))
    apc = server.index("    case APC_DUP_HANDLE:")
    with tempfile.TemporaryDirectory(prefix="wine-self-duplicate-") as tmp:
        out = Path(tmp)
        (out / "duplicate.inc").write_text("\n\n".join(code))
        (out / "duplicate_apc.inc").write_text(server[apc:server.index("    default:", apc)])
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-pthread", "-I", tmp,
                        Path(__file__).with_suffix(".c"), "-o", out / "test"], check=True)
        subprocess.run([out / "test"], check=True, timeout=10)


if __name__ == "__main__":
    main()
