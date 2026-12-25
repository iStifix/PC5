#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the staged Wine resident compression controller and its RAM window."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile


def function(text, signature):
    start = text.index(signature)
    return text[start:text.index("\n}", start) + 2]


def main():
    wine = Path(sys.argv[1]).resolve()
    pw = Path(sys.argv[2]).resolve() if len(sys.argv) > 2 else wine.parents[2]
    if (wine / "wine/ps5/pw_wine_dmem_ps5.c").is_file():
        pw, wine = wine, wine / ".deps/wine-ps5/source"
    vm = (wine / "dlls/ntdll/unix/virtual.c").read_text()
    adapter = (pw / "wine/ps5/pw_wine_dmem_ps5.c").read_text()
    patch = (pw / "wine/patches/1304-pc5-resident-compression.patch").read_text()
    signature = "static void ps5_ram_pulse( ULONG64 start )"
    # Detect testing a stale staged Wine tree from the previous release.
    added = "\n".join(line[1:] for line in patch.splitlines() if line.startswith("+"))
    assert function(added, signature) == function(vm, signature), "stale RAM controller in Wine tree"
    owner = function(vm, "DECLSPEC_EXPORT void __wine_ps5_private_pulse(void)")
    assert owner.index("ps5_cold_sample( start )") < owner.index("ps5_ram_pulse( start )") < owner.index("!ps5_pressure_due(")
    parts = [line for line in vm.splitlines() if line.startswith("#define PS5_ZERO_") and
             line.split()[1] in ("PS5_ZERO_READY", "PS5_ZERO_HOT", "PS5_ZERO_PINNED", "PS5_ZERO_SAVED")]
    parts += [function(vm, "static void ps5_queue_page("),
              function(adapter, "int __wine_ps5_ram_window(uint64_t now, int allow)\n{"),
              function(vm, signature)]
    flags = shlex.split(os.getenv("CFLAGS", "-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all"))
    with tempfile.TemporaryDirectory(prefix="pc5-ram-pulse-") as d:
        work = Path(d)
        (work / "ram.inc").write_text("\n".join(parts) + "\n")
        exe = work / "ram"
        for mode in (0, 1):
            subprocess.run([os.getenv("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                            *flags, "-UNDEBUG", "-I", work, f"-DPC5_TELEMETRY={mode}",
                            Path(__file__).with_suffix(".c"), "-o", exe], check=True, timeout=20)
            # Start each test with fresh function-local feedback counters.
            for case in ("queue", "gates", "mode", "limits", "cooldown"):
                subprocess.run([exe, case], check=True, timeout=5)
            print(f"Wine RAM pulse PC5_TELEMETRY={mode}: READY, exclusions, retries, clocks, cooldown and bank modes passed")


if __name__ == "__main__":
    main()
