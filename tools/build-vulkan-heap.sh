#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Prepare only libvulkan.prx's allocator translation units. Neither the SDK
# checkout nor its installed libps5platform.a changes for the other modules.
set -euo pipefail
here=$(realpath -- "$(dirname -- "$0")/..")
source_dir=$1/platform/src
out=$2
mkdir -p "$out"
for unit in heap dlmalloc/malloc; do
    name=${unit##*/}
    patch --batch --forward --silent --fuzz=0 --no-backup-if-mismatch --reject-file=- \
        --output="$out/$name.c" "$source_dir/$unit.c" < "$here/patches/vulkan-heap/$name.patch"
done
# Keep the SDK's version, lock mode, FOOTERS, page size and alignment.
# Resolve the quoted include relative to the generated malloc.c.
test "$(tail -n 1 "$source_dir/dlmalloc/mspace.c")" = '#include "malloc.c"'
sed '$d' "$source_dir/dlmalloc/mspace.c" > "$out/mspace.c"
printf '%s\n' '#include "malloc.c"' >> "$out/mspace.c"
