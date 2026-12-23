/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include "pw_videoout_ps5.h"
#include "pw_wine_display.h"
#include "pw_spinner.h"

enum { W = 128, H = 72, PW_WINE64_MAX_FRAME = W * H * 4 };
static uint8_t store[PW_WINE64_MAX_FRAME], frame_shown[PW_WINE64_MAX_FRAME];
static uint32_t tiled[PW_VIDEOOUT_PS5_FRAME_BYTES / 4], source[W * H];
static PwWineFrameBox frames;
static uint64_t seen, flips;
static int idle, status, refuse_draw, flip_during_draw;
static unsigned drawn, submits, idle_checks, logs;
static int get_idle(void) { ++idle_checks; return idle; }
static uint64_t get_flips(void) { return flips; }
static int submit(const void *pixels, uint64_t bytes, uint32_t width, uint32_t height)
{
    assert(pixels == tiled && bytes == sizeof(tiled));
    assert(width == PW_VIDEOOUT_PS5_WIDTH && height == PW_VIDEOOUT_PS5_HEIGHT);
    assert(idle && !pthread_mutex_trylock(&frames.lock));
    assert(!pthread_mutex_unlock(&frames.lock));
    ++submits;
    if (!status) ++flips;
    return status;
}
static void test_log(const char *fmt, ...)
{
    char line[240];
    va_list ap;
    va_start(ap, fmt);
    int len = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    assert(len > 0 && (size_t)len < sizeof(line));
    if (strstr(line, "gdi ")) ++logs;
}
static int draw(const PwPresentFrame *frame, int scaling, uint32_t bg, uint32_t *out)
{
    ++drawn;
    if (flip_during_draw) ++flips;
    if (refuse_draw) return -1;
    return pw_videoout_ps5_draw_scaled(frame, scaling, bg, out);
}
#define PS5LOG_LOG test_log
#define pw_videoout_ps5_draw_scaled draw
#include "loop.inc"

static VulkanFrames vf;
static Loading loading;
static uint32_t spinner[PW_SPINNER_WIDTH * PW_SPINNER_HEIGHT];
static void reset(void)
{
    vf = (VulkanFrames){ .tiled = tiled, .idle = get_idle, .show_tiled = submit, .flips = get_flips };
    loading = (Loading){.pixels = spinner};
    idle = 1;
    status = refuse_draw = 0;
    drawn = submits = logs = 0;
}
static void put(uint32_t pixel)
{
    for (unsigned i = 0; i < W * H; ++i) source[i] = pixel;
    assert(!pw_wine_frame_box_put(&frames, source, W, H, W * 4));
}
static int tick(uint64_t ms)
{
    unsigned before = submits, checks = idle_checks;
    int shown = vulkan_frames_show(&vf, &seen, PW_PRESENT_SCALE_FIT, &loading, ms * 1000000, 0);
    assert(submits - before <= 1 && idle_checks == checks + 1);
    return shown;
}
static void retry(int first)
{
    reset();
    put(0x363636);
    status = first;
    assert(!tick(1000) && vf.pending_ms == 16 && drawn == 1 && loading.content);
    assert(tiled[0] == 0xff363636);
    memset(frame_shown, 0, sizeof(frame_shown));
    assert(!tick(1015) && submits == 1);
    status = -2;
    assert(!tick(1016) && vf.pending_ms == 32 && submits == 2);
    status = 0;
    assert(!tick(1047) && tick(1048) && submits == 3 && vf.shown == 1);
    assert(!vf.pending_ms && !tick(2000) && drawn == 1 && tiled[0] == 0xff363636);
    assert(vf.busy == (first == 1) && vf.failed == (first == -2 ? 2u : 1u));
}
static void replace_or_cancel(void)
{
    reset();
    put(0x303030);
    status = -2;
    assert(!tick(1000));
    put(0x505050);
    status = 0;
    assert(tick(1001) && drawn == 2 && submits == 2 && tiled[0] == 0xff505050);
    assert(!tick(1200) && !vf.pending_ms);
    reset();
    put(0x303030);
    status = 1;
    assert(!tick(1000));
    idle = 0;
    assert(!tick(1001) && !vf.pending_ms);
    idle = 1;
    status = 0;
    assert(!tick(1300) && submits == 1);
    put(0x303030);
    status = -2;
    assert(!tick(1400) && vf.pending_ms);
    put(0);
    assert(!tick(1416) && !vf.pending_ms && vf.kept == 1 && submits == 2);
    assert(!tick(1500) && submits == 2);
    put(0x303030);
    assert(!tick(2000) && vf.pending_ms);
    ++flips;
    status = 0;
    assert(!tick(2300) && !vf.pending_ms && submits == 3);
    reset();
    vf.flips = NULL;
    put(0x404040);
    status = -2;
    assert(!tick(2500) && !tick(2650) && submits == 1 && !vf.pending_ms);
    put(0x404040);
    assert(!tick(2800) && !tick(2799) && !vf.pending_ms);
}
static void terminal_and_loading(void)
{
    reset();
    put(0x454545);
    status = -3;
    assert(!tick(1000) && !tick(2000) && submits == 1 && !vf.pending_ms);
    put(0x454545);
    status = -2;
    assert(!tick(2100) && vf.pending_ms);
    status = -1;
    assert(!tick(2116) && !vf.pending_ms && submits == 3);
    refuse_draw = 1;
    put(0x353535);
    assert(!tick(2200) && !vf.pending_ms && submits == 3);
    reset();
    status = -2;
    assert(!tick(1000) && !tick(1016) && drawn == 1 && submits == 1 && !vf.pending_ms);
    assert(!tick(1083) && drawn == 2 && submits == 2 && loading.step == 2);
    put(0x404040);
    assert(!tick(1090) && vf.pending_ms);
    for (unsigned n = 0; n < 1024; ++n) assert(!tick(1100 + 16 * n));
    assert(vf.pending_ms == 256 && drawn == 3 && submits > 64 && submits < 80 && logs <= 8);
    status = 0;
    assert(tick(30000) && drawn == 3 && logs <= 8 && !vf.pending_ms);
}
static void interleaving(void)
{
    reset();
    put(0x303030);
    status = 2;
    assert(!tick(1000) && vf.busy == 1 && !vf.failed && !vf.pending_ms);
    assert(!tick(1250) && submits == 1);
    put(0x404040);
    status = 1;
    assert(!tick(1300) && vf.pending_ms);
    status = 2;
    assert(!tick(1316) && !vf.pending_ms && vf.busy == 3);
    put(0x505050);
    status = -4;
    assert(!tick(1400) && !vf.pending_ms && vf.failed == 1);
    put(0x555555);
    flip_during_draw = 1;
    status = -2;
    assert(!tick(1600) && vf.pending_ms);
    flip_during_draw = 0;
    status = 0;
    assert(!tick(1900) && !vf.pending_ms && submits == 5);
}
int main(void)
{
    assert(!pw_wine_frame_box_init(&frames, store, sizeof(store)));
    retry(-2);
    retry(1);
    replace_or_cancel();
    terminal_and_loading();
    interleaving();
    pw_wine_frame_box_destroy(&frames);
    puts("GDI: one-shot retry, tiled reuse, replacement, blank, swapchain and bounded backoff OK");
    return 0;
}
