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


def main():
    source = (Path(sys.argv[1]) / "server/request.c").read_text()
    with tempfile.TemporaryDirectory(prefix="pc5-direct-") as tmp:
        binary = build(source, Path(tmp), "test")
        subprocess.run([binary], check=True, timeout=10)


if __name__ == "__main__":
    main()
