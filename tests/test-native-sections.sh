#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
source_dir=$1
vm="$source_dir/dlls/ntdll/unix/virtual.c"
mapping="$source_dir/server/mapping.c"
work=$(mktemp -d)
trap 'rm -f "$work/sections.inc" "$work/test" && rmdir "$work"' EXIT
sed -n '/^static inline int ps5_image_source_fd( /,/^}/p
        /^static inline BOOL ps5_section_is_dmem( /,/^}/p
        /^static NTSTATUS ps5_read_pe_header( /,/^}/p
        /^static NTSTATUS map_pe_header( /,/^}/p' "$vm" > "$work/sections.inc"
test "$(grep -c 'removable, image_fd )' "$vm")" -eq 2
test "$(grep -c 'section_pread( ' "$mapping")" -eq 5
test "$(grep -c 'section_pwrite( ' "$mapping")" -eq 2
grep -q 'image_fd = ps5_image_source_fd( fd, ptr, header_size );' "$vm"
grep -q 'if (ps5_section_is_dmem( fd, image_fd ))' "$vm"
grep -q 'ssize_t got = __real_pread( fd, map_addr + done' "$vm"
read -ra flags <<< "${CFLAGS:--O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all}"
"${CC:-cc}" -std=gnu11 -Wall -Wextra -Werror "${flags[@]}" -UNDEBUG -I"$work" \
    "$(dirname "$0")/test-native-sections.c" -o "$work/test"
images=()
for pe in "$source_dir"/../pe/{i386,x86_64}-windows/ntdll.dll; do
    if [[ -f $pe ]]; then images+=("$pe"); fi
done
timeout 12 "$work/test" "${images[@]}"
