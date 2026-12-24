#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build the staged Wine entry point with deterministic kernel responses.
set -eu
sync_c="$1/dlls/ntdll/unix/sync.c"
work=$(mktemp -d)
trap 'rm -f "$work/delay.inc" "$work/test" "$work/qpc.inc" "$work/qpc" && rmdir "$work"' EXIT
sed -n '/^static .*NTSTATUS ps5_delay_.*( /,/^}/p; /^NTSTATUS WINAPI NtDelayExecution( /,/^}/p' \
    "$sync_c" > "$work/delay.inc"
grep -q '^static NTSTATUS ps5_delay_relative( ' "$work/delay.inc"
read -ra flags <<< "${CFLAGS:--O2}"
for telemetry in 0 1; do
    "${CC:-cc}" -std=gnu11 -Wall -Wextra -Werror "${flags[@]}" -UNDEBUG -I"$work" \
        -DPC5_TELEMETRY="$telemetry" "$(dirname "$0")/test-native-time.c" -o "$work/test"
    timeout 10 "$work/test"
done

sed -n '/^BOOL WINAPI DECLSPEC_HOTPATCH RtlQueryPerformanceCounter( /,/^}/{
    s/.*__asm__ volatile( "lfence; rdtsc".*/            mock_tsc( \&lo, \&hi );/
    p
}' "$1/dlls/ntdll/time.c" > "$work/qpc.inc"
test "$(grep -c 'mock_tsc(' "$work/qpc.inc")" -eq 2
grep -q '__atomic_store_n( &gate, 0, __ATOMIC_RELEASE )' "$work/qpc.inc"
"${CC:-cc}" -std=gnu11 -Wall -Wextra -Werror "${flags[@]}" -UNDEBUG -pthread \
    -I"$work" -I"$1/dlls/ntdll" "$(dirname "$0")/test-native-time-qpc.c" -o "$work/qpc"
timeout 15 "$work/qpc"
