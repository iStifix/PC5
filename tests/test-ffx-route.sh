#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
B=$(realpath "$1")
wine="$B/prospero-win/.deps/wine-host/install/usr/bin/wine"
test -s "$B/pc5-ffx/pc5_fsr4.dll"
work=$(mktemp -d "$B/pc5-ffx/route.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
export WINEPREFIX="$work/prefix" WINEDEBUG=-all WINEDLLOVERRIDES='mscoree,mshtml='
export XDG_CACHE_HOME="$work/cache"
unset PW_PC5_FSR4
unset DISPLAY WAYLAND_DISPLAY
timeout 45 "$wine" wineboot --init
# Map only a synthetic title directory under the temporary prefix.
app="$work/root/mnt/sandbox/PPSA11018_000/app0/pc5"
mkdir -p "$app"
ln -s "$B/pc5-ffx/pc5_fsr4.dll" "$app/pc5_fsr4.dll"
test -L "$WINEPREFIX/dosdevices/z:"
ln -sfn "$work/root" "$WINEPREFIX/dosdevices/z:"
dir="$WINEPREFIX/drive_c"
flags=(-std=c11 -Wall -Wextra -Werror -O2)
x86_64-w64-mingw32-gcc "${flags[@]}" tests/test_pc5_ffx_route.c -o "$dir/test.exe"
x86_64-w64-mingw32-gcc "${flags[@]}" -shared -DPROVIDER tests/test_pc5_ffx_route.c -o "$dir/amd_fidelityfx_loader_vk.dll"
ln "$dir/amd_fidelityfx_loader_vk.dll" "$dir/tool.dll"
run() { timeout 25 "$wine" 'C:\test.exe' "$@"; }
run amd_fidelityfx_loader_vk.dll 0
export PW_PC5_FSR4='Z:\mnt\sandbox\PPSA11018_000\app0\pc5\pc5_fsr4.dll'
run tool.dll 0
run amd_fidelityfx_loader_vk.dll 1
timeout 15 "$(dirname "$wine")/wineserver" -w
