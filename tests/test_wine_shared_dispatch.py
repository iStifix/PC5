#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the native shared cell dispatcher with a controlled server and clock."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    here = Path(__file__).resolve()
    src = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory(prefix="pc5-shared-") as tmp:
        work = Path(tmp)
        target = Path("dlls/ntdll/unix/server.c")
        header = Path("include/wine/ps5_sync_backend.h")
        for rel in (target, header):
            (work / rel).parent.mkdir(exist_ok=True, parents=True)
            (work / rel).write_bytes((src / rel).read_bytes())
        if "BOOL server_query_shared_sync(" not in (work / target).read_text():
            patch = here.parents[1] / "patches/prospero-win/0335-PC5-shared-sync-dispatch.patch"
            inner = patch.read_text().split("diff --git a/tools/", 1)[0]
            lines = inner.split("@@ -0,0 +1,", 1)[1].splitlines(keepends=True)[1:]
            subprocess.run(["git", "apply", "--include=" + str(target), "--include=" + str(header), "-"],
                           input="".join(line[1:] for line in lines), text=True, cwd=work, check=True, timeout=8)
        server = (work / target).read_text()
        start = server.index("#define PW_SYNC_CACHE_PAGES")
        end = server.index("/* Caller already holds fd_cache_mutex", start)
        (work / "dispatch.inc").write_text("#ifdef WINE_INPROCESS_SERVER\n" + server[start:end])
        for trace in (0, 1):
            binary = work / "test"
            subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            *shlex.split(os.getenv("CFLAGS", "-O2")), "-UNDEBUG", f"-DPC5_TRACE={trace}",
                            "-I", work, "-I", work / "include", "-I", src / "include",
                            "-I", src / "include/wine", here.with_suffix(".c"), "-o", binary],
                           check=True, timeout=20)
            subprocess.run([binary], check=True, timeout=10)


if __name__ == "__main__":
    main()
