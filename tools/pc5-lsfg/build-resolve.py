#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compile the two PC5 edge filters. Both are independent of the private LSFG graph."""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def main():
    source = Path(__file__).with_name("resolve.comp")
    lines = ["/* Generated from PC5 resolve.comp. */", "#pragma once", "#include <stdint.h>"]
    with tempfile.TemporaryDirectory(prefix="pc5-resolve-") as folder:
        raw, opt = (Path(folder) / name for name in ("raw.spv", "opt.spv"))
        for mode, name in enumerate(("sdr", "pq")):
            subprocess.run(["glslangValidator", "-V", "--target-env", "vulkan1.1",
                            f"-DPC5_HDR={mode}", str(source), "-o", str(raw)], check=True)
            subprocess.run(["spirv-opt", "-Os", "--strip-debug", "--target-env=vulkan1.1",
                            str(raw), "-o", str(opt)], check=True)
            subprocess.run(["spirv-val", "--target-env", "vulkan1.1", str(opt)], check=True)
            code = [f"0x{w:08x}" for w, in struct.iter_unpack("<I", opt.read_bytes())]
            lines.append(f"static constexpr uint32_t pc5_resolve_{name}[] = {{")
            lines.extend("    " + ", ".join(code[i:i+8]) + "," for i in range(0, len(code), 8))
            lines.append("};")
    Path(sys.argv[1]).write_text("\n".join(lines) + "\n", encoding="ascii")


if __name__ == "__main__":
    main()
