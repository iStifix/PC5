#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare native VM protection caching with the original Wine implementation."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile


def extract(src):
    begin = src.index("enum { VM_STAT_MMAP,")
    stop = src.index("#ifdef __PROSPERO__", src.index("static BOOL host_prot_unchanged(", begin))
    counted = src.index("static inline int counted_mprotect(", stop)
    return src[begin:stop] + src[counted:src.index("\n}", counted) + 2] + "\n"


def main():
    here = Path(__file__).resolve()
    rel = Path("dlls/ntdll/unix/virtual.c")
    source = (Path(sys.argv[1]) / rel).read_text()
    patch = here.parents[1] / "patches/prospero-win/0325-PC5-native-vm.patch"
    lines = patch.read_text().splitlines(keepends=True)
    first = next(i for i, line in enumerate(lines) if line.startswith("@@ -0,0 "))
    delta = "".join(line[1:] for line in lines[first + 1:])
    with tempfile.TemporaryDirectory(prefix="pc5-native-vm-") as tmp:
        work = Path(tmp)
        (work / rel).parent.mkdir(parents=True)
        (work / rel).write_text(source)
        reverse = "host_prot_span(" in source
        args = ["git", "apply", "--whitespace=nowarn"]
        if reverse:
            args.append("--reverse")
        subprocess.run(args + ["-"], input=delta, text=True, cwd=work, check=True)
        other = (work / rel).read_text()
        old, new = (other, source) if reverse else (source, other)
        # Compile both versions from the real source. Rename private state for
        # independent side-by-side testing of allocation and failure sequences.
        old = extract(old).replace("host_prot_", "old_host_prot_")
        old = old.replace("counted_mprotect", "old_counted_mprotect")
        old = old.replace("vm_stats", "old_vm_stats").replace("vm_stat_add", "old_vm_stat_add")
        old = old.replace("VM_STAT_", "OLD_VM_STAT_").replace("HOST_PROT_", "OLD_HOST_PROT_")
        (work / "vm.inc").write_text(old + extract(new))
        binary = work / "native_vm"
        flags = shlex.split(os.environ.get("CFLAGS", "-O2"))
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", tmp, here.with_suffix(".c"), "-o", binary], check=True)
        subprocess.run([binary], timeout=25, check=True)


if __name__ == "__main__":
    main()
