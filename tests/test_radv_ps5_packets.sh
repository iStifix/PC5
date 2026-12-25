#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
v=$1
mesa=$v/.deps/work/radv-src
common=$v/.deps/work/radv-build-ps5-release/src/amd/common
work=$(mktemp -d)
trap 'rm -f "$work/fixture.o" "$work/model.o" "$work/verify" "$work/report"; rmdir "$work"' EXIT
flags=(-O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all)
"${CXX:-c++}" -std=c++20 "${flags[@]}" -I"$v/src" -I"$v/host" -c "$v/host/agc/agc_host.cpp" -o "$work/model.o"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror "${flags[@]}" -I"$mesa/src/amd/vulkan/winsys/ps5" \
    -I"$mesa/src/amd/common" -I"$common" -I"$mesa/include" -I"$mesa/src" \
    -idirafter "$v/.deps/native/ps5-payload-sdk/target/include" \
    -c tests/test_radv_ps5_packets.c -o "$work/fixture.o"
"${CXX:-c++}" "${flags[@]}" -Wl,--wrap=sceAgcDcbSetIndexBuffer "$work/fixture.o" "$work/model.o" -o "$work/verify"
"$work/verify" 2>"$work/report" || { cat "$work/report"; exit 1; }
[[ $(grep -c 'encoders=0x7f accepted=1' "$work/report") == 1 ]]
[[ $(grep -c 'accepted=0' "$work/report") == 7 ]]
