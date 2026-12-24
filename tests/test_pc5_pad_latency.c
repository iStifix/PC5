/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "pw_players_ps5.h"
#include "pw_wine_display.h"

enum { MS = 1000000, PAD_CREATE = 1, PAD_TOUCHPAD = 0x100000, CROSS = 0x4000, PC5_KEYBOARD_TEXT = 32 };
static unsigned opens;
static int keyboard(uint16_t *text, unsigned size)
{
    assert(text && size == PC5_KEYBOARD_TEXT);
    ++opens;
    return -1;
}
typedef struct Pc5GameSession {
    uint32_t keyboard_taken, keyboard_length, keyboard_typed;
    int keyboard_open, create_kept, two_finger_key;
    uint16_t keyboard_text[PC5_KEYBOARD_TEXT];
    struct {
        int (*keyboard_open)(uint16_t *, unsigned);
        int (*keyboard_state)(void), (*keyboard_close)(void);
    } ops;
} Pc5GameSession;
static Pc5GameSession pc5_game;
#define say(...) ((void)0)

static uint64_t time_ns, start, overhead, delays[4], samples[4];
static int64_t extra_sleep;
static unsigned reads[4], sleeps, reports, xinput, disconnected;
static int scenario;
static uint64_t now_ns(void) { return time_ns; }
static void title_sleep(const struct timespec *ts)
{
    assert(sleeps < 4 && !ts->tv_sec && ts->tv_nsec > 0 && ts->tv_nsec <= 16 * MS);
    delays[sleeps++] = ts->tv_nsec;
    time_ns += ts->tv_nsec + extra_sleep;
    extra_sleep = 0;
}
#include "pad.inc"

enum { TAP, EMPTY, EDGE, INTERCEPT, DROP, SAME, BATCH };
static int read_batch(int handle, PwPadPs5Data *raw, int count)
{
    assert(handle >= 0 && handle < 4 && count == PW_PAD_PS5_BATCH);
    unsigned n = reads[handle]++;
    assert(n < 4);
    if (!handle) samples[n] = time_ns - start;
    if (scenario == EMPTY) return 0;
    if (scenario == DROP) return -1;
    *raw = (PwPadPs5Data){ .connected = 1, .connected_count = 1, .buttons = CROSS,
        .left_stick = {255, 128}, .right_stick = {128, 128}, .timestamp = time_ns / 1000,
        .angular_velocity = {1.0f, 2.0f, 3.0f} };
    if (scenario == TAP && n) raw->buttons = 0;
    if (scenario == EDGE) {
        raw->buttons = n ? 0 : PAD_TOUCHPAD | PAD_CREATE;
        raw->touch_data.fingers = 2;
    }
    if (scenario == INTERCEPT) raw->buttons |= 0x80000000u;
    if (scenario == BATCH) {
        for (int i = 1; i < count; ++i) {
            raw[i] = *raw;
            raw[i].timestamp += i;
            raw[i].l2 = (uint8_t)i;
            if (i & 1) raw[i].buttons = 0;
        }
        return count;
    }
    return 1;
}
static void direct_dual(const PwDualSenseState *value)
{
    ++reports;
    disconnected += !value;
    pw_wine_set_dualsense(value);
    PwDualSenseState observed;
    assert(pw_wine_dualsense(&observed) == !!value);
    if (value) {
        assert(observed.timestamp_us == value->timestamp_us && observed.buttons == value->buttons);
        if (scenario == EDGE || scenario == INTERCEPT) assert(!observed.buttons);
        if (scenario == TAP) assert(observed.buttons == (reports == 1 ? CROSS : 0));
    }
    time_ns += overhead;
}
static void direct_xinput(const PwWinePad *value)
{
    ++xinput;
    pw_wine_set_pad(value);
    PwWinePad observed;
    assert(pw_wine_pad(&observed) == !!value);
    if (value) {
        assert(value->buttons == observed.buttons);
        if (scenario == EDGE || scenario == INTERCEPT) assert(!observed.buttons);
        if (scenario == TAP) assert(observed.buttons == (xinput == 1 ? 0x1000 : 0));
    }
}
static PwPadPs5 reset(int mode)
{
    start = time_ns = 1000ull * MS;
    extra_sleep = 0;
    overhead = 0;
    scenario = mode;
    memset(reads, 0, sizeof(reads));
    sleeps = reports = xinput = opens = disconnected = 0;
    pc5_game = (Pc5GameSession){ .create_kept = 1, .ops.keyboard_open = keyboard };
    PwPadPs5 pad = { .opened = 1, .core.connected = 1, .ops.pad_read = read_batch };
    return pad;
}
static void input(void)
{
    Pc5PadWindow w = {.dualsense = direct_dual, .xinput = direct_xinput};
    PwPadPs5 pad = reset(TAP);
    overhead = 500000;
    pc5_pad_wait(&w, &pad, NULL);
    assert(time_ns - start == 16 * MS && reads[0] == 3 && reports == 3 && xinput == 3);
    for (unsigned i = 0; i < 3; ++i) assert(samples[i] == (i + 1) * 4 * MS);
    assert(delays[1] == 3500000 && delays[3] == 3500000);
    assert(pw_pad_ps5_read(&pad) == PW_OK && !pad.core.pressed_edges && !pad.core.released_edges);
    pc5_pad_merge_edges(&w, &pad);
    assert(pad.core.pressed_edges == CROSS && pad.core.released_edges == CROSS && !pad.core.previous_buttons);
    PwWineInput events[4];
    assert(pw_wine_dialog_inputs_held(pad.core.pressed_edges, pad.core.released_edges, 0, events, 4) == 2);
    assert(events[0].down && !events[1].down && events[0].code == events[1].code);
    assert(!w.pressed && !w.released);

    pad = reset(EDGE);
    pc5_pad_wait(&w, &pad, NULL);
    assert(opens == 1 && !w.pressed && !w.released && !pc5_game.keyboard_taken);
    pad = reset(INTERCEPT);
    pad.core.previous_buttons = CROSS;
    pc5_pad_wait(&w, &pad, NULL);
    assert(pad.core.connected && !pad.core.previous_buttons && w.released == CROSS);
    assert(pad.left_stick.x == 128 && !pad.angular_velocity[0]);
    pc5_pad_merge_edges(&w, &pad);
    pad = reset(DROP);
    pc5_pad_wait(&w, &pad, NULL);
    assert(!pad.core.connected && reports == 1 && disconnected == 1 && reads[0] == 1);
    pad = reset(BATCH);
    assert(pc5_pad_publish(&w, &pad, 0));
    assert(w.pressed == CROSS && w.released == CROSS && !pad.core.previous_buttons);
    assert(pad.l2 == 63 && pad.timestamp == start / 1000 + 63 && pad.angular_velocity[2] == 3.f);
}
static void pacing(void)
{
    Pc5PadWindow w = {.dualsense = direct_dual};
    PwPadPs5 pad = reset(EMPTY);
    pc5_pad_wait(&w, &pad, NULL);
    assert(reads[0] == 2 && !reports && time_ns - start == 16 * MS);
    pad = reset(SAME);
    extra_sleep = 5 * MS;
    pc5_pad_wait(&w, &pad, NULL);
    assert(reports == 2 && samples[0] == 9 * MS && samples[1] == 13 * MS && time_ns - start == 16 * MS);
    PwDualSenseState observed;
    assert(pw_wine_dualsense(&observed) && observed.timestamp_us == (start + 13 * MS) / 1000);
    unsigned packet = observed.packet;
    pad = reset(SAME);
    pc5_pad_wait(&w, &pad, NULL);
    assert(pw_wine_dualsense(&observed) && observed.packet == packet);
    pad = reset(SAME);
    extra_sleep = 15 * MS;
    pc5_pad_wait(&w, &pad, NULL);
    assert(!reports && sleeps == 1);
    pad = reset(SAME);
    extra_sleep = -MS;
    pc5_pad_wait(&w, &pad, NULL);
    assert(!reads[0] && sleeps == 1 && time_ns - start == 3 * MS);
    pad = reset(SAME);
    time_ns = 0;
    pc5_pad_wait(&w, &pad, NULL);
    assert(!reads[0] && sleeps == 1 && time_ns == 16 * MS);
    pad = reset(SAME);
    overhead = 6 * MS;
    pc5_pad_wait(&w, &pad, NULL);
    assert(reads[0] == 1 && time_ns - start == 16 * MS && sleeps == 2);
}
static void multiplayer(void)
{
    PwPadPs5 pad = reset(SAME);
    Pc5PadWindow w = {.dualsense = direct_dual, .dualsense_at = pw_wine_set_dualsense_at,
                      .xinput_at = pw_wine_set_pad_at};
    PwPlayersPs5 players = {0};
    players.pads[2] = pad;
    players.pads[2].pad_handle = 2;
    pc5_pad_wait(&w, &pad, &players);
    PwDualSenseState ds;
    PwWinePad xbox;
    assert(reads[0] == 3 && reads[2] == 3 && !reads[1] && !reads[3]);
    assert(pw_wine_dualsense_at(2, &ds) && ds.buttons == CROSS);
    assert(!pw_wine_pad_at(2, &xbox));
    w.dualsense_at = NULL;
    pad = reset(SAME);
    pc5_pad_wait(&w, &pad, &players);
    assert(pw_wine_pad_at(2, &xbox) && xbox.buttons == 0x1000 && xbox.thumb_lx == 32767);
}
int main(void)
{
    input();
    pacing();
    multiplayer();
    puts("PC5 native pad: 4/8/12 ms publications in a 16 ms wait, tap, IME, disconnect, motion, 4 slots passed");
    return 0;
}
