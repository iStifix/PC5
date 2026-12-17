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


def apply_patch(work, rel, path, reverse=False):
    lines = path.read_text().splitlines(keepends=True)
    first = next(i for i, line in enumerate(lines) if line.startswith("@@ -0,0 "))
    delta = "".join(line[1:] for line in lines[first + 1:])
    args = ["git", "apply", "--whitespace=nowarn"]
    if reverse:
        args.append("--reverse")
    subprocess.run(args + ["-"], input=delta, text=True, cwd=work, check=True)
    return (work / rel).read_text()


def main():
    here = Path(__file__).resolve()
    rel = Path("dlls/ntdll/unix/virtual.c")
    source = (Path(sys.argv[1]) / rel).read_text()
    patches = here.parents[1] / "patches/prospero-win"
    leaf = patches / "0325-PC5-native-vm.patch"
    short = patches / "0329-PC5-short-vm.patch"
    with tempfile.TemporaryDirectory(prefix="pc5-native-vm-") as tmp:
        work = Path(tmp)
        (work / rel).parent.mkdir(parents=True)
        (work / rel).write_text(source)
        if "const unsigned int shift = __builtin_ctzl( size );" in extract(source):
            source = apply_patch(work, rel, short, reverse=True)
        if "host_prot_span(" in source:
            source = apply_patch(work, rel, leaf, reverse=True)
        intermediate = apply_patch(work, rel, leaf)
        new = apply_patch(work, rel, short)
        for label, old in (("R72", source), ("R73", intermediate)):
            print(f"{label} vs 0329", flush=True)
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
