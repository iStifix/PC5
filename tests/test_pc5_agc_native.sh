#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
pw=${1:?usage: test_pc5_agc_native.sh PROSPERO_WIN}
work=$(mktemp -d)
trap 'rm -f "$work/test" "$work/release.inc" "$work/owner.inc" && rmdir "$work"' EXIT
# Use the actual title callback and the main-loop handoff, not a second state machine.
src="$pw/native/wine64_main.c"
sed -n '/^static const struct timespec title_release =/p
        /^static int display_request,/p
        /^static int wine_close_display(PwVideoOutPs5 \*video)/,/^}/p
        /^    static PwWineStart start;/{n;p;}
        /^static int wine_release_display(void \*context)/,/^}/p' "$src" > "$work/release.inc"
sed -n '/^        if (__atomic_load_n(&display_request, __ATOMIC_ACQUIRE) == 1 &&/,/^        if (video_status == PW_OK && frame_shown)/ {
            /^        if (video_status == PW_OK && frame_shown)/!p
        }' "$src" > "$work/owner.inc"
test -s "$work/owner.inc"
read -ra flags <<< "${CFLAGS:--O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all}"
"${CC:-cc}" -std=gnu11 -Wall -Wextra -Werror -UNDEBUG "${flags[@]}" \
    -pthread -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -I"$work" -I"$pw/native" -I"$pw/src" -I"$pw/wine/ps5" \
    "$(dirname "$0")/test_pc5_agc_native.c" \
    "$pw/src/pw_present.c" -o "$work/test"
timeout 30 "$work/test"
