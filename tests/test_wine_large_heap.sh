#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Run with the generated Wine source tree (wine-host/source).
set -eu
heap=$1/dlls/ntdll/heap.c
out=$(mktemp -d)
trap 'rm -rf -- "$out"' EXIT
sed -n '/^typedef struct$/{N;N;/SIZE_T .*committed;/{p;:arena;n;p;/^} ARENA_LARGE;/!b arena;};}
        /^static inline void initialize_block(/,/^}/p
        /^static void \*allocate_region(/,/^}/p
        /^#define LARGE_BLOCK_SLACK/,/^static NTSTATUS heap_free_large(/{ /^static NTSTATUS heap_free_large(/!p; }
        /^static NTSTATUS heap_resize_large(/,/^}/p' "$heap" > "$out/large.inc"
cc -std=gnu11 -O1 -g -Wall -Wextra -Werror -I"$out" -fsanitize=address,undefined \
    -fno-sanitize-recover=all "$(dirname "$0")/test_wine_large_heap.c" -o "$out/test"
"$out/test"
