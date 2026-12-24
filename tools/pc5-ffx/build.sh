#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
B=${1:?usage: build.sh MAIN_BUILD_CACHE}
src=$(cd "$(dirname "$0")" && pwd)
fsr=$src/../pc5-fsr4
vkd=$B/vkd3d-proton-source
dst=$B/pc5-ffx
idl=$dst/idl
mkdir -p "$idl"
test -s "$B/pc5-fsr4/generated/pc5_fsr4_data.h"
# Use the IDL in the pinned VKD3D tree. A package-only build may not
# have a Meson build directory or previously generated COM headers.
for file in "$vkd"/include/vkd3d_*.idl; do
    name=${file##*/}
    [[ $name != vkd3d_unknown.idl ]] || continue
    x86_64-w64-mingw32-widl -h -o "$idl/${name%.idl}.h" "$file"
done
flags=(-std=c11 -DPC5_TELEMETRY="${PC5_TELEMETRY:-1}" -O2 -Wall -Wextra -Werror -fno-strict-aliasing -I"$fsr"
       -I"$B/pc5-fsr4/generated" -I"$vkd/khronos/Vulkan-Headers/include")
cc=x86_64-w64-mingw32-gcc
"$cc" "${flags[@]}" -I"$vkd/include" -I"$idl" -c "$src/provider.c" -o "$dst/provider.o"
"$cc" "${flags[@]}" -c "$fsr/pc5_fsr4.c" -o "$dst/fsr4.o"
"$cc" "${flags[@]}" -c "$fsr/prism/fsr4i8_engine.c" -o "$dst/prism.o"
"$cc" -shared -static-libgcc -Wl,--no-insert-timestamp,--exclude-all-symbols -s \
    "$dst/provider.o" "$dst/fsr4.o" "$dst/prism.o" -o "$dst/pc5_fsr4.dll"
exports=$(x86_64-w64-mingw32-objdump -p "$dst/pc5_fsr4.dll")
for name in ffxCreateContext ffxDestroyContext ffxConfigure ffxQuery ffxDispatch pc5FfxBind pc5FfxStats; do
    grep -Eq "[[:space:]]$name$" <<< "$exports"
done
grep -E 'DLL Name:' <<< "$exports"
if grep -Eqi 'DLL Name:.*(winpthread|libgcc|vulkan|d3d12)' <<< "$exports"; then exit 1; fi
printf '%s\n' "$dst/pc5_fsr4.dll"
