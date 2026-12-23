#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
src="$1/native/wine64_main.c"
work=$(mktemp -d)
trap 'rm -f "$work/title.inc" "$work/test" && rmdir "$work"' EXIT
sed -n '/^\/\* PC5_NATIVE_TITLE_TIME_BEGIN \*\//,/^\/\* PC5_NATIVE_TITLE_TIME_END \*\//p
        /^static void pc5_early_wait(uint32_t ms)/,/^}/p' "$src" > "$work/title.inc"
grep -Fq 'if (!presented) title_sleep(&title_tick);' "$src"
test "$(grep -Fc 'title_sleep(&title_tick);' "$src")" -eq 2
test "$(grep -Fc 'title_sleep(&title_shutdown);' "$src")" -eq 2
grep -Fq 'title_sleep(&title_release);' "$src"
grep -Fq 'for (;;) title_sleep(&title_idle);' "$src"
tick=$(sed -n 's/.* PW_WINE64_TICK_US = \([0-9]*\),.*/\1/p' "$src")
test "$tick" = 16000
read -ra flags <<< "${CFLAGS:--O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all}"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror "${flags[@]}" -UNDEBUG -I"$work" \
    -DPW_WINE64_TICK_US="$tick" "$(dirname "$0")/test-native-title-time.c" -o "$work/test"
timeout 10 "$work/test"
