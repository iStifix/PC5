#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Match fixed PS5 calls to actual winsys operations, and audit linked x86-64 when present."""
from collections import Counter
from pathlib import Path
import re
import subprocess
import sys


def symbols(file, dynamic=False):
    opt = "--dyn-syms" if dynamic else "--syms"
    rows = subprocess.check_output(["readelf", "--wide", opt, file], text=True)
    result = {}
    for row in rows.splitlines():
        f = row.split()
        if len(f) == 8 and f[3] == "FUNC" and f[6] != "UND":
            result[f[7]] = (int(f[1], 16), int(f[2]), f[6])
    return result


def audit_link(elf, aliases):
    linked = symbols(elf)
    public = symbols(elf, True)
    entries = {}
    for op, implementation in aliases.items():
        alias = "pc5_direct_" + op
        assert alias not in public, alias
        assert linked[alias] == linked[implementation], (op, implementation)
        entries[linked[alias][0]] = op
    # Resolve actual targets by VA since objdump may choose either alias.
    sites = Counter()
    direct = re.compile(r"\b(?:call|jmp)\s+([a-f0-9]+)\s+<")
    with subprocess.Popen(["objdump", "-d", "--no-show-raw-insn", "-M", "intel", elf],
                          stdout=subprocess.PIPE, text=True) as disassembly:
        for line in disassembly.stdout:
            if "pc5_direct_" not in line and "radv_ps5_" not in line:
                continue
            match = direct.search(line)
            if match and (va := int(match[1], 16)) in entries:
                sites[entries[va]] += 1
        assert disassembly.wait() == 0
    for name in ("cs_create", "cs_grow", "cs_reset", "cs_submit", "buffer_create", "buffer_destroy"):
        assert sites[name], name
    print(f"RADV linked PS5: {len(aliases)} private aliases, {sum(sites.values())} direct branches "
          f"to backend functions including {sites['cs_grow']} to cs_grow")


def main():
    base = Path(sys.argv[1])
    root = base / "src/amd/vulkan"
    hdr = (root / "radv_radeon_winsys.h").read_text()
    assert "#define PC5_WS(owner, op) ((owner)->op)" in hdr
    assert "#if defined(RADV_PS5) && defined(__PROSPERO__)" in hdr
    declarations = set(re.findall(r"^PC5_WS_DECL\((\w+)\);", hdr, re.M))
    aliases = {}
    assigned = {}
    bodies = ""
    for path in sorted((root / "winsys/ps5").glob("*.c")):
        src = path.read_text()
        bodies += src
        for op, impl in re.findall(r"ws->base\.(\w+) = (radv_ps5_\w+);", src):
            assert op not in assigned
            assigned[op] = impl
        binds = re.findall(r"^PC5_WS_BIND\((\w+), (\w+)\);", src, re.M)
        if binds:
            assert 'alias(#fn)' in src and '".hidden pc5_direct_" #op' in src
        for op, impl in binds:
            assert op not in aliases and assigned[op] == impl
            aliases[op] = impl
    assert declarations == aliases.keys() and len(aliases) >= 38
    constants = {"buffer_make_resident": "return VK_SUCCESS;", "cs_domain": "return RADEON_DOMAIN_GTT;",
                 "cs_annotate": ""}
    for op, expected in constants.items():
        for code, name in [(bodies, assigned[op]), (hdr, "pc5_direct_" + op)]:
            start = code.index("\n{", code.index("\n" + name + "("))
            body = code[start + 2:code.index("\n}", start)]
            body = re.sub(r"/\*.*?\*/|\(void\)\w+;", "", body, flags=re.S)
            assert body.strip() == expected, (op, body)
    fixed = declarations | constants.keys()
    sites = Counter()
    for path in root.rglob("*"):
        if path.suffix not in (".h", ".c", ".cpp") or "winsys" in path.parts:
            continue
        src = path.read_text()
        for op in re.findall(r"\b(?:ws)->(\w+)\(", src):
            assert op not in fixed, (path, op)
        sites.update(re.findall(r"PC5_WS\((?:device->)?ws, (\w+)\)\(", src))
    assert sites.keys() == fixed and sum(sites.values()) >= 95
    print(f"RADV dispatch: {len(fixed)} fixed operations, {sum(sites.values())} C sites, host table retained")
    if len(sys.argv) > 2:
        audit_link(Path(sys.argv[2]), aliases)


if __name__ == "__main__":
    main()
