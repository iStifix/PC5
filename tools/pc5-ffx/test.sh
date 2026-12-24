#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
B=${1:?usage: test.sh MAIN_BUILD_CACHE}
src=$(cd "$(dirname "$0")" && pwd)
fsr=$src/../pc5-fsr4
dst=$B/pc5-ffx
mkdir -p "$dst"
"${CC:-cc}" -std=c11 -O2 -g -Wall -Wextra -Werror -fno-strict-aliasing \
    -I"$fsr" -I"$B/pc5-fsr4/generated" "$src/test_provider.c" "$src/provider.c" \
    "$fsr/pc5_fsr4.c" "$fsr/prism/fsr4i8_engine.c" -lvulkan -lm -pthread -o "$dst/test_provider"
export MESA_SHADER_CACHE_DISABLE=true
timeout 90 "$dst/test_provider"
