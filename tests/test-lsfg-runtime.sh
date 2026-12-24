#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Linux test, optionally with the local private PC5 pack and a compute ICD.
set -euo pipefail
B=$(realpath "$1")
root=$(cd "$(dirname "$0")/.." && pwd)
src=$B/prospero-win/wine/ps5
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
cd "$root"
grep -q 'wsi_videoout_lsfg_register(' "$src/pw_lsfg.cpp" || {
    echo "Build the current PC5 wineps5 sources first" >&2
    exit 1
}
flags=(-std=c++17 -O2 -g -fno-rtti -fno-exceptions -Wall -Wextra -Werror -Wno-missing-field-initializers)
"${CXX:-c++}" "${flags[@]}" -I"$work" -I"$src" -Ititle -Itools/pc5-lsfg \
    tests/test_pc5_lsfg_runtime.cpp -ldl -pthread -o "$work/check"
pack=$B/pc5-lsfg/lsfg4.ngp
if [[ ${2:-} == --plan ]]; then
    "$work/check"
    exit 0
elif [[ ! -f $pack ]]; then
    "$work/check"
    echo "LSFG: no private pack, skipped offscreen GPU tests"
    exit 0
fi
export MESA_SHADER_CACHE_DISABLE=true
"$work/check" "$pack" 2>&1 | tee "$work/result.log"
if grep -Eq 'Validation Error|SYNC-HAZARD|VUID-' "$work/result.log"; then
    exit 1
fi
