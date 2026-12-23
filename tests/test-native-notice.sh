#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Exercise the exact console implementation without opening a dialog.
set -eu
src=$1/dlls/user32/msgbox.c
work=$(mktemp -d)
trap 'rm -f "$work/notice.inc" "$work/test" && rmdir "$work"' EXIT
grep -q '^#define PC5_NATIVE_NOTICE 1$' "$src"
grep -Fq 'pc5_notice_open( caption, lpszText, lpmb->dwStyle );' "$src"
grep -Fq 'pc5_notice_return( ret );' "$src"
grep -Fq 'msgbox->hwndOwner, MSGBOX_DlgProc, (LPARAM)msgbox);' "$src"
sed -n '/^\/\* PC5_NOTICE_BEGIN \*\//,/^\/\* PC5_NOTICE_END \*\//p' "$src" > "$work/notice.inc"
read -ra flags <<< "${CFLAGS:--O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all}"
"${CC:-cc}" -std=gnu11 -Wall -Wextra -Werror "${flags[@]}" -fshort-wchar -UNDEBUG -pthread -I"$work" \
    "$(dirname "$0")/test-native-notice.c" -o "$work/test"
timeout 10 "$work/test"
