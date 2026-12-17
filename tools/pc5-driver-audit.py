#!/usr/bin/env python3
"""Inspect the AGC and VideoOut boundary of a linked PC5 libvulkan.shared.elf."""

import argparse
import hashlib
from pathlib import Path
import re
import subprocess
import sys


PATHS = (
    "radv_ps5_cs_submit",
    "radv_ps5_submit",
    "radv_ps5_sync_wait_submitted",
    "radv_ps5_sync_wait_timed",
    "radv_ps5_queue_wait_seq",
    "radv_ps5_queue_poll",
    "radv_ps5_cpu_flush",
    "videoout_swapchain_acquire_next_image",
    "videoout_flip_thread",
    "__wrap_sceVideoOutSubmitFlip",
)
INSN = re.compile(r"^\s*([0-9a-f]+):\s+(\S.*)$")
TRANSFER = re.compile(r"(?:(?:addr32|bnd|notrack|data16)\s+)*(callq?|jmpq?)\s+(.+)")
ORDER = re.compile(r"(?:lock|[sml]fence|clflush(?:opt)?|clwb|xchg\s+.*\[)\b")
DRIVER_PREFIXES = ("sceAgc", "sceGnm", "sceVideoOut")
SUBMIT_HELPER = "radv_ps5_submit_dcb"


def command(*args):
    return subprocess.check_output(args, text=True).splitlines()


def describe_transfer(transfer, function, imports):
    op, operand = transfer.groups()
    direct = re.match(r"(?:0x)?[0-9a-f]+(?:\s|$)", operand)
    label = re.search(r"<([^>]+)>", operand)
    target = label.group(1) if label else ""
    base = target.split("+", 1)[0]
    if op.startswith("jmp") and direct and base == function:
        return None
    kind = "direct" if direct else "indirect"
    if target.removesuffix("@plt") in imports:
        kind += " import"
    return kind


def audit(elf, function, imports, full, follow=None):
    lines = command("objdump", "-d", "-Mintel", "--no-show-raw-insn",
                    "--disassemble=" + function, elf)
    instructions = [match.groups() for line in lines if (match := INSN.match(line))]
    if not instructions:
        print(f"{function}: missing symbol or no instructions", file=sys.stderr)
        return False

    print(f"\n{function}  instructions={len(instructions)}")
    for pc, asm in instructions:
        kind = ""
        if transfer := TRANSFER.fullmatch(asm):
            kind = describe_transfer(transfer, function, imports) or ""
            if follow is not None and asm.endswith(f"<{SUBMIT_HELPER}>") and SUBMIT_HELPER not in follow:
                follow.append(SUBMIT_HELPER)
        elif asm.startswith("lea ") and asm.endswith("<radv_ps5_submit>"):
            kind = "target address"
        elif ORDER.match(asm):
            kind = "ordering/cache"
        if kind or full:
            print(f"  {pc:>10}  {kind:<16} {asm}")
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("symbols", nargs="*", help="override the default submit, wait and flip functions")
    parser.add_argument("--full", action="store_true", help="include argument setup and local branches")
    args = parser.parse_args()
    elf = args.elf.resolve()
    try:
        with elf.open("rb") as stream:
            header = stream.read(20)
            if header[:6] != b"\x7fELF\x02\x01" or header[18:] != b"\x3e\x00":
                parser.error("expected a little-endian x86-64 ELF")
            stream.seek(0)
            digest = hashlib.sha256()
            for chunk in iter(lambda: stream.read(1024 * 1024), b""):
                digest.update(chunk)
        print(f"{elf}\nsha256={digest.hexdigest()}")
        imports = {line.split()[-1] for line in command("nm", "-u", elf) if line.strip()}
        for prefix in DRIVER_PREFIXES:
            names = sorted(name for name in imports if name.startswith(prefix))
            print(f"{prefix} imports ({len(names)}):", " ".join(names))
        print("Static instruction sites only. Addresses are ELF virtual addresses.")
        # Only trace-enabled builds may have a separate sampled submit function.
        # Respect explicit symbol selections and follow the helper once by default.
        follow = [] if not args.symbols else None
        results = [audit(elf, symbol, imports, args.full, follow) for symbol in args.symbols or PATHS]
        if follow:
            results.extend(audit(elf, symbol, imports, args.full) for symbol in follow)
        return 0 if all(results) else 1
    except (OSError, subprocess.CalledProcessError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    sys.exit(main())
