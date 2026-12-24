#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the staged title's pad deadlines with Wine's real state sinks."""
from pathlib import Path
import os
import re
import shlex
import subprocess
import sys
import tempfile


def main():
    root = Path(sys.argv[1]).resolve()
    native = root / "native"
    main_c = (native / "wine64_main.c").read_text()
    game = (Path(__file__).resolve().parents[1] / "title/pc5_game.c").read_text()
    key_start = game.index("uint32_t pc5_game_keyboard(")
    keyboard = game[key_start:game.index("\n}", key_start) + 2]
    window = main_c.split("/* PC5_PAD_WINDOW_BEGIN */")[1].split("/* PC5_PAD_WINDOW_END */")[0]
    tick = int(re.search(r"PW_WINE64_TICK_US = (\d+),", main_c)[1])
    assert tick == 16000
    assert main_c.index("pc5_pad_merge_edges(&pad_window") < main_c.index("pw_wine_game_inputs_held(")
    assert "pc5_game_on && pad_read && pad.core.connected && !close_requested" in main_c
    assert "(set_pad || set_dualsense) && __atomic_load_n(&display_closed," in main_c
    assert main_c.index("const uint32_t close_buttons = pad.core.previous_buttons;") < main_c.index("pc5_pad_wait(&pad_window,")
    assert "(close_buttons & PAD_CLOSE) == PAD_CLOSE" in main_c
    assert "PW_WINE64_TICK_US, &events[count]" in main_c
    with tempfile.TemporaryDirectory(prefix="pc5-pad-") as tmp:
        out = Path(tmp)
        (out / "pad.inc").write_text(keyboard + "\n" + window)
        flags = shlex.split(os.getenv("CFLAGS", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"))
        cmd = [os.getenv("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror", *flags,
               "-ffunction-sections", "-Wl,--gc-sections", "-DPW_PAD_PS5_HOST_TEST", "-UNDEBUG",
               f"-DPW_WINE64_TICK_US={tick}", "-I", out, "-I", native, "-I", root / "src",
               "-I", root / "include", native / "pw_pad_ps5.c", root / "src/pw_pad.c"]
        exe = out / "test"
        subprocess.run([*cmd, native / "pw_players_ps5.c", native / "pw_wine_display.c",
                        root / "wine/ps5/pw_wine_sink.c", Path(__file__).with_suffix(".c"),
                        "-lpthread", "-lm", "-o", exe], check=True)
        subprocess.run([exe], check=True, timeout=6)
        subprocess.run([*cmd, root / "tests/test_pw_pad_ps5.c", "-o", exe], check=True)
        subprocess.run([exe], check=True, timeout=6)


if __name__ == "__main__":
    main()
