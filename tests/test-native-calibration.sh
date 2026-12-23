#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
pw=$1
src="$pw/native/wine64_main.c"
work=$(mktemp -d)
trap 'rm -f "$work/native.inc" "$work/test" "$work/legacy" && rmdir "$work"' EXIT
sed -n '/^\/\* PC5_NATIVE_CALIBRATION_BEGIN \*\//,/^\/\* PC5_NATIVE_CALIBRATION_END \*\//p' \
    "$src" > "$work/native.inc"
grep -Fq 'sceKernelGetProcessTimeCounterFrequency()' "$work/native.inc"
sed -n '/if (game->runtime.fast_clock) {/,/^        }/p' "$src" | \
    grep -Fq 'PwTscStatus clock_status = calibration_measure(&sample, &hz);'
read -ra flags <<< "${CFLAGS:--O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all}"
common=(-std=c11 -Wall -Wextra -Werror "${flags[@]}" -UNDEBUG -I"$pw/src" -I"$work")
"${CC:-cc}" "${common[@]}" "$(dirname "$0")/test-native-calibration.c" \
    "$pw/src/pw_tsc_calibrate.c" -o "$work/test"
timeout 10 "$work/test"
"${CC:-cc}" "${common[@]}" "$pw/tests/test_pw_tsc_calibrate.c" \
    "$pw/src/pw_tsc_calibrate.c" -o "$work/legacy"
timeout 10 "$work/legacy"
