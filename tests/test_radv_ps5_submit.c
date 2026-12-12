/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Compile Mesa's actual submission planner and PM4 walker with host-owned
 * command buffers. The fixture never pretends that it ran a shader. */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#define util_dynarray_num_elements(arr, type) ((arr)->size / sizeof(type))
#define util_dynarray_element(arr, type, i) ((type *)(arr)->data + (i))
struct ac_cmdbuf { uint32_t *buf; unsigned cdw; };
struct radv_ps5_cs {
    struct ac_cmdbuf base;
    struct { size_t size; void *data; } chunks;
    uint64_t words_in_chunks, split_at;
    bool buf_starts_submission;
};
struct radv_winsys_submit_info {
    struct ac_cmdbuf **initial_preamble_cs, **cs_array, **postamble_cs;
    unsigned initial_preamble_count, cs_count, postamble_count;
};
struct radv_ps5_queue {
    struct radv_ps5_trace *checkpoints;
    struct { void *cpu; } point_memory, stamps;
    uint64_t completed_seq;
};
static struct radv_ps5_cs *radv_ps5_cs(struct ac_cmdbuf *base) { return (struct radv_ps5_cs *)base; }
static void radv_ps5_cpu_flush(const void *ptr, size_t size) { assert(ptr && size <= 4096); }

#include "radv_ps5_trace.h"
#include "submit.inc"

static struct radv_ps5_trace trace = { .stride = 16 };
static uint32_t values[RADV_PS5_TRACE_SLOTS][RADV_PS5_TRACE_POINTS];
static struct radv_ps5_queue queue = { .checkpoints = &trace, .point_memory = { values } };
static uint32_t random_state = 8456;
static unsigned draw(unsigned max)
{
    random_state = random_state * 1664525u + 1013904223u;
    return (random_state >> 8) % (max + 1);
}
enum { N = 185840, STREAMS = 6, PRE = 212 };
static uint32_t input[N], output[N + 6000];
static void six_streams(void)
{
    unsigned large = 0;
    for (unsigned i = 0; i < N; ++i) input[i] = i + 17;
    for (unsigned k = 0; k < 512; ++k) {
        struct radv_ps5_cs streams[STREAMS] = {0}, pre = { .base = { input + 6, PRE } };
        struct ac_cmdbuf *prelist[] = { &pre.base }, *list[STREAMS];
        struct radv_ps5_cs_chunk storage[STREAMS][200];
        unsigned off = 6 + PRE, pieces = 0;
        for (unsigned i = 0; i < STREAMS; i++) {
            struct radv_ps5_cs *cs = &streams[i];
            unsigned remaining = N - 16 - off;
            unsigned size = i == STREAMS - 1 ? remaining : draw(remaining / 2);
            list[i] = &cs->base;
            unsigned chunk = k % 3 ? 20480 : 1024, chunks = 0;
            while (size > chunk) {
                assert(chunks < 200);
                storage[i][chunks++] = (struct radv_ps5_cs_chunk){ .words = input + off, .cdw = chunk };
                cs->words_in_chunks += chunk;
                off += chunk;
                size -= chunk;
                pieces++;
                if (k % 3) chunk *= 2;
            }
            if (chunks) cs->chunks.data = storage[i];
            cs->chunks.size = chunks * sizeof(storage[0][0]);
            cs->base = (struct ac_cmdbuf){ input + off, size };
            off += size;
            pieces++;
        }
        assert(off == N - 16);
        large += pieces > 32;
        struct radv_winsys_submit_info submit = { prelist, list, NULL, 1, STREAMS, 0 };
        struct radv_ps5_layout layout;
        assert(radv_ps5_plan(&submit, 14, &layout) && layout.claim == N && layout.parts == 1);
        memset(output, 0, N * sizeof(*output));
        assert(radv_ps5_assemble(&submit, &layout, output, output + 6, NULL) == output + N - 16);
        assert(memcmp(output + 6, input + 6, (N - 22) * sizeof(*output)) == 0);
    }
    assert(large == 171);
    printf("All 512 six-stream layouts preserved %d dwords including %u layouts over 32 pieces\n", N, large);
}

static void bounds(void)
{
    const unsigned room = RADV_PS5_SUBMIT_MAX_DW - 22;
    struct radv_ps5_cs stream = { .base = { NULL, room } };
    struct ac_cmdbuf *list[] = { &stream.base };
    struct radv_winsys_submit_info submit = { NULL, list, NULL, 0, 1, 0 };
    struct radv_ps5_layout layout;
    assert(radv_ps5_plan(&submit, 14, &layout) && layout.claim == RADV_PS5_SUBMIT_MAX_DW);
    stream.base.cdw++;
    assert(!radv_ps5_plan(&submit, 14, &layout));
    stream.base.cdw = 1;
    stream.words_in_chunks = UINT32_MAX;
    assert(!radv_ps5_plan(&submit, 14, &layout));
    stream.words_in_chunks = 0;
    submit.cs_count = UINT32_MAX;
    submit.postamble_count = 1;
    assert(!radv_ps5_plan(&submit, 14, &layout));
    struct radv_ps5_cs_chunk chunks[] = {
        { .words = NULL, .cdw = room }, { .cdw = 0, .starts_submission = true },
    };
    submit.cs_count = 1;
    submit.postamble_count = 0;
    stream.chunks.data = chunks;
    stream.chunks.size = sizeof(chunks);
    stream.words_in_chunks = room;
    stream.split_at = room;
    assert(radv_ps5_plan(&submit, 14, &layout) && layout.parts == 2 && layout.claim == layout.words + 1);
}

static void points(void)
{
    uint32_t first[] = {
        PKT3_NOP_PAD, PKT2_NOP_PAD, PKT3(PKT3_NOP, 1, 0), PKT3(PKT3_WAIT_REG_MEM, 5, 0), 0,
        PKT3(PKT3_DRAW_INDEX_2, 4, 0), 8, 0, 0, 4, S_0287F0_NOT_EOP(1),
        PKT3(PKT3_SET_SH_REG, 1, 0), 0, 0,
    };
    uint32_t second[] = {
        PKT3(PKT3_DRAW_INDEX_2, 4, 0), 0, 0, 0, 0, 0,
        PKT3(PKT3_RELEASE_MEM, 6, 0), 20, EOP_DATA_SEL(EOP_DATA_SEL_VALUE_32BIT), 4, 1, 17, 0, 0,
    };
    uint32_t waits[] = {
        PKT3(PKT3_WAIT_REG_MEM, 5, 0), 0x13, 4, 1, 17, UINT32_MAX, 4,
        PKT3(PKT3_WAIT_REG_MEM, 5, 0), 0x14, 8, 1, UINT32_MAX, UINT32_MAX, 4,
        PKT3(PKT3_WAIT_REG_MEM, 5, 0), 0x113, 4, 1, 17, UINT32_MAX, 4,
        PKT3(PKT3_DMA_DATA, 5, 0), 0, 0, 0, 0, 0, 0,
        PKT3(PKT3_DRAW_INDEX_AUTO, 1, 1), 0, 0,
    };
    uint32_t conditional[] = { PKT3(PKT3_COND_EXEC, 3, 0), 0, 0, 0, 3, PKT3(PKT3_DRAW_INDEX_AUTO, 1, 0), 4, 0 };
    uint32_t tail[] = { PKT3(PKT3_DISPATCH_DIRECT, 3, 0), 2, 2, 1, 0 };
#define WORDS(a) (sizeof(a) / sizeof(uint32_t))
    struct radv_ps5_cs_chunk chunks[] = {
        { .words = first, .cdw = WORDS(first) }, { .words = second, .cdw = WORDS(second) },
    };
    struct radv_ps5_cs a = {
        .chunks = { sizeof(chunks), chunks }, .words_in_chunks = WORDS(first) + WORDS(second),
        .base = { waits, WORDS(waits) }
    };
    struct radv_ps5_cs b = { .base = { conditional, WORDS(conditional) } };
    struct radv_ps5_cs c = { .base = { tail, WORDS(tail) } };
    struct ac_cmdbuf *list[] = { &a.base, &b.base, &c.base };
    struct radv_winsys_submit_info submit = { NULL, list, NULL, 0, 3, 0 };
    struct radv_ps5_layout layout;
    assert(radv_ps5_plan(&submit, 0, &layout));
    const uint32_t original = layout.words;
    assert(radv_ps5_assemble(&submit, &layout, input, input, NULL) == input + original - 8);
    struct radv_ps5_trace_slot *slot = radv_ps5_trace_plan(&queue, &submit, &layout, 1);
    assert(slot && slot->busy);
    struct radv_ps5_record *r = &slot->record;
    assert(r->waits == 3 && r->skipped == 1 && !r->rejected && r->conditions == 1 && r->zero_index == 1 && r->predicated == 1);
    assert(r->count == 13 && r->draws == 1 && r->dispatches == 1 && r->dma == 1);
    assert(r->points[1].offset == WORDS(first) + 6 && r->points[2].kind == RADV_PS5_BEFORE);
    assert(r->points[2].source == RADV_PS5_RELEASE32 && r->points[2].ref == 17);
    assert(r->points[3].kind == RADV_PS5_AFTER && r->points[4].source == RADV_PS5_TIME_HIGH);
    assert(r->points[12].stream == 2 && r->points[12].kind == RADV_PS5_BOUNDARY);
    assert(r->points[8].kind == RADV_PS5_CONDITION && r->points[9].kind == RADV_PS5_CONDITION);
    assert(r->points[9].offset == r->points[8].offset + WORDS(conditional));
    assert(layout.words == original + RADV_PS5_POINT_DW * r->count);
    struct radv_ps5_writer writer = { r, values[1], radv_ps5_trace_token(1), 0, 0, 0, 0 };
    assert(radv_ps5_assemble(&submit, &layout, output, output, &writer) == output + layout.words - 8);
    unsigned from = 0, at = 0;
    for (unsigned i = 0; i < r->count; i++) {
        while (from < r->points[i].offset) assert(output[at++] == input[from++]);
        assert(output[at++] == PKT3(PKT3_WRITE_DATA, 3, 0));
        assert(output[at++] == S_371_DST_SEL(V_371_MEMORY));
        assert(radv_ps5_address_pair(output + at) == (uintptr_t)&values[1][i]);
        at += 2;
        assert(output[at++] == writer.token);
    }
    assert(at == layout.words - 8 && from == original - 8);
    r->seq = 1;
    p_atomic_set(&slot->busy, 0);
    values[1][0] = values[1][1] = values[1][2] = writer.token;
    radv_ps5_trace_report(&queue, 1);
    assert(radv_ps5_plan(&submit, 0, &layout));
    assert(!radv_ps5_trace_plan(&queue, &submit, &layout, 65));
    assert(r->seq == 1 && !slot->busy && layout.words == original);
    queue.completed_seq = 1;
    slot = radv_ps5_trace_plan(&queue, &submit, &layout, 65);
    assert(slot && slot->busy && writer.token != radv_ps5_trace_token(65));
    struct radv_ps5_walk walk = { .record = r, .limit = 32, .stride = 1 };
    assert(!radv_ps5_trace_chunk(&walk, waits, 6));
    assert(radv_ps5_trace_chunk(&walk, conditional, 5));
    assert(walk.guard == 3);
    const unsigned count_at_guard = r->count;
    assert(radv_ps5_trace_chunk(&walk, conditional + 5, 3));
    assert(walk.guard == 0 && r->count == count_at_guard + 1);
    assert(radv_ps5_trace_chunk(&walk, conditional, 5));
    assert(!radv_ps5_trace_chunk(&walk, tail, WORDS(tail)));
    assert(radv_ps5_trace_chunk(&walk, NULL, 0));
    puts("Packet boundaries, conditional spans, ME waits, writeback generations and trace round-trip passed");
}

int main(void)
{
    six_streams();
    bounds();
    points();
}
