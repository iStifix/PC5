#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
src=$(cd "$(dirname "$0")" && pwd)
cache=${1:?usage: test.sh path/to/pc5-fsr4-cache}
python3 -B "$src/build.py" --out "$cache/generated" --offline
flags=(-std=c11 -Wall -Wextra -Werror -O2 -UNDEBUG -fno-strict-aliasing -I"$cache/generated")
"${CC:-cc}" "${flags[@]}" -fsanitize=address,undefined -fno-sanitize-recover=all \
    "$src/test_models.c" "$src/prism/fsr4i8_engine.c" -o "$cache/test_models"
timeout 20 "$cache/test_models"
if [[ ${PC5_FSR4_VULKAN_TEST:-1} == 1 ]]; then
    "${CC:-cc}" "${flags[@]}" "$src/pc5_fsr4.c" "$src/test_vulkan.c" "$src/prism/fsr4i8_engine.c" \
        -lvulkan -o "$cache/test_vulkan"
    export MESA_SHADER_CACHE_DIR="$cache/mesa"
    if [[ -z ${VK_ICD_FILENAMES:-} && -f /usr/share/vulkan/icd.d/lvp_icd.json ]]; then
        export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json
    fi
    timeout 60 "$cache/test_vulkan"
fi
