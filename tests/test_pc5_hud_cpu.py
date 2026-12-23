#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the title's PS5 CPU providers and HUD sampler in Release and Trace."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    title = Path(__file__).resolve().parents[1] / "title"
    ps5 = (title / "pc5_game_ps5.c").read_text()
    game = (title / "pc5_game.c").read_text()
    with tempfile.TemporaryDirectory(prefix="pc5-hud-cpu-") as tmp:
        folder = Path(tmp)
        (folder / "cursor.inc").write_text(
            ps5[ps5.index("static uint32_t *cursor_images;"):ps5.index("static int cursor_magnify(")])
        cursor = folder / "cursor"
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2",
                        "-UNDEBUG", "-I", folder, Path(__file__).with_name("test_pc5_cursor.c"),
                        "-o", cursor], check=True, timeout=30)
        subprocess.run([cursor], check=True, timeout=10)
        (folder / "hud_cpu.inc").write_text(
            ps5[ps5.index("static unsigned cpu_ticks("):ps5.index("/* The console's kernel message buffer")] +
            ps5[ps5.index("static unsigned thread_times("):ps5.index("static int temperature(")] +
            game[game.index("unsigned pc5_game_overlay_lines("):game.index("void pc5_game_hud(")])
        flags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        exe = folder / "test"
        for trace in (0, 1):
            subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
                            *flags, "-UNDEBUG", "-D_DEFAULT_SOURCE", f"-DPC5_TRACE={trace}", "-I", folder,
                            "-I", title, "-I", Path(sys.argv[1]) / "wine/ps5", Path(__file__).with_suffix(".c"),
                            "-o", exe], check=True, timeout=30)
            for first in ("cpu", "threads"):
                subprocess.run([exe, first], check=True, timeout=10)


if __name__ == "__main__":
    main()
