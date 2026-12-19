#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Pass the generated Wine source root as the first argument.
set -eu
driver=$1/dlls/win32u/ps5drv.c
exe=$(mktemp)
trap 'rm -f -- "$exe"' EXIT
grep -Fq 'view = view_rect();' "$driver"
grep -Fq 'shown = view;' "$driver"
grep -Fq 'get_class_long( hwnd, GCW_ATOM, FALSE ) == WC_DIALOG' "$driver"
{
cat <<'EOF'
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int INT, BOOL;
typedef unsigned UINT;
typedef unsigned UINT32;
typedef struct { int x, y; } POINT;
typedef unsigned long long UINT64;
typedef struct { int left, top, right, bottom; } RECT;
static struct { RECT visible; BOOL shown, dialog; } windows[2];
static RECT content;
static RECT view;
static UINT32 desktop[2560 * 1440], packed[960 * 540];
static UINT32 *screen = desktop, *frame = packed;
static int show_cursor, calls;
static BOOL cursor_shown(void) { return show_cursor; }
static void draw_cursor(UINT32 *out, POINT origin, INT width, INT height)
{
    assert(origin.x == 800 && origin.y == 450 && width == 960 && height == 540);
    out[0] = 44;
}
static int receive(const void *data, UINT width, UINT height, UINT stride)
{
    const UINT32 *pixels = data;
    assert(width == 960 && height == 540 && stride == (show_cursor ? 960 : 2560) * 4);
    assert(pixels == (show_cursor ? packed : desktop + 450 * 2560 + 800));
    assert(pixels[0] == (show_cursor ? 44u : 27u));
    assert(pixels[539 * (stride / 4) + 959] == 11);
    ++calls;
    return 0;
}
static int (*present_frame)(const void *,UINT,UINT,UINT) = receive;
static BOOL view_windows = 1;
static UINT window_count = 2, screen_width = 1920, screen_height = 1080;
#define FALSE 0
#define TRUE 1
#define min(a,b) ((a)<(b)?(a):(b))
#define max(a,b) ((a)>(b)?(a):(b))
#define SetRect(r,x,y,w,h) (*(r)=(RECT){x,y,w,h})
static void union_rect(RECT *dst, const RECT *a, const RECT *b)
{
    *dst = a->left == a->right ? *b : (RECT){min(a->left,b->left),min(a->top,b->top),
                                             max(a->right,b->right),max(a->bottom,b->bottom)};
}
static int intersect_rect(RECT *dst, const RECT *a, const RECT *b)
{
    *dst = (RECT){max(a->left,b->left),max(a->top,b->top),
                  min(a->right,b->right),min(a->bottom,b->bottom)};
    return dst->left < dst->right && dst->top < dst->bottom;
}
EOF
sed -n '/^static const RECT \*mode_window(void)/,/^}/p
        /^static RECT view_rect(void)/,/^}/p
        /^static void present_screen(void)$/,/^}/p
        /^static INT shown_motion(/,/^}/p' "$driver"
cat <<'EOF'
static void expect(int l, int t, int r, int b)
{
    RECT out = view_rect();
    assert(out.left == l && out.top == t && out.right == r && out.bottom == b);
}
int main(void)
{
    content = (RECT){0,0,1920,1080};
    windows[0].visible = (RECT){806,445,1114,636};
    windows[0].shown = windows[0].dialog = 1;
    expect(480,270,1440,810);
    RECT view = view_rect();
    assert(shown_motion(960,1000,view.left,view.right,screen_width) == 479);
    assert(shown_motion(540,-1000,view.top,view.bottom,screen_height) == -270);
    windows[0].dialog = 0;
    expect(806,445,1114,636);
    windows[0].dialog = windows[1].shown = 1;
    windows[1].visible = (RECT){700,400,900,500};
    expect(700,400,1114,636);
    windows[1].shown = 0;
    windows[0].visible = (RECT){1900,1050,2100,1160};
    expect(960,540,1920,1080);
    windows[0].visible = (RECT){200,100,1450,980};
    expect(200,100,1450,980);
    view_windows = 0;
    expect(0,0,1920,1080);
    view_windows = 1;
    content = (RECT){10,20,810,520};
    windows[0].visible = (RECT){12,21,320,212};
    expect(10,20,810,520);
    windows[0].visible = (RECT){0,0,800,500};
    expect(0,0,800,500);
    content = (RECT){0,0,2560,1440};
    screen_width = 2560;
    screen_height = 1440;
    windows[0].visible = content;
    windows[0].dialog = 0;
    windows[1].visible = (RECT){1126,625,1434,816};
    windows[1].shown = windows[1].dialog = 1;
    expect(800,450,1760,990);
    desktop[450 * 2560 + 800] = 27;
    desktop[989 * 2560 + 1759] = 11;
    present_screen();
    assert(!packed[0] && calls == 1);
    show_cursor = 1;
    present_screen();
    assert(packed[0] == 44 && calls == 2 && desktop[450 * 2560 + 800] == 27);
    windows[1].visible = (RECT){0,0,900,710};
    expect(0,0,960,710);
    windows[1].shown = 0;
    expect(0,0,2560,1440);
    windows[1].shown = 1;
    windows[0].visible = (RECT){0,0,1920,1200};
    expect(0,0,1920,1200);
    puts("Wine PS5 dialog placement, cropping and cursor bounds passed");
}
EOF
} | cc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -x c - -o "$exe"
"$exe"
