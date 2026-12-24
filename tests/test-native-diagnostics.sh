#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
pw=$1
work=$(mktemp -d)
trap 'rm -f "$work/check" "$work/producer" && rmdir "$work"' EXIT
read -ra flags <<< "${CFLAGS:--O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all}"
test_src="$(dirname "$0")/test-native-diagnostics.c"
common=(-std=c11 -Wall -Wextra -Werror -pthread -UNDEBUG -I"$pw/native" "${flags[@]}")
"${CC:-cc}" "${common[@]}" "$test_src" -o "$work/check"
timeout 10 "$work/check"
# Run the upstream multi-producer / stalled-writer suite against the
# native path as well, backed by an ordinary unlinked-test directory.
"${CC:-cc}" "${common[@]}" -DPC5_DIAGNOSTICS_INTEGRATION=1 -DPW_DIAGNOSTICS_TESTING=1 \
    -DPW_DIAGNOSTICS_CHUNK=4096 "$test_src" "$pw/tests/test_pw_diagnostics.c" -o "$work/producer"
timeout 30 "$work/producer"
