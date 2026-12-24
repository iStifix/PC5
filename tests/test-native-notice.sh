#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Exercise the exact console implementation without opening a dialog.
set -eu
user=$1/dlls/user32
src=$user/msgbox.c
mode=$(sed -n '1s/^#define PC5_TELEMETRY //p' "$1/dlls/ntdll/exception.c")
[[ $mode == 0 || $mode == 1 ]]
for part in static user_main msgbox; do
    if [[ $mode == 1 ]]; then
        grep -q '^#define PC5_NATIVE_NOTICE 1$' "$user/$part.c"
    else
        ! grep -q '^#define PC5_NATIVE_NOTICE' "$user/$part.c" || exit 1
    fi
    grep -q '^#ifdef PC5_NATIVE_NOTICE$' "$user/$part.c"
done
grep -Fq 'if (ret) pc5_notice_attach();' "$user/user_main.c"
grep -Fq 'if ((style & WS_CHILD) && len >= 8 && len < buf_size)' "$user/static.c"
grep -Fq 'pc5_notice_static( hwnd, text, len );' "$user/static.c"
work=$(mktemp -d)
trap 'rm -f "$work/notice.inc" "$work/test" && rmdir "$work"' EXIT
grep -Fq 'pc5_notice_open( caption, lpszText, lpmb->dwStyle );' "$src"
grep -Fq 'pc5_notice_return( ret );' "$src"
grep -Fq 'msgbox->hwndOwner, MSGBOX_DlgProc, (LPARAM)msgbox);' "$src"
sed -n '/^\/\* PC5_NOTICE_BEGIN \*\//,/^\/\* PC5_NOTICE_END \*\//p' "$src" > "$work/notice.inc"
read -ra flags <<< "${CFLAGS:--O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all}"
"${CC:-cc}" -std=gnu11 -Wall -Wextra -Werror "${flags[@]}" -fshort-wchar -UNDEBUG -pthread -I"$work" \
    "$(dirname "$0")/test-native-notice.c" -o "$work/test"
timeout 10 "$work/test"
