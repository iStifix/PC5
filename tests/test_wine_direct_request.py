#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compile the real direct request handlers with a synchronous mock server."""
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile


def build(source, folder, name, *, baseline=False):
    start = source.index("static const union apc_call *direct_user_apc(")
    stop = source.index("\n#endif", source.index("DECLSPEC_EXPORT int pw_wineserver_call_direct(", start))
    code = source[start:stop]
    requests = sorted(set(re.findall(r"\bREQ_\w+", code)))
    (folder / "request.inc").write_text(code)
    (folder / "request_ids.h").write_text(
        "enum request { " + ", ".join(requests) + ", REQ_unsupported };\n")
    binary = folder / (name + (".exe" if os.name == "nt" else ""))
    flags = shlex.split(os.getenv("CFLAGS", "-O2"))
    if baseline:
        flags.append("-DBASELINE")
    subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                    *flags, "-UNDEBUG", "-I", str(folder), str(Path(__file__).with_suffix(".c")),
                    "-o", str(binary)], check=True, timeout=20)
    return binary


def extract(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


def main():
    server = Path(sys.argv[1]) / "server"
    source = (server / "request.c").read_text()
    thread = (server / "thread.c").read_text()
    cleanup = extract(thread, "static void clear_request_data(")
    assert "clear_request_data( thread );" in extract(thread, "static void cleanup_thread( struct thread *thread )\n{")
    read_request = extract(source, "void read_request( struct thread *thread )\n{")
    with tempfile.TemporaryDirectory(prefix="pc5-direct-") as tmp:
        (Path(tmp) / "cleanup.inc").write_text(cleanup)
        (Path(tmp) / "reader.inc").write_text(read_request)
        apc = extract(thread, "static void reply_select_apc(")
        select = extract(thread, "void thread_select_op(")
        (Path(tmp) / "completion.inc").write_text(apc + "\n" + select)
        port = (server / "completion.c").read_text()
        handlers = [
            port[port.index("struct comp_msg\n{"):port.index("static void completion_wait_dump(")],
            extract(port, "void add_completion("),
            extract(port, "DECL_HANDLER(add_completion)"),
            extract(port, "DECL_HANDLER(remove_completion)"),
            extract(port, "DECL_HANDLER(get_thread_completion)"),
            extract(thread, "DECL_HANDLER(get_apc_result)"),
        ]
        (Path(tmp) / "port.inc").write_text("\n".join(handlers))
        (Path(tmp) / "list.inc").write_text((server.parent / "include/wine/list.h").read_text())
        binary = build(source, Path(tmp), "test")
        subprocess.run([binary], check=True, timeout=10)


if __name__ == "__main__":
    main()
