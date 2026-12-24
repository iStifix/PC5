#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Exercise the standalone resolve on a Vulkan ICD. No private shader data.
set -euo pipefail
ulimit -c 0
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
for hdr in 0 1; do
    glslangValidator --quiet -V --target-env vulkan1.1 -DPC5_HDR="$hdr" \
        -o "$work/raw.spv" tools/pc5-lsfg/resolve.comp
    spirv-opt -Os --strip-debug --target-env=vulkan1.1 "$work/raw.spv" -o "$work/$hdr.spv"
    spirv-val --target-env vulkan1.1 "$work/$hdr.spv"
done
"${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror -Wno-missing-field-initializers -UNDEBUG \
    tests/test_pc5_lsfg_ghost.c -lvulkan -o "$work/check"
export MESA_SHADER_CACHE_DISABLE=true
timeout 30 "$work/check" "$work/0.spv" "$work/1.spv" 2>&1 | tee "$work/result"
if grep -Eq 'Validation Error|SYNC-HAZARD|VUID-' "$work/result"; then exit 1; fi
