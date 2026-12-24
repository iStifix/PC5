#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise RADV's real slot setters, meta restore and indirect address upload."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def part(text, start, stop, after=""):
    begin = text.index(start, text.index(after))
    return text[begin:text.index(stop, begin)]


def function(text, name):
    begin = text.index("\n" + name + "(")
    return text[text.rindex("\n", 0, begin) + 1:text.index("\n}", begin) + 2] + "\n"


def main():
    root = Path(sys.argv[1]) / "src/amd/vulkan"
    cmd = (root / "radv_cmd_buffer.c").read_text()
    header = (root / "radv_cmd_buffer.h").read_text()
    meta = (root / "meta/radv_meta.c").read_text()
    constants = (root / "radv_constants.h").read_text()
    common = "".join(function(header, name) for name in
                     ("vk_to_bind_point", "radv_get_descriptors_state"))
    common += "".join(function(cmd, name) for name in (
        "radv_set_descriptor_set", "radv_descriptor_get_va", "radv_mark_descriptors_dirty",
        "radv_CmdBindDescriptorBuffersEXT", "radv_upload_indirect_descriptor_sets"))
    common += "static void reset(struct radv_cmd_buffer *cmd_buffer)\n{\n" + part(
        cmd, "   for (unsigned i = 0; i < MAX_BIND_POINTS; i++) {",
        "\n}", "\nradv_reset_cmd_buffer(") + "\n}\n"
    common += "static void save(struct radv_cmd_buffer *cmd_buffer, struct saved *state)\n{\n"
    common += "   unsigned save_flags = state->flags;\n" + part(
        meta, "   if (save_flags & RADV_META_SAVE_DESCRIPTOR_BUFFER_ADDR0)",
        "   if (save_flags & RADV_META_SAVE_CONSTANTS)") + "}\n"
    slots = function(cmd, "radv_set_descriptor_buffer_offsets")
    slots += "static void restore(struct radv_cmd_buffer *cmd_buffer, struct saved *state)\n{\n"
    slots += part(meta, "   if (state->flags & RADV_META_SAVE_DESCRIPTOR_BUFFER_ADDR0)",
                  "   if (state->flags & RADV_META_SAVE_CONSTANTS)", "\nradv_meta_end(") + "}\n"
    entries = function(cmd, "radv_CmdSetDescriptorBufferOffsetsEXT")
    entries += function(cmd, "radv_CmdSetDescriptorBufferOffsets2EXT")

    with tempfile.TemporaryDirectory(prefix="pc5-offsets-") as folder:
        out = Path(folder)
        (out / "limits.inc").write_text("".join(line + "\n" for line in constants.splitlines()
            if line.startswith(("#define MAX_SETS ", "#define MAX_BIND_POINTS "))))
        (out / "common.inc").write_text(common)
        (out / "slots.inc").write_text(slots)
        (out / "entries.inc").write_text(entries)
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        exe = out / "offsets"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-URADV_PS5", "-I", out,
                        Path(__file__).with_suffix(".c"), "-o", exe], check=True)
        subprocess.run([exe], check=True, timeout=6)


if __name__ == "__main__":
    main()
