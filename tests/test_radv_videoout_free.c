/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The two selectors and the real status wrapper are extracted by the host test. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define PS5_VIDEO_OUT_FLIP_STATUS_WORDS 4
#define PS5_VIDEO_OUT_FLIP_STATUS_SHOWN_ARGUMENT 1
#include "limits.inc"

static struct wsi_videoout_output {
    int handle;
    int64_t flip_argument;
    struct {
        int64_t argument;
        bool held, pending;
    } buffer[VIDEOOUT_SETS * VIDEOOUT_BUFFERS];
} videoout_output;

static int64_t shown;
static unsigned queries;
static bool failed;
static int sceVideoOutGetFlipStatus(int handle, uint64_t *status)
{
    assert(handle == 42);
    ++queries;
    status[PS5_VIDEO_OUT_FLIP_STATUS_SHOWN_ARGUMENT] = shown;
    return failed ? -1 : 0;
}

#include "selection.inc"

static unsigned long cases, saved;
static void compare(unsigned first, unsigned count)
{
    bool old_wait = true, new_wait = false;
    queries = 0;
    unsigned expected = previous_free_buffer_locked(first, count, &old_wait);
    unsigned old_queries = queries;
    queries = 0;
    unsigned actual = videoout_free_buffer_locked(first, count, &new_wait);
    assert(expected == actual);
    assert(queries <= old_queries);
    bool occupied = true;
    for (unsigned i = first; i < first + count; ++i)
        occupied &= videoout_output.buffer[i].held || videoout_output.buffer[i].pending;
    if (occupied)
        assert(!queries && actual == UINT32_MAX && !new_wait);
#ifdef OUTPUT_WIDE_WAKE
    /* With no free image and at least one eligible buffer, an accepted
     * flip still awaiting scanout can wake the caller even if that
     * flip belongs to a different range. Selection stays unchanged. */
    bool outside = actual == UINT32_MAX && !occupied && videoout_output.flip_argument > shown;
    assert(new_wait == (old_wait || outside));
#else
    assert(old_wait == new_wait);
#endif
    saved += old_queries - queries;
    ++cases;
}

int main(void)
{
    struct wsi_videoout_output *out = &videoout_output;
    out->handle = 42;
    compare(0, VIDEOOUT_BUFFERS);
    out->flip_argument = 100;
    /* Each image can be held, queued, both or available, with either a
     * unique previous flip or no flip. Vary scanout over all these epochs,
     * including an error, a newer flip in a different set and stale status. */
    const unsigned states = 1u << (3 * VIDEOOUT_BUFFERS);
    for (unsigned first = 0; first < ARRAY_SIZE(out->buffer); first += VIDEOOUT_BUFFERS) {
        unsigned other = (first + VIDEOOUT_BUFFERS) % ARRAY_SIZE(out->buffer);
        for (unsigned mask = 0; mask < states; ++mask) {
            for (unsigned k = 0; k < VIDEOOUT_BUFFERS; ++k) {
                unsigned flags = (mask >> (3 * k)) & 7;
                unsigned i = first + k;
                out->buffer[i].held = flags & 1;
                out->buffer[i].pending = flags & 2;
                out->buffer[i].argument = flags & 4 ? 2 * ((k * 3 + 1) % VIDEOOUT_BUFFERS + 1) : 0;
            }
            if (other != first)
                out->buffer[other].argument = 7;
            for (int phase = -2; phase <= 11; ++phase) {
                failed = phase == -2;
                shown = phase;
                for (unsigned count = 1; count <= VIDEOOUT_BUFFERS; ++count)
                    compare(first, count);
            }
        }
        *out = (struct wsi_videoout_output){.handle = 42, .flip_argument = 100};
    }
    assert(saved > 0);
    printf("VideoOut differential passed %lu states, %lu status queries avoided in synthetic cases\n", cases, saved);
}
