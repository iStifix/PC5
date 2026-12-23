#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Exercise the title's GDI loop with the real box, blank detector and scaler.
set -eu
pw=$1
src="$pw/native/wine64_main.c"
work=$(mktemp -d)
trap 'rm -f "$work/loop.inc" "$work/test" && rmdir "$work"' EXIT
grep -q 'wine_dlsym(NULL, "pw_pc5_flips")' "$src"
sed -n '/^typedef struct VulkanFrames {/,/^} VulkanFrames;/p
        /^enum { PW_WINE64_SPINNER_DELAY_MS/,/^static int show_scaled(/ {
            /^static int show_scaled(/!p
        }' "$src" > "$work/loop.inc"
read -ra flags <<< "${CFLAGS:--O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all}"
"${CC:-cc}" -std=gnu11 -Wall -Wextra -Werror "${flags[@]}" -UNDEBUG -pthread \
    -Wno-misleading-indentation -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -I"$work" -I"$pw/native" -I"$pw/src" \
    "$(dirname "$0")/test-native-gdi.c" "$pw/native/pw_wine_display.c" "$pw/native/pw_videoout_ps5.c" \
    "$pw/src/pw_spinner.c" "$pw/src/pw_present.c" -o "$work/test"
timeout 20 "$work/test"
