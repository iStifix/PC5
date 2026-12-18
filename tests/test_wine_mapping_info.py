#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check NtQuerySection and the scalar and variable Wine mapping handlers together."""
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


def main():
    source = Path(sys.argv[1])
    unix = source / "dlls/ntdll/unix"
    protocol = (source / "include/wine/server_protocol.h").read_text()
    gate = function((source / "server/request.c").read_text(), "static int is_direct_request(")
    opcodes = sorted(set(re.findall(r"\bREQ_\w+", gate)))
    structs = ["request_header", "reply_header", "pe_image_info",
               "get_mapping_info_request", "get_mapping_info_reply"]
    declarations = ["enum request { " + ", ".join(opcodes) + " };"]
    declarations.extend(function(protocol, "struct " + name + "\n{") + ";" for name in structs)
    handlers = [gate,
                function((source / "server/mapping.c").read_text(), "DECL_HANDLER(get_mapping_info)"),
                function((unix / "server.c").read_text(), "BOOL server_try_query_section_basic("),
                function((unix / "virtual.c").read_text(), "NTSTATUS WINAPI NtQuerySection(")]
    with tempfile.TemporaryDirectory(prefix="pc5-section-") as tmp:
        work = Path(tmp)
        (work / "protocol.inc").write_text("\n".join(declarations))
        (work / "mapping.inc").write_text("\n\n".join(handlers))
        flags = shlex.split(os.environ.get("CFLAGS", "-O2"))
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", tmp, str(Path(__file__).with_suffix(".c")),
                        "-o", str(work / "test")], check=True, timeout=20)
        subprocess.run([work / "test"], check=True, timeout=10)


if __name__ == "__main__":
    main()
