#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the Wine PS5 event and semaphore paths with an isolated server."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    root = Path(sys.argv[1]) / "dlls/ntdll/unix"
    sync = (root / "sync.c").read_text()
    server = (root / "server.c").read_text()
    start = sync.index("#define PS5_FSEM_SLOTS")
    end = sync.index("\n#endif", sync.index("void ps5_fast_sem_demote(", start))
    code = [sync[start:end]]
    pos = server.index("static void server_clear_shared_sync_slot(")
    code.append(server[pos:server.index("\n}", pos) + 2])
    for name in ("NtCreateEvent", "NtCreateSemaphore", "NtReleaseSemaphore", "NtSetEvent",
                 "NtResetEvent", "NtWaitForSingleObject", "NtWaitForMultipleObjects"):
        start = sync.index("NTSTATUS WINAPI " + name + "(")
        end = sync.index("\n}", start)
        func = sync[start:end]
        if name.startswith("NtCreate"):
            code.append(func + "\n}")
        else:
            # Keep the complete PS5 path and mark transfers to wineserver.
            block = func.index("#ifdef __PROSPERO__")
            body = func[block:func.index("#endif", block)]
            prefix = func[:func.index("{") + 1]
            if name == "NtWaitForMultipleObjects":
                prefix += "\n    DWORD i;"
            code.append(prefix + "\n" + body + "    return SERVER_PATH;\n#endif\n}")
    with tempfile.TemporaryDirectory(prefix="wine-fast-sync-") as tmp:
        out = Path(tmp)
        (out / "sync.inc").write_text("\n\n".join(code))
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-pthread", "-I", tmp,
                        Path(__file__).with_suffix(".c"), "-o", out / "test"], check=True)
        subprocess.run([out / "test"], check=True, timeout=15)


if __name__ == "__main__":
    main()
