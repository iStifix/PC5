/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Compile Mesa's actual submission planner and PM4 walker with host-owned
 * command buffers. The fixture never pretends that it ran a shader. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#ifdef PC5_BENCH
#include <time.h>
#endif

#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#define util_dynarray_num_elements(arr, type) ((arr)->size / sizeof(type))
#define util_dynarray_element(arr, type, i) ((type *)(arr)->data + (i))
struct ac_cmdbuf { uint32_t *buf; unsigned cdw; };
#include "radv_ps5_barrier.h"
struct radv_ps5_cs {
    struct ac_cmdbuf base;
    struct radv_ps5_barriers barriers;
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
    volatile uint32_t *barrier;
};
static struct radv_ps5_cs *radv_ps5_cs(struct ac_cmdbuf *base) { return (struct radv_ps5_cs *)base; }
static void radv_ps5_cpu_flush(const void *ptr, size_t size) { assert(ptr && size <= 4096); }

#include "radv_ps5_trace.h"
static unsigned copy_calls;
static size_t copy_bytes;
static void *fixture_copy(void *dst, const void *src, size_t bytes)
{
    ++copy_calls;
    copy_bytes += bytes;
    return memcpy(dst, src, bytes);
}
#define memcpy fixture_copy
#define PC5_TRACE 1
#include "submit.inc"
#undef memcpy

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
        uint32_t value = 123;
        assert(radv_ps5_assemble(&submit, &layout, output, output + 6, NULL, &value) == output + N - 16);
        assert(value == 123);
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
    uint32_t value = 0;
    assert(radv_ps5_assemble(&submit, &layout, input, input, NULL, &value) == input + original - 8);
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
    struct radv_ps5_writer writer = { .record = r, .values = values[1], .token = radv_ps5_trace_token(1) };
    assert(radv_ps5_assemble(&submit, &layout, output, output, &writer, &value) == output + layout.words - 8);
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
    assert(!walk.bad_offset && walk.bad_op == PKT3_WAIT_REG_MEM && walk.bad_len == 7 && walk.bad_remaining == 6);
    assert(radv_ps5_trace_chunk(&walk, conditional, 5));
    assert(walk.guard == 3);
    const unsigned count_at_guard = r->count;
    assert(radv_ps5_trace_chunk(&walk, conditional + 5, 3));
    assert(walk.guard == 0 && r->count == count_at_guard + 1);
    assert(radv_ps5_trace_chunk(&walk, conditional, 5));
    assert(!radv_ps5_trace_chunk(&walk, tail, WORDS(tail)));
    assert(walk.bad_offset == 13 && walk.bad_op == PKT3_DISPATCH_DIRECT && walk.bad_len == 5 && walk.bad_remaining == 5);
    assert(radv_ps5_trace_chunk(&walk, NULL, 0));
    assert(walk.bad_offset == 13);
    puts("Packet boundaries, conditional spans, ME waits, writeback generations and trace round-trip passed");
}

static void verify_barrier(const uint32_t *p, uint64_t va, uint32_t expected, unsigned event)
{
    assert(p[0] == PKT3(PKT3_RELEASE_MEM, 6, 0));
    assert(p[1] == ((12u << 12) | (5u << 8) | event));
    assert(p[2] == 0x20000000u && radv_ps5_address_pair(p + 3) == va);
    assert(p[5] == expected && !p[6] && !p[7]);
    assert(p[8] == PKT3(PKT3_WAIT_REG_MEM64, 7, 0) && p[9] == 0x06000113u);
    assert(radv_ps5_address_pair(p + 10) == va && p[12] == expected && !p[13]);
    assert(p[14] == UINT32_MAX && !p[15] && p[16] == 0x40);
}

static void render_barriers(void)
{
    _Alignas(64) static uint32_t gpu[16];
    const uint64_t va = (uintptr_t)gpu;
    enum { B = RADV_PS5_BARRIER_DW, PAYLOAD = 3 * B + 2 };
    uint32_t child[2 * B + 1], parent[PAYLOAD], saved[PAYLOAD], replay[PAYLOAD * 2];
    struct radv_ps5_barriers secondary = {0}, primary = {0};
    radv_ps5_barrier_record(&secondary, child, 0, va, 20, 12u << 12);
    child[B] = PKT3_NOP_PAD;
    radv_ps5_barrier_record(&secondary, child, B + 1, va, 45, 12u << 12);
    radv_ps5_barrier_record(&primary, parent, 0, va, 20, 12u << 12);
    parent[B] = PKT2_NOP_PAD;
    memcpy(parent + B + 1, child, sizeof(child));
    radv_ps5_barriers_append(&primary, parent, B + 1, secondary);
    memcpy(saved, parent, sizeof(parent));
    assert(primary.first == 1 && primary.last == 2 * B + 3);
    struct radv_ps5_cs stream = { .base = {parent, PAYLOAD}, .barriers = primary };
    struct ac_cmdbuf *list[] = { &stream.base, &stream.base };
    struct radv_winsys_submit_info submit = { NULL, list, NULL, 0, 2, 0 };
    struct radv_ps5_layout layout;
    assert(radv_ps5_plan(&submit, 0, &layout));
    const uint32_t start = UINT32_MAX - 2;
    uint32_t value = start;
    assert(radv_ps5_assemble(&submit, &layout, output, output, NULL, &value) == output + 2 * PAYLOAD);
    assert(value == 4 && !memcmp(parent, saved, sizeof(parent)));
    const uint32_t expected[] = { UINT32_MAX - 1, UINT32_MAX, 1, 2, 3, 4 };
    for (unsigned i = 0; i < 6; i++)
        verify_barrier(output + (i / 3) * PAYLOAD + (i % 3) * (B + 1), va, expected[i], i % 3 == 2 ? 45 : 20);
    memcpy(replay, output, sizeof(replay));
    assert(radv_ps5_assemble(&submit, &layout, output, output, NULL, &value) == output + 2 * PAYLOAD);
    assert(value == 10 && !memcmp(parent, saved, sizeof(parent)));
    verify_barrier(output, va, 5, 20);
    queue.barrier = gpu;
    struct radv_ps5_trace_slot *slot = radv_ps5_trace_plan(&queue, &submit, &layout, 7);
    assert(slot && slot->busy && slot->record.waits == 6 && !slot->record.skipped && !slot->record.rejected);
    struct radv_ps5_writer writer = { .record = &slot->record, .values = values[7], .token = radv_ps5_trace_token(7) };
    value = start;
    assert(radv_ps5_assemble(&submit, &layout, output, output, &writer, &value) == output + layout.words - 8);
    assert(value == 4 && slot->record.count == 16 && !memcmp(parent, saved, sizeof(parent)));
    unsigned at = 0, src = 0, index = 0;
    for (unsigned i = 0; i < slot->record.count; ++i) {
        const struct radv_ps5_point *point = &slot->record.points[i];
        while (src < point->offset) assert(output[at++] == replay[src++]);
        assert(output[at] == PKT3(PKT3_WRITE_DATA, 3, 0));
        at += RADV_PS5_POINT_DW;
        if (point->kind == RADV_PS5_BEFORE || point->kind == RADV_PS5_AFTER) {
            assert(index < 6 && point->opcode == PKT3_WAIT_REG_MEM64);
            assert(point->source == RADV_PS5_QUEUE_RELEASE && point->ref == expected[index]);
            if (point->kind == RADV_PS5_AFTER) ++index;
        }
    }
    assert(index == 6 && src == 2 * PAYLOAD && at == layout.words - 8);
    slot->record.seq = 7;
    slot->busy = 0;
    values[7][0] = values[7][1] = writer.token;
    gpu[0] = start;
    radv_ps5_trace_report(&queue, 7);
    gpu[0] = expected[0];
    radv_ps5_trace_report(&queue, 7);
    puts("Queue barrier packets, nested buffers, wrap, replay and traced/untraced identity passed");
}

static void sample_groups(void)
{
    _Alignas(64) static uint64_t clock[PS5_CUTS];
    _Alignas(64) static uint32_t marker[16];
    enum { WORD_COUNT = 65536, END = 16 * RADV_PS5_BARRIER_DW };
    static uint32_t payload[WORD_COUNT];
    struct radv_ps5_cs stream = {.base = {payload, WORD_COUNT}};
    struct ac_cmdbuf *buf[] = {&stream.base};
    struct radv_winsys_submit_info submit = {NULL, buf, NULL, 0, 1, 0};
    struct radv_ps5_layout layout;
    for (unsigned i = 0; i < END; i += RADV_PS5_BARRIER_DW)
        radv_ps5_barrier_record(&stream.barriers, payload, i, (uintptr_t)marker, 20, 0);
    for (unsigned i = END; i < WORD_COUNT; ++i) payload[i] = PKT3_NOP_PAD;
    queue.barrier = marker;
    assert(radv_ps5_plan(&submit, 14, &layout));
    uint32_t value = 0;
    assert(radv_ps5_assemble(&submit, &layout, input, input, NULL, &value) == input + WORD_COUNT);
    for (unsigned i = 0; i < 31; i++) assert(!radv_ps5_plan_cuts(&queue, &submit, &layout));
    assert(radv_ps5_plan_cuts(&queue, &submit, &layout));
    assert(layout.words == WORD_COUNT + 22 + PS5_CUTS * RADV_PS5_STAMP_START_WORDS);
    struct radv_ps5_writer writer = {.record = &ps5_sample.plan, .ticks = clock};
    value = 0;
    const uint32_t *end = radv_ps5_assemble(&submit, &layout, output, output, &writer, &value);
    assert(value == 16 && writer.next == PS5_CUTS);
    unsigned at = 0, from = 0;
    for (unsigned i = 0; i < PS5_CUTS; i++) {
        for (unsigned j = 0; j < 2 * RADV_PS5_BARRIER_DW; j++) assert(output[at++] == input[from++]);
        assert(output[at] == PKT3(PKT3_COPY_DATA, 4, 0));
        assert(radv_ps5_address_pair(output + at + 4) == (uintptr_t)&clock[i]);
        at += RADV_PS5_STAMP_START_WORDS;
        clock[i] = 200 + 100 * i;
    }
    while (from < WORD_COUNT) assert(output[at++] == input[from++]);
    assert(output + at == end);
    ps5_sample.seq = 17;
    ps5_sample.ticks = clock;
    radv_ps5_finish_cuts(16, 100, 1000, 250);
    assert(!ps5_cut_ready && ps5_sample.seq == 17);
    radv_ps5_finish_cuts(17, 100, 1000, 250);
    assert(ps5_cut_ready && !ps5_sample.seq);
    assert(!ps5_cut_result.ticks[0] && ps5_cut_result.ticks[1] == 50);
    assert(ps5_cut_result.ticks[8] == 100);
    radv_ps5_report_cuts();
    assert(!ps5_cut_ready);
    clock[2] = 0;
    ps5_sample.seq = 18;
    radv_ps5_finish_cuts(18, 100, 1000, 0);
    assert(!ps5_cut_ready && !ps5_sample.seq);
    ps5_sample.ordinal = 31;
    layout.peak = layout.room;
    assert(!radv_ps5_plan_cuts(&queue, &submit, &layout));
    puts("GPU groups: command identity, timestamp addresses, clipping, ownership and bounds passed");
}

static void adaptive_groups(void)
{
    struct radv_ps5_record *plan = &ps5_sample.plan;
    for (unsigned count = PS5_CUTS; count <= RADV_PS5_TRACE_POINTS / 2; count++) {
        for (unsigned focus = 0; focus < PS5_CUTS; focus++) {
            for (unsigned i = 0; i < count; i++) plan->points[i].offset = 17 * (i + 1);
            ps5_sample.reference_count = count;
            ps5_sample.next_focus = focus;
            radv_ps5_select_cuts(plan, count);
            assert(ps5_sample.focus == (count >= 32 ? focus : 0));
            assert(!ps5_sample.next_focus);
            for (unsigned i = 0; i < PS5_CUTS; i++) {
                assert(plan->points[i].offset == 17 * ps5_sample.cut[i]);
                assert(ps5_sample.cut[i] <= count);
                if (i) assert(ps5_sample.cut[i] > ps5_sample.cut[i-1]);
            }
            if (!ps5_sample.focus) assert(ps5_sample.cut[7] == count);
        }
    }
    uint64_t ticks[8] = {200, 300, 400, 500, 600, 2000, 2900, 3000};
    ps5_sample.ticks = ticks;
    ps5_sample.seq = 29;
    ps5_sample.focus = 0;
    ps5_sample.releases = 228;
    radv_ps5_finish_cuts(29, 100, 3100, 0);
    assert(ps5_cut_ready && ps5_sample.next_focus == 6);
    radv_ps5_report_cuts();
    for (unsigned i = 0; i < 228; i++) {
        plan->points[i].offset = 17 * (i + 1);
        plan->points[i].draws_seen = i + 1;
        plan->points[i].dispatches_seen = (i + 1) * 2;
    }
    radv_ps5_select_cuts(plan, 228);
    assert(ps5_sample.focus == 6 && ps5_sample.cut[0] == 142 && ps5_sample.cut[7] == 199);
    ps5_sample.seq = 30;
    radv_ps5_finish_cuts(30, 100, 3100, 0);
    assert(ps5_cut_ready && !ps5_sample.next_focus);
    for (unsigned i = 1; i < 8; i++) {
        assert(ps5_cut_result.draw_count[i] == ps5_sample.cut[i] - ps5_sample.cut[i-1]);
        assert(ps5_cut_result.dispatch_count[i] == 2 * ps5_cut_result.draw_count[i]);
    }
    radv_ps5_report_cuts();
    ps5_sample.next_focus = 6;
    ps5_sample.reference_count = 228;
    radv_ps5_select_cuts(plan, 180);
    assert(!ps5_sample.focus && ps5_sample.cut[7] == 180);
    puts("Adaptive GPU groups: 4040 layouts, selection, work deltas and fallback passed");
}

static void direct_copy(void)
{
    enum { SEGMENT = 16384 };
    static _Alignas(64) uint32_t src[6 * SEGMENT + 16];
    static _Alignas(64) uint32_t dst[6 * SEGMENT + 32];
    static _Alignas(64) uint32_t reference[6 * SEGMENT + 16];
    const unsigned words = 6 * SEGMENT + 7;
    for (unsigned i = 0; i < words; ++i) src[i] = draw(UINT32_MAX - 1);
    struct radv_ps5_cs_chunk chunk = {.words = src, .cdw = words};
    const unsigned cut = 5 * SEGMENT - 8;
    radv_ps5_barrier_record(&chunk.barriers, src, cut, 0x10000, 20, 0);
    radv_ps5_barrier_record(&chunk.barriers, src, words - RADV_PS5_BARRIER_DW, 0x10000, 20, 0);
    memcpy(reference, src, words * sizeof(*src));
    radv_ps5_barrier_bind(reference + cut, UINT32_MAX);
    radv_ps5_barrier_bind(reference + words - RADV_PS5_BARRIER_DW, 1);
    for (unsigned shift = 0; shift < 16; ++shift) {
        uint32_t value = UINT32_MAX - 1;
        copy_calls = copy_bytes = 0;
        dst[shift + words] = 0xdeadbeef;
        assert(radv_ps5_copy_chunk(dst + shift, &chunk, &value) == dst + shift + words);
        assert(copy_calls == 1 && copy_bytes == words * sizeof(*src));
        assert(value == 1 && !memcmp(reference, dst + shift, words * sizeof(*dst)));
        assert(dst[shift + words] == 0xdeadbeef);
    }
    puts("Single command copy, rollover, replay and alignment passed");
}

static void check_direct_submit(void)
{
    enum { SEG = 64, MAX_WORDS = SEG * 3 * (STREAMS + 2) + 32 };
    uint32_t src[3][SEG], saved[3][SEG], fast[MAX_WORDS], ref[MAX_WORDS];
    for (unsigned k = 0; k < 1024; ++k) {
        for (unsigned i = 0; i < 3; ++i)
            for (unsigned j = 0; j < SEG; ++j) src[i][j] = draw(10000);
        struct radv_ps5_cs_chunk chunks[] = {
            { .words = src[0], .cdw = SEG },
            { .words = src[1], .cdw = draw(1) * SEG, .starts_submission = true },
        };
        struct radv_ps5_cs a = {
            .chunks = { sizeof(chunks), chunks }, .base = { src[2], SEG },
            .words_in_chunks = SEG + chunks[1].cdw, .split_at = SEG, .buf_starts_submission = true,
        };
        struct radv_ps5_cs empty = {0};
        radv_ps5_barrier_record(&chunks[0].barriers, src[0], 0, 0x10000, 20, 0);
        radv_ps5_barrier_record(&a.barriers, src[2], SEG - RADV_PS5_BARRIER_DW, 0x10000, 20, 0);
        memcpy(saved, src, sizeof(saved));
        struct ac_cmdbuf *list[STREAMS], *extra[] = { &a.base };
        for (unsigned i = 0; i < STREAMS; ++i) list[i] = draw(3) ? &a.base : &empty.base;
        const unsigned stamp = k & 1 ? 14 : 0, start = stamp ? 6 : 0;
        struct radv_winsys_submit_info s = { extra, list, extra, (k >> 1) & 1, 1 + draw(STREAMS - 1), (k >> 2) & 1 };
        struct radv_ps5_layout p, q;
        assert(radv_ps5_plan_split(&s, stamp, &p) && radv_ps5_plan(&s, stamp, &q));
        assert(p.parts == 1 && p.parts == q.parts && p.peak == q.peak && p.claim == q.claim);
        assert(p.room == q.room && p.preamble == q.preamble && p.words == q.words);
        uint32_t x = UINT32_MAX - draw(6), y = x;
        memset(fast, 0xa5, sizeof(fast));
        memset(ref, 0xa5, sizeof(ref));
        copy_calls = copy_bytes = 0;
        assert(radv_ps5_assemble_split(&s, &p, ref, ref + start, NULL, &x) == ref + start + p.peak);
        const unsigned calls = copy_calls;
        copy_calls = copy_bytes = 0;
        assert(radv_ps5_assemble(&s, &q, fast, fast + start, NULL, &y) == fast + start + p.peak);
        assert(copy_calls == calls && copy_bytes == p.peak * sizeof(uint32_t));
        assert(x == y && !memcmp(ref, fast, sizeof(ref)) && !memcmp(saved, src, sizeof(src)));
    }
    puts("1024 direct submissions match the general walker, pre/postambles, empty chunks and replay included");
}

#ifdef PC5_BENCH
static uint64_t bench_ns(void)
{
    struct timespec t;
    assert(!clock_gettime(CLOCK_MONOTONIC, &t));
    return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static void bench_submit(unsigned n)
{
    struct radv_ps5_cs streams[STREAMS] = {0}, pre = { .base = { input, PRE } };
    struct ac_cmdbuf *prelist[] = { &pre.base }, *list[STREAMS];
    unsigned at = PRE;
    for (unsigned i = 0; i < n; ++i) {
        unsigned size = (2181 - 22 - at) / (n - i);
        streams[i].base = (struct ac_cmdbuf){ input + at, size };
        list[i] = &streams[i].base;
        at += size;
    }
    struct radv_winsys_submit_info s = { prelist, list, NULL, 1, n, 0 };
    enum { ITERS = 200000 };
    for (unsigned pass = 0; pass < 10; ++pass) {
        bool direct = ((pass ^ (pass >> 1)) & 1) != 0;
        uint64_t start = bench_ns();
        for (unsigned i = 0; i < ITERS; ++i) {
            uint32_t value = i;
            struct radv_ps5_layout p;
            bool ok = direct ? radv_ps5_plan(&s, 14, &p) : radv_ps5_plan_split(&s, 14, &p);
            assert(ok && p.claim == 2181);
            uint32_t *end = direct ? radv_ps5_assemble(&s, &p, output, output + 6, NULL, &value) :
                                     radv_ps5_assemble_split(&s, &p, output, output + 6, NULL, &value);
            assert(end == output + 2181 - 16);
            __asm__ volatile("" : : "r"(output) : "memory");
        }
        printf("submit bench streams=%u path=%s ns=%.2f\n", n, direct ? "direct" : "general",
               (double)(bench_ns() - start) / ITERS);
    }
}
#endif

int main(void)
{
    six_streams();
    bounds();
    points();
    render_barriers();
    sample_groups();
    adaptive_groups();
    direct_copy();
    check_direct_submit();
#ifdef PC5_BENCH
    bench_submit(1);
    bench_submit(STREAMS);
#endif
    return 0;
}
