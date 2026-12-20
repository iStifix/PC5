#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise Wine PS5 events, semaphores and thread alerts on Linux."""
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
    assert "# include <sys/umtx.h>" in sync
    start = sync.index("enum ps5_wait_kind {")
    end = sync.index("\n}", sync.index("NTSTATUS ps5_fast_sem_demote(", start)) + 2
    code = [sync[start:end] + "\n"]
    alert = sync.index("union tid_alert_entry\n{")
    lookup = sync.index("static union tid_alert_entry *get_tid_alert_entry(", alert)
    code.append(sync[alert:sync.index("\n}", lookup) + 2])
    for name in ("NtAlertThreadByThreadId", "NtWaitForAlertByThreadId"):
        start = sync.index("NTSTATUS WINAPI " + name + "(")
        end = sync.index("#elif defined(USE_FUTEX)", start)
        body = sync[start:end]
        if name == "NtWaitForAlertByThreadId":
            assert "UMTX_OP_WAIT_UINT" in body
            body = body.replace("TRACE(", "(void)address; TRACE(")
        else:
            assert "UMTX_OP_WAKE" in body
        code.append(body + "#endif\n}")
    pos = server.index("static void server_clear_shared_sync_slot(")
    code.append(server[pos:server.index("\n}", pos) + 2])
    for name in ("NtCreateEvent", "NtCreateSemaphore", "NtReleaseSemaphore", "NtSetEvent",
                 "NtResetEvent", "NtWaitForSingleObject", "NtWaitForMultipleObjects",
                 "NtQueryEvent", "NtQuerySemaphore", "NtSignalAndWaitForSingleObject"):
        start = sync.index("NTSTATUS WINAPI " + name + "(")
        end = sync.index("\n}", start)
        func = sync[start:end]
        if name.startswith("NtCreate"):
            code.append(func + "\n}")
        elif name.startswith("NtQuery"):
            # Include the normal class/length validation and the local snapshot.
            body = func[:func.index("#endif")]
            code.append(body + "#endif\n    return SERVER_PATH;\n}")
        else:
            # Keep the complete PS5 path and mark transfers to wineserver.
            block = func.index("#ifdef __PROSPERO__")
            body = func[block:func.index("#endif", block)]
            prefix = func[:func.index("{") + 1]
            if name == "NtWaitForMultipleObjects":
                prefix += "\n    DWORD i;"
            if name == "NtWaitForSingleObject":
                prefix += "\n    LARGE_INTEGER rest;"
            if name == "NtSignalAndWaitForSingleObject":
                prefix += "\n    (void)alertable;\n    if (!signal) return STATUS_INVALID_HANDLE;"
            if name in ("NtWaitForSingleObject", "NtWaitForMultipleObjects",
                        "NtSignalAndWaitForSingleObject"):
                prefix += "\n    unsigned int ret;"
                body += "    server_budget = timeout ? timeout->QuadPart : TIMEOUT_INFINITE;\n"
            code.append(prefix + "\n" + body + "    return SERVER_PATH;\n#endif\n}")
    with tempfile.TemporaryDirectory(prefix="wine-fast-sync-") as tmp:
        out = Path(tmp)
        (out / "sync.inc").write_text("\n\n".join(code))
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        for trace in (0, 1):
            subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            *flags, f"-DPC5_TRACE={trace}", "-UNDEBUG", "-pthread", "-I", tmp,
                            Path(__file__).with_suffix(".c"), "-o", out / "test"], check=True)
            if sys.argv[2:] in (["--bench-slots"], ["--bench-handoff"]):
                subprocess.run([out / "test", sys.argv[2]], check=True, timeout=15)
                return
            subprocess.run([out / "test"], check=True, timeout=15)

        # Exercise the PE queues with the same source and list helpers Wine uses.
        pe_sync = (root.parent / "sync.c").read_text()
        start = pe_sync.index("struct futex_entry\n{")
        end = pe_sync.index("void WINAPI RtlInitializeSListHead(", start)
        lists = (Path(sys.argv[1]) / "include/wine/list.h").read_text()
        (out / "address_wait.inc").write_text(lists + "\n" + pe_sync[start:end])
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-pthread", "-I", tmp,
                        Path(__file__).with_name("test_wine_address_wait.c"), "-o", out / "address"], check=True)
        subprocess.run([out / "address"], check=True, timeout=15)


if __name__ == "__main__":
    main()
