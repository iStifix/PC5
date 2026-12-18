#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the actual PE SRW, condition variable and address wait code with pthread alerts."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    source = Path(sys.argv[1])
    sync = (source / "dlls/ntdll/sync.c").read_text()
    lists = (source / "include/wine/list.h").read_text()
    srw = sync[sync.index("struct srw_lock\n{"):sync.index("NTSTATUS WINAPI RtlSleepConditionVariableCS(")]
    sleep = sync[sync.index("NTSTATUS WINAPI RtlSleepConditionVariableSRW("):]
    wait = sync[sync.index("struct futex_entry\n{"):sync.index("void WINAPI RtlInitializeSListHead(")]
    with tempfile.TemporaryDirectory(prefix="wine-srw-") as tmp:
        folder = Path(tmp)
        (folder / "sync.inc").write_text("\n".join([lists, wait, srw, sleep[:sleep.index("\n}") + 2]]))
        binary = folder / "test"
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-fno-strict-aliasing", *shlex.split(os.environ.get("CFLAGS", "-O2")),
                        "-UNDEBUG", "-pthread", "-I", folder, Path(__file__).with_suffix(".c"),
                        "-o", binary], check=True, timeout=20)
        subprocess.run([binary], check=True, timeout=25)


if __name__ == "__main__":
    main()
