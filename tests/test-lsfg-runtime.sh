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
# Permit checking the new scheduler before rebuilding the cached source.
if ! grep -q '^bool plan(' "$src/pw_lsfg.cpp"; then
    patch --batch --forward --silent --reject-file=- --no-backup-if-mismatch \
        -o "$work/pw_lsfg.cpp" "$src/pw_lsfg.cpp" \
        < patches/prospero-win/0546-PC5-LSFG-dependencies.patch
fi
flags=(-std=c++17 -O2 -g -fno-rtti -fno-exceptions -Wall -Wextra -Werror -Wno-missing-field-initializers)
"${CXX:-c++}" "${flags[@]}" -I"$work" -I"$src" -Ititle -Itools/pc5-lsfg \
    tests/test_pc5_lsfg_runtime.cpp -ldl -pthread -o "$work/check"
pack=$B/pc5-lsfg/lsfg4.ngp
if [[ ! -f $pack ]]; then
    "$work/check"
    echo "LSFG: no private pack, skipped offscreen GPU tests"
    exit 0
fi
export MESA_SHADER_CACHE_DISABLE=true
"$work/check" "$pack" 2>&1 | tee "$work/result.log"
if grep -Eq 'Validation Error|SYNC-HAZARD|VUID-' "$work/result.log"; then
    exit 1
fi
