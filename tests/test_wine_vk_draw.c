/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <assert.h>

typedef uint32_t UINT32, VkIndexType, VkShaderStageFlags, VkPipelineBindPoint;
typedef int64_t LONG64;
#if PC5_TRACE
static LONG64 draw_batches, draw_records;
static LONG64 sample_ticks, sample_records, sample_tails, sample_calls;
typedef struct { LONG64 QuadPart; } LARGE_INTEGER;
static LARGE_INTEGER draw_frequency = {1000000};
static int QueryPerformanceCounter(LARGE_INTEGER *out)
{
    static _Thread_local LONG64 ticks;
    out->QuadPart = ++ticks;
    return 1;
}
#endif
#define InterlockedExchangeAdd64(p, x) __atomic_fetch_add(p, x, __ATOMIC_RELAXED)
#define InterlockedIncrement64(p) __atomic_add_fetch(p, 1, __ATOMIC_RELAXED)
#define WINE_MESSAGE(fmt, first, second, ...) ((void)(second))
typedef uint64_t UINT64, VkBuffer, VkDescriptorSet, VkDeviceSize, VkPipelineLayout, VkPipeline;
typedef int NTSTATUS, BOOL;
typedef struct { float coords[6]; } VkViewport;
typedef struct { uint32_t coords[4]; } VkRect2D;
typedef struct buffer { struct pw_vk_draw_list *draws; unsigned seen; } *VkCommandBuffer;
enum { FALSE, TRUE, STATUS_SUCCESS=0, STATUS_INVALID_PARAMETER=-1, STATUS_UNSUCCESSFUL=-2 };
#define DECLSPEC_ALIGN(n) __attribute__((aligned(n)))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof(*(a)))
#define InitOnceExecuteOnce(...) ((void)0)
#define WINE_UNIX_CALL(code, params) mock_unix(code, params)
#define ExitProcess(code) abort()
static int draw_enabled = TRUE;

/* Generated command records */
#include "draw.inc"

static _Thread_local unsigned calls, replays, direct;
static _Thread_local int decline;
static unsigned bind_calls, index_calls, observed_draws;
static int trace_binds;
static unsigned scalar_seen[unix_count];
static int verify_scalars;
static unsigned array_step;
static VkDescriptorSet bound_sets[24];
static uint32_t bound_offsets[3];
static VkBuffer bound_index;
static VkDeviceSize bound_offset;
static VkIndexType bound_type;

static NTSTATUS mock_device(unsigned int code, void *data)
{
    VkCommandBuffer buffer;
    memcpy(&buffer, data, sizeof(buffer));
    if (code == unix_vkCmdPipelineBarrier || code == unix_vkEndCommandBuffer) {
        direct++;
        return STATUS_SUCCESS;
    }
    if (code == unix_vkCmdSetBlendConstants) return STATUS_INVALID_PARAMETER;
    if (array_step) {
        /* The inputs were overwritten before this batch reached the driver. */
        switch (array_step++) {
        case 1: {
            const struct vkCmdSetViewportWithCount_params *p = data;
            assert(code == unix_vkCmdSetViewportWithCount && p->viewportCount == 1 && p->pViewports[0].coords[5] == 1);
            break;
        }
        case 2: {
            const struct vkCmdSetScissorWithCountEXT_params *p = data;
            assert(code == unix_vkCmdSetScissorWithCountEXT && p->scissorCount == 1 && p->pScissors[0].coords[3] == 720);
            break;
        }
        case 3: {
            const struct vkCmdSetDescriptorBufferOffsetsEXT_params *p = data;
            assert(code == unix_vkCmdSetDescriptorBufferOffsetsEXT && p->layout == 55 && p->pipelineBindPoint == 1);
            assert(p->firstSet == 2 && p->setCount == 3 && p->pBufferIndices[2] == 5);
            assert(p->pOffsets[2] == UINT64_C(0x120000030) && (uintptr_t)p->pOffsets % 8 == 0);
            break;
        }
        case 4: {
            const struct vkCmdBindVertexBuffers2_params *p = data;
            assert(code == unix_vkCmdBindVertexBuffers2 && p->firstBinding == 3 && p->bindingCount == 2);
            assert(p->pBuffers[1] == 71 && p->pOffsets[1] == 64 && p->pSizes[1] == 512 && p->pStrides[1] == 16);
            break;
        }
        default: abort();
        }
        return STATUS_SUCCESS;
    }
    if (verify_scalars) {
        assert(!scalar_seen[code]++);
        return STATUS_SUCCESS;
    }
    if (trace_binds) {
        if (code == unix_vkCmdBindDescriptorSets) {
            const struct vkCmdBindDescriptorSets_params *p = data;
            ++bind_calls;
            assert(p->firstSet < ARRAY_SIZE(bound_sets));
            assert(p->descriptorSetCount <= ARRAY_SIZE(bound_sets) - p->firstSet);
            memcpy(bound_sets + p->firstSet, p->pDescriptorSets,
                   p->descriptorSetCount * sizeof(*bound_sets));
            /* The first three sets have two, zero and one dynamic offsets. */
            if (bind_calls <= 3) {
                static const unsigned expected_counts[] = {2, 0, 1};
                static const unsigned first_offset[] = {0, 2, 2};
                unsigned set = bind_calls - 1;
                assert(p->firstSet == set && p->descriptorSetCount == 1);
                assert(p->dynamicOffsetCount == expected_counts[set]);
                if (p->dynamicOffsetCount)
                    memcpy(bound_offsets + first_offset[set], p->pDynamicOffsets,
                           p->dynamicOffsetCount * sizeof(*bound_offsets));
            } else {
                assert(!p->dynamicOffsetCount);
            }
        } else if (code == unix_vkCmdBindIndexBuffer2KHR || code == unix_vkCmdBindIndexBuffer2) {
            ++index_calls;
            bound_index = 0;
        } else if (code == unix_vkCmdBindIndexBuffer) {
            const struct vkCmdBindIndexBuffer_params *p = data;
            ++index_calls;
            bound_index = p->buffer;
            bound_offset = p->offset;
            bound_type = p->indexType;
        } else if (code == unix_vkCmdDrawIndexed) {
            const struct vkCmdDrawIndexed_params *p = data;
            assert(bound_index == p->firstIndex && bound_offset == p->firstInstance &&
                   bound_type == p->instanceCount);
            if (!observed_draws) {
                assert(bound_sets[0] == 10 && bound_sets[1] == 20 && bound_sets[2] == 30);
                assert(bound_offsets[0] == 4 &&
                       bound_offsets[1] == 8 && bound_offsets[2] == 12);
            }
            ++observed_draws;
        } else abort();
        return STATUS_SUCCESS;
    }
    replays++;
    if (code == unix_vkCmdPushConstants) {
        struct vkCmdPushConstants_params *v = data;
        if (v->size == 129) {
            assert(replays == 4 && ((const uint8_t *)v->pValues)[127] == 0);
            return STATUS_SUCCESS;
        }
        assert(v->size == 128 && ((const uint8_t *)v->pValues)[127] == 43);
    } else if (code == unix_vkCmdBindDescriptorSets) {
        struct vkCmdBindDescriptorSets_params *v = data;
        assert(v->pDescriptorSets[1] == UINT64_C(0x100000005) && v->pDynamicOffsets[1] == 212);
    } else if (code == unix_vkCmdBindVertexBuffers) {
        struct vkCmdBindVertexBuffers_params *v = data;
        assert(v->pBuffers[1] == UINT64_C(0x100000005) && v->pOffsets[0] == 19);
    } else if (code == unix_vkCmdDrawIndexed) {
        struct vkCmdDrawIndexed_params *v = data;
        assert(v->vertexOffset == -7 && v->firstIndex == buffer->seen++);
    } else abort();
    return STATUS_SUCCESS;
}

static NTSTATUS mock_unix(unsigned int code, void *args)
{
    calls++;
    if (code == unix_pw_vk_batch)
        return decline ? STATUS_INVALID_PARAMETER : replay_draws(args);
    if (array_step || code == unix_vkCmdDrawIndexed) return mock_device(code, args);
    direct++;
    return STATUS_SUCCESS;
}

static void draw(VkCommandBuffer cb, unsigned first)
{
    vkCmdDrawIndexed(cb, 0, 0, first, -7, 0);
}

static void *sequence(void *unused)
{
    (void)unused;
    struct buffer a = {0}, b = {0};
    VkCommandBuffer x = &a, y = &b;
    assert(!pw_vk_draw_call(unix_vkBeginCommandBuffer, &x));
    assert(!pw_vk_draw_call(unix_vkBeginCommandBuffer, &y));
    calls = direct = 0;
    for (unsigned i = 0; i < 4096; ++i) { draw(x, i); draw(y, i); }
    /* A full batch is consumed immediately. The remaining 64 draws on
     * each independent command buffer must reach the matching end call. */
    assert(calls == 84 && a.seen == 4032 && b.seen == 4032);
    assert(!pw_vk_draw_call(unix_vkEndCommandBuffer, &x));
    assert(!pw_vk_draw_call(unix_vkEndCommandBuffer, &y));
    assert(calls == 86 && a.seen == 4096 && b.seen == 4096);
    assert(!pw_vk_draw_call(unix_vkBeginCommandBuffer, &x));
    assert(!pw_vk_draw_call(unix_vkBeginCommandBuffer, &y));
    draw(x, 4096);
    assert(!pw_vk_draw_call(unix_vkCmdPipelineBarrier, &x));
    assert(a.seen == 4097 && calls == 89);
    draw(y, 4096);
    assert(!pw_vk_draw_call(unix_vkResetCommandBuffer, &y));
    draw(y, 4096);
    assert(!pw_vk_draw_call(unix_vkBeginCommandBuffer, &y));
    assert(b.seen == 4096);
    draw(y, 4096);
    decline = TRUE;
    assert(!pw_vk_draw_call(unix_vkEndCommandBuffer, &y));
    assert(b.seen == 4097);
    decline = FALSE;
    pw_vk_draw_free(a.draws);
    pw_vk_draw_free(b.draws);
    return NULL;
}

static void test_bind_replay(void)
{
    struct buffer a = {0}, b = {0};
    VkCommandBuffer x = &a, y = &b;
    VkDescriptorSet set = 10;
    uint32_t offsets[] = {4, 8};
    struct vkCmdBindDescriptorSets_params bind = {.commandBuffer=x,.layout=1,
        .descriptorSetCount=1,.pDescriptorSets=&set,.dynamicOffsetCount=2,.pDynamicOffsets=offsets};
    struct vkCmdBindIndexBuffer_params ib = {.commandBuffer=x,.buffer=1,.offset=8,.indexType=1};
    struct vkCmdDrawIndexed_params draw_info = {.commandBuffer=x,.firstIndex=1,.firstInstance=8,.instanceCount=1};

    trace_binds = 1;
    assert(!pw_vk_draw_call(unix_vkBeginCommandBuffer, &x));
    assert(!pw_vk_draw_call(unix_vkBeginCommandBuffer, &y));
    assert(!pw_vk_draw_call(unix_vkCmdBindDescriptorSets, &bind));
    set = 20;
    bind.firstSet = 1;
    bind.dynamicOffsetCount = 0;
    assert(!pw_vk_draw_call(unix_vkCmdBindDescriptorSets, &bind));
    set = 30;
    bind.firstSet = 2;
    bind.dynamicOffsetCount = 1;
    offsets[0] = 12;
    assert(!pw_vk_draw_call(unix_vkCmdBindDescriptorSets, &bind));
    offsets[0] = set = 0;
    assert(!pw_vk_draw_call(unix_vkCmdBindIndexBuffer, &ib));
    assert(!pw_vk_draw_call(unix_vkCmdDrawIndexed, &draw_info));
    assert(!pw_vk_draw_call(unix_vkCmdBindIndexBuffer, &ib));
    assert(!pw_vk_draw_call(unix_vkCmdDrawIndexed, &draw_info));
    ib.buffer = draw_info.firstIndex = 2;
    assert(!pw_vk_draw_call(unix_vkCmdBindIndexBuffer, &ib));
    assert(!pw_vk_draw_call(unix_vkCmdDrawIndexed, &draw_info));
    ib.buffer = draw_info.firstIndex = 1;
    assert(!pw_vk_draw_call(unix_vkCmdBindIndexBuffer, &ib));
    ib.offset = draw_info.firstInstance = 16;
    assert(!pw_vk_draw_call(unix_vkCmdBindIndexBuffer, &ib));
    ib.indexType = draw_info.instanceCount = 2;
    assert(!pw_vk_draw_call(unix_vkCmdBindIndexBuffer, &ib));
    assert(!pw_vk_draw_call(unix_vkCmdDrawIndexed, &draw_info));
    assert(!pw_vk_draw_call(unix_vkCmdPipelineBarrier, &x));
    assert(bind_calls == 3 && observed_draws == 4 && index_calls == 5);

    /* Binding state cannot cross a tail, reset, or recording buffer. */
    assert(!pw_vk_draw_call(unix_vkCmdBindIndexBuffer, &ib));
    assert(!pw_vk_draw_call(unix_vkCmdPipelineBarrier, &x));
    ib.commandBuffer = y;
    assert(!pw_vk_draw_call(unix_vkCmdBindIndexBuffer, &ib));
    assert(!pw_vk_draw_call(unix_vkResetCommandBuffer, &y));
    assert(!pw_vk_draw_call(unix_vkCmdBindIndexBuffer, &ib));
    assert(!pw_vk_draw_call(unix_vkEndCommandBuffer, &y));
    assert(index_calls == 7);

    /* A full batch cannot supply an index binding to the next packet. */
    assert(!pw_vk_draw_call(unix_vkBeginCommandBuffer, &y));
    for (unsigned i = 0; i < PW_VK_DRAW_MAX + 1; ++i)
        assert(!pw_vk_draw_call(unix_vkCmdBindIndexBuffer, &ib));
    assert(!pw_vk_draw_call(unix_vkEndCommandBuffer, &y));
    assert(index_calls == 9);
    struct vkCmdBindIndexBuffer2KHR_params ranged = {
        .commandBuffer=y, .buffer=91, .offset=24, .size=64, .indexType=1
    };
    assert(!pw_vk_draw_call(unix_vkBeginCommandBuffer, &y));
    assert(!pw_vk_draw_call(unix_vkCmdBindIndexBuffer, &ib));
    assert(!pw_vk_draw_call(unix_vkCmdBindIndexBuffer2KHR, &ranged));
    assert(!pw_vk_draw_call(unix_vkCmdBindIndexBuffer, &ib));
    assert(!pw_vk_draw_call(unix_vkEndCommandBuffer, &y));
    assert(index_calls == 12 && bound_index == ib.buffer);

    bind.dynamicOffsetCount = 0;
    for (unsigned i = 0; i < 18; ++i) {
        bind.firstSet = i;
        set = 101 + i;
        assert(!pw_vk_draw_call(unix_vkCmdBindDescriptorSets, &bind));
    }
    assert(!pw_vk_draw_call(unix_vkCmdPipelineBarrier, &x));
    for (unsigned i = 0; i < 18; ++i) assert(bound_sets[i] == 101 + i);
    assert(bind_calls == 21);

    /* Gaps, changed layouts, different bind points and overlapping ranges. */
    const unsigned first[] = {0, 2, 3, 4, 4};
    for (unsigned i = 0; i < ARRAY_SIZE(first); ++i) {
        bind.firstSet = first[i];
        bind.layout = i >= 2 ? 2 : 1;
        bind.pipelineBindPoint = i >= 3;
        set = 400 + i;
        assert(!pw_vk_draw_call(unix_vkCmdBindDescriptorSets, &bind));
    }
    assert(!pw_vk_draw_call(unix_vkEndCommandBuffer, &x));
    assert(bind_calls == 26 && bound_sets[4] == 404);
    trace_binds = 0;
    pw_vk_draw_free(a.draws);
    pw_vk_draw_free(b.draws);
    direct = calls = 0;
}

static void test_exact_payloads(void)
{
    struct pw_vk_draw_list list = {0};
    for (unsigned n = 1; n <= 16; ++n) {
        VkDescriptorSet *sets = malloc(n * sizeof(*sets));
        assert(sets);
        for (unsigned i = 0; i < n; ++i) sets[i] = UINT64_C(0x100000000) + i;
        for (unsigned m = 0; m <= 2 * (16 - n); ++m) {
            uint32_t *offsets = m ? malloc(m * sizeof(*offsets)) : NULL;
            assert(!m || offsets);
            for (unsigned i = 0; i < m; ++i) offsets[i] = 63 + i;
            struct vkCmdBindDescriptorSets_params bind = {
                .descriptorSetCount=n, .pDescriptorSets=sets, .dynamicOffsetCount=m, .pDynamicOffsets=offsets
            };
            list.used_words = ARRAY_SIZE(list.storage) - 16;
            assert(draw_encode(&list, unix_vkCmdBindDescriptorSets, &bind));
            const struct vkCmdBindDescriptorSets_params *dst = &list.records[0].args.sets;
            assert(list.used_words == ARRAY_SIZE(list.storage) - 16 + n + (m + 1) / 2);
            assert(dst->pDescriptorSets != sets && !memcmp(dst->pDescriptorSets, sets, n * sizeof(*sets)));
            if (m) assert(dst->pDynamicOffsets != offsets && !memcmp(dst->pDynamicOffsets, offsets, m * sizeof(*offsets)));
            else assert(!dst->pDynamicOffsets);
            free(offsets);
        }
        free(sets);
    }
    for (unsigned n = 1; n <= 8; ++n) {
        VkBuffer *buffers = malloc(n * sizeof(*buffers));
        VkDeviceSize *offsets = malloc(n * sizeof(*offsets));
        assert(buffers && offsets);
        for (unsigned i = 0; i < n; ++i) {
            buffers[i] = UINT64_C(0x200000000) + i;
            offsets[i] = UINT64_C(0x300000000) + 16 * i;
        }
        struct vkCmdBindVertexBuffers_params bind = {.bindingCount=n, .pBuffers=buffers, .pOffsets=offsets};
        list.used_words = ARRAY_SIZE(list.storage) - 16;
        assert(draw_encode(&list, unix_vkCmdBindVertexBuffers, &bind));
        const struct vkCmdBindVertexBuffers_params *dst = &list.records[0].args.vertex;
        assert(dst->pBuffers != buffers && !memcmp(dst->pBuffers, buffers, n * sizeof(*buffers)));
        assert(dst->pOffsets != offsets && !memcmp(dst->pOffsets, offsets, n * sizeof(*offsets)));
        free(buffers);
        free(offsets);
    }
}

static void test_array_records(void)
{
    struct buffer a = {0};
    VkCommandBuffer x = &a;
    VkBuffer buffers[4] = {70, 71, 72, 73};
    VkDeviceSize offsets[10] = {32, 64, UINT64_C(0x120000030)}, sizes[4] = {256, 512}, strides[4] = {8, 16};
    uint32_t indices[10] = {1, 3, 5};
    VkViewport views[5] = {{{0, 0, 1280, 720, 0, 1}}};
    VkRect2D rects[8] = {{{0, 0, 1280, 720}}};

    /* No recording buffer, invalid arrays and excessive counts must use the
     * original synchronous path without reading any of the pointer payloads. */
    calls = direct = 0;
    vkCmdSetScissorWithCount(x, 1, rects);
    assert(direct == 1);
    assert(!pw_vk_draw_call(unix_vkBeginCommandBuffer, &x));
    calls = direct = 0;
    vkCmdSetScissorWithCount(x, 0, rects);
    vkCmdSetScissorWithCountEXT(x, 9, rects);
    vkCmdSetViewportWithCount(x, 6, views);
    vkCmdSetViewportWithCountEXT(x, 1, NULL);
    vkCmdBindVertexBuffers2(x, 0, 5, buffers, offsets, sizes, strides);
    vkCmdBindVertexBuffers2EXT(x, 0, 1, NULL, offsets, NULL, NULL);
    vkCmdBindVertexBuffers2(x, 0, 1, buffers, NULL, sizes, strides);
    vkCmdSetDescriptorBufferOffsetsEXT(x, 0, 1, 0, UINT32_MAX, indices, offsets);
    vkCmdSetDescriptorBufferOffsetsEXT(x, 0, 1, 0, 1, indices, NULL);
    vkCmdSetDescriptorBufferOffsetsEXT(x, 0, 1, 0, 1, NULL, offsets);
    assert(calls == 10 && direct == 10 && !x->draws->count && !x->draws->used_words);

    for (unsigned mask = 0; mask < 4; ++mask) {
        vkCmdBindVertexBuffers2EXT(x, 2, 4, buffers, offsets, mask & 1 ? sizes : NULL, mask & 2 ? strides : NULL);
        const struct vkCmdBindVertexBuffers2EXT_params *v = &x->draws->records[0].args.vkCmdBindVertexBuffers2EXT;
        assert(v->bindingCount == 4 && v->firstBinding == 2 && v->pBuffers[3] == 73);
        assert(v->pBuffers != buffers && v->pOffsets != offsets && v->pOffsets[2] == offsets[2]);
        if (mask & 1) assert(v->pSizes != sizes && v->pSizes[1] == 512);
        else assert(!v->pSizes);
        if (mask & 2) assert(v->pStrides != strides && v->pStrides[1] == 16);
        else assert(!v->pStrides);
        assert(x->draws->used_words == 8 + 4 * ((mask & 1) + (mask >> 1)));
        assert(!pw_vk_draw_call(unix_vkResetCommandBuffer, &x));
    }
    vkCmdSetViewportWithCountEXT(x, 5, views);
    vkCmdSetScissorWithCount(x, 8, rects);
    vkCmdSetDescriptorBufferOffsetsEXT(x, 0, 1, 0, 10, indices, offsets);
    assert(x->draws->count == 3 && x->draws->used_words == 15 + 16 + 15);
    assert(!pw_vk_draw_call(unix_vkResetCommandBuffer, &x));

    for (unsigned fallback = 0; fallback < 2; ++fallback) {
        assert(!pw_vk_draw_call(unix_vkBeginCommandBuffer, &x));
        VkDeviceSize input[3] = {32, 64, UINT64_C(0x120000030)};
        uint32_t ids[3] = {1, 3, 5};
        views[0].coords[5] = 1;
        rects[0].coords[3] = 720;
        buffers[1] = 71;
        sizes[1] = 512;
        strides[1] = 16;
        calls = direct = 0;
        vkCmdSetViewportWithCount(x, 1, views);
        vkCmdSetScissorWithCountEXT(x, 1, rects);
        vkCmdSetDescriptorBufferOffsetsEXT(x, 1, 55, 2, 3, ids, input);
        vkCmdBindVertexBuffers2(x, 3, 2, buffers, input, sizes, strides);
        assert(!calls && x->draws->count == 4 && x->draws->used_words == 3 + 2 + 5 + 8);
        views[0].coords[5] = rects[0].coords[3] = ids[2] = 0;
        buffers[1] = input[1] = input[2] = sizes[1] = strides[1] = 0;
        array_step = 1;
        decline = fallback;
        assert(!pw_vk_draw_call(unix_vkEndCommandBuffer, &x));
        assert(array_step == 5 && calls == (fallback ? 6u : 1u));
        assert(!x->draws->count && !x->draws->used_words);
        array_step = decline = 0;
    }
    pw_vk_draw_free(x->draws);
    calls = replays = direct = 0;
}

#if PC5_TRACE
static void test_draw_mix(void)
{
    struct pw_vk_draw_list list = {0};
    struct pw_vk_draw_record *r = list.records;

    r[0].code = r[1].code = r[2].code = unix_vkCmdBindPipeline;
    r[0].args.pipeline.pipeline = r[1].args.pipeline.pipeline = r[2].args.pipeline.pipeline = 7;
    r[2].args.pipeline.pipelineBindPoint = 1;
    r[3].code = r[4].code = r[5].code = unix_vkCmdBindIndexBuffer;
    r[5].args.index.offset = 4;
    r[6].code = unix_vkCmdDraw;
    r[6].args.draw.vertexCount = 32;
    r[6].args.draw.instanceCount = 3;
    r[7].code = unix_vkCmdDrawIndexed;
    r[7].args.indexed.indexCount = UINT32_MAX;
    r[7].args.indexed.instanceCount = 2;
    r[8].code = unix_vkCmdPushConstants;
    r[8].args.push.size = 16;
    r[9].code = unix_vkCmdBindDescriptorSets;
    r[9].args.sets.descriptorSetCount = 3;
    r[10].code = unix_vkCmdDrawIndexedIndirect;
    sample_draw_mix(&list, 11, unix_vkCmdPipelineBarrier2, FALSE);
    assert(draw_totals[DRAW_PIPELINE] == 3 && draw_totals[DRAW_REPEAT_PIPELINE] == 1);
    assert(draw_totals[DRAW_INDEX] == 3 && draw_totals[DRAW_REPEAT_INDEX] == 1);
    assert(draw_totals[DRAW_INSTANCES] == 5 && draw_totals[DRAW_VERTICES] == 96);
    assert(draw_totals[DRAW_INDICES] == 2 * (LONG64)UINT32_MAX && draw_totals[DRAW_INDIRECT] == 1);
    assert(draw_totals[DRAW_PUSH_BYTES] == 16 && draw_totals[DRAW_SET_COUNT] == 3);
    assert(draw_totals[DRAW_BARRIER] == 1 && !draw_totals[DRAW_END]);
    sample_draw_mix(&list, 1, unix_vkEndCommandBuffer, TRUE);
    assert(draw_totals[DRAW_REPEAT_PIPELINE] == 1 && !draw_totals[DRAW_END]);
    memset(draw_totals, 0, sizeof(draw_totals));
}

static void *end_recording(void *arg)
{
    VkCommandBuffer x = arg;
    assert(!pw_vk_draw_call(unix_vkEndCommandBuffer, &x));
    return NULL;
}

static void test_record_publication(void)
{
    struct buffer a = {0};
    VkCommandBuffer x = &a;
    LONG64 original_batches = draw_batches;
    LONG64 original_records = draw_records;
    unsigned expected = 0;

    assert(offsetof(struct pw_vk_draw_list, records) == 32);
    assert(!pw_vk_draw_call(unix_vkBeginCommandBuffer, &x));
    for (unsigned i = 0; i < PW_VK_DRAW_MAX; ++i) draw(x, expected++);
    assert(a.seen == expected && draw_records == original_records);
    assert(draw_batches == original_batches && a.draws->pending_batches == 1);
    pthread_t worker;
    assert(!pthread_create(&worker, NULL, end_recording, x));
    assert(!pthread_join(worker, NULL));
    assert(draw_records == original_records + expected);
    assert(draw_batches == original_batches + 1 && !a.draws->pending_batches);

    assert(!pw_vk_draw_call(unix_vkBeginCommandBuffer, &x));
    draw(x, expected++);
    assert(!pw_vk_draw_call(unix_vkCmdPipelineBarrier, &x));
    draw(x, expected);
    assert(!pw_vk_draw_call(unix_vkResetCommandBuffer, &x));
    assert(a.seen == expected && draw_records == original_records + expected);

    assert(!pw_vk_draw_call(unix_vkBeginCommandBuffer, &x));
    draw(x, expected++);
    assert(!pw_vk_draw_call(unix_vkCmdPipelineBarrier, &x));
    assert(!pw_vk_draw_call(unix_vkBeginCommandBuffer, &x));
    assert(draw_records == original_records + expected);

    draw(x, expected++);
    assert(pw_vk_draw_call(unix_vkCmdSetBlendConstants, &x) == STATUS_INVALID_PARAMETER);
    draw(x, expected);
    decline = TRUE;
    assert(!pw_vk_draw_call(unix_vkEndCommandBuffer, &x));
    decline = FALSE;
    assert(a.seen == expected + 1 && draw_records == original_records + expected);
    assert(draw_batches == original_batches + 4);

    assert(!pw_vk_draw_call(unix_vkBeginCommandBuffer, &x));
    draw(x, a.seen);
    assert(!pw_vk_draw_call(unix_vkCmdPipelineBarrier, &x));
    draw(x, a.seen);
    pw_vk_draw_free(a.draws);
    pw_vk_draw_free(NULL);
    assert(draw_records == original_records + expected + 1 && a.seen == expected + 2);
    calls = replays = direct = 0;
}
#endif

static void test_direct_snapshots(void)
{
    struct buffer buffer = {0};
    VkCommandBuffer x = &buffer;
    VkDescriptorSet set = UINT64_C(0x123456789);
    VkBuffer vertex = UINT64_C(0xfedcba987);
    VkDeviceSize offset = UINT64_C(0x110000011);
    uint32_t dynamic = 17;
    assert(!pw_vk_draw_call(unix_vkBeginCommandBuffer, &x));
    vkCmdBindDescriptorSets(x, 1, 7, 3, 1, &set, 1, &dynamic);
    vkCmdBindDescriptorSets(x, 0, 5, 0, 1, &set, 0, NULL);
    vkCmdBindVertexBuffers(x, 5, 1, &vertex, &offset);
    vkCmdBindPipeline(x, 1, UINT64_C(0x100000123));
    set = vertex = offset = dynamic = 0;
    assert(x->draws->count == 4 && x->draws->used_words == 5);
    unsigned char constants[12] = {1, 2, 3, 4};
    VkViewport viewports[2];
    VkRect2D scissors[2];
    memset(viewports, 0x35, sizeof(viewports));
    memset(scissors, 0x46, sizeof(scissors));
    vkCmdPushConstants(x, 7, 3, 4, sizeof(constants), constants);
    vkCmdSetViewport(x, 3, 2, viewports);
    vkCmdSetScissor(x, 2, 2, scissors);
    memset(constants, 0, sizeof(constants));
    memset(viewports, 0, sizeof(viewports));
    memset(scissors, 0, sizeof(scissors));
    assert(x->draws->count == 7 && x->draws->used_words == 17);
    const struct pw_vk_draw_record *r = x->draws->records;
    assert(r[0].code == unix_vkCmdBindDescriptorSets && r[0].args.sets.commandBuffer == x);
    assert(r[0].args.sets.firstSet == 3 && r[0].args.sets.layout == 7);
    assert(r[0].args.sets.pDescriptorSets[0] == UINT64_C(0x123456789));
    assert(r[0].args.sets.pDynamicOffsets[0] == 17 && r[0].args.sets.dynamicOffsetCount == 1);
    assert(!r[1].args.sets.pDynamicOffsets && r[1].args.sets.pDescriptorSets[0] == UINT64_C(0x123456789));
    assert(r[2].code == unix_vkCmdBindVertexBuffers && r[2].args.vertex.firstBinding == 5);
    assert(r[2].args.vertex.pBuffers[0] == UINT64_C(0xfedcba987));
    assert(r[2].args.vertex.pOffsets[0] == UINT64_C(0x110000011));
    assert(r[3].code == unix_vkCmdBindPipeline && r[3].args.pipeline.pipeline == UINT64_C(0x100000123));
    assert(r[4].code == unix_vkCmdPushConstants && r[4].args.push.size == 12);
    assert(((const unsigned char *)r[4].args.push.pValues)[3] == 4 && r[4].args.push.offset == 4);
    assert(r[5].code == unix_vkCmdSetViewport && r[5].args.viewport.firstViewport == 3);
    assert(((const unsigned char *)r[5].args.viewport.pViewports)[sizeof(viewports)-1] == 0x35);
    assert(r[6].code == unix_vkCmdSetScissor && r[6].args.scissor.firstScissor == 2);
    assert(((const unsigned char *)r[6].args.scissor.pScissors)[sizeof(scissors)-1] == 0x46);
    assert(!pw_vk_draw_call(unix_vkResetCommandBuffer, &x));
    pw_vk_draw_free(x->draws);
    calls = replays = direct = 0;
}

static void test_scalar_records(void (*emit)(VkCommandBuffer))
{
    struct buffer a = {0};
    VkCommandBuffer x = &a;
    assert(!pw_vk_draw_call(unix_vkBeginCommandBuffer, &x));
    unsigned initial = calls;
    memset(scalar_seen, 0, sizeof(scalar_seen));
    verify_scalars = 1;
    emit(x);
    assert(calls == initial + 1 && x->draws->count == 28);
    assert(!pw_vk_draw_call(unix_vkEndCommandBuffer, &x));
    verify_scalars = 0;
    unsigned distinct = 0;
    for (unsigned i = 0; i < unix_count; ++i) distinct += scalar_seen[i];
    assert(distinct == 124 && calls == initial + 2);
    pw_vk_draw_free(a.draws);
    calls = replays = direct = 0;
}

int main(void)
{
    test_exact_payloads();
#if PC5_TRACE
    test_draw_mix();
#endif
    test_direct_snapshots();
    test_array_records();
    test_scalar_records(emit_scalar_records);
    test_scalar_records(emit_direct_records);
    test_bind_replay();
#if PC5_TRACE
    test_record_publication();
    LONG64 before_records = draw_records;
    LONG64 before_batches = draw_batches;
#endif
    pthread_t threads[6];
    for (unsigned i=0; i<6; ++i) assert(!pthread_create(threads+i,NULL,sequence,NULL));
    for (unsigned i=0; i<6; ++i) assert(!pthread_join(threads[i],NULL));
#if PC5_TRACE
    assert(draw_records == before_records + 6 * 8193);
    assert(draw_batches == before_batches + 6 * 87);
#endif
    struct buffer a = {0};
    VkCommandBuffer x = &a;
    uint8_t bytes[129] = {0};
    uint32_t offsets[2] = {3,212};
    uint64_t sets[2] = {19,UINT64_C(0x100000005)};
    struct vkCmdPushConstants_params push = {.commandBuffer=x,.size=128,.pValues=bytes};
    struct vkCmdBindDescriptorSets_params bind = {.commandBuffer=x,.descriptorSetCount=2,
        .pDescriptorSets=sets,.dynamicOffsetCount=2,.pDynamicOffsets=offsets};
    struct vkCmdBindVertexBuffers_params vertex = {.commandBuffer=x,.bindingCount=2,.pBuffers=sets,.pOffsets=sets};
    bytes[127] = 43;
    assert(!pw_vk_draw_call(unix_vkBeginCommandBuffer,&x));
    assert(!pw_vk_draw_call(unix_vkCmdPushConstants,&push));
    assert(!pw_vk_draw_call(unix_vkCmdBindDescriptorSets,&bind));
    assert(!pw_vk_draw_call(unix_vkCmdBindVertexBuffers,&vertex));
    bytes[127] = offsets[1] = sets[1] = sets[0] = 0;
    assert(!replays);
    push.size = 129;
    assert(!pw_vk_draw_call(unix_vkCmdPushConstants,&push));
    assert(replays == 4 && direct == 1);
    bind.dynamicOffsetCount = UINT32_MAX;
    vertex.bindingCount = UINT32_MAX;
    assert(!pw_vk_draw_call(unix_vkCmdBindDescriptorSets,&bind));
    assert(!pw_vk_draw_call(unix_vkCmdBindVertexBuffers,&vertex));
    assert(direct == 3);
    assert(sizeof(struct pw_vk_draw_record) <= 64);
    assert(sizeof(struct pw_vk_draw_list) <= 8192);
    assert(sizeof(a.draws->storage) == 1536);
    push.size = 128;
    bytes[127] = 43;
    for (unsigned i = 0; i < 11; ++i)
        assert(!pw_vk_draw_call(unix_vkCmdPushConstants, &push));
    assert(a.draws->count == 11 && a.draws->used_words == 176);
    assert(!pw_vk_draw_call(unix_vkCmdPushConstants, &push));
    assert(a.draws->count == 0 && !a.draws->used_words && replays == 16);
    assert(!pw_vk_draw_call(unix_vkCmdPushConstants, &push));
    assert(!pw_vk_draw_call(unix_vkResetCommandBuffer, &x));
    assert(!a.draws->count && !a.draws->used_words);
    draw(x,0);
    unsigned before = calls;
    assert(pw_vk_draw_call(unix_vkCmdSetBlendConstants, &x) == STATUS_INVALID_PARAMETER);
    assert(calls == before + 1 && a.seen == 1 && !a.draws->tail_args);
    a.seen = 0;
    draw(x,0);
    a.draws->tail_code = unix_vkDestroyDevice;
    a.draws->tail_args = &x;
    assert(replay_draws(a.draws) == STATUS_INVALID_PARAMETER && !a.seen);
    VkCommandBuffer wrong_buffer = NULL;
    a.draws->tail_code = unix_vkCmdPipelineBarrier;
    a.draws->tail_args = &wrong_buffer;
    assert(replay_draws(a.draws) == STATUS_INVALID_PARAMETER && !a.seen);
    a.draws->tail_args = NULL;
    draw(x,1);
    struct buffer other = {0};
    a.draws->records[1].args.indexed.commandBuffer = &other;
    assert(replay_draws(a.draws) == STATUS_INVALID_PARAMETER && !a.seen && !other.seen);
    a.draws->records[1].args.indexed.commandBuffer = x;
    a.draws->records[1].code = unix_vkCmdPipelineBarrier;
    assert(replay_draws(a.draws) == STATUS_INVALID_PARAMETER && !a.seen);
    a.draws->records[1].code = UINT32_MAX;
    assert(replay_draws(a.draws) == STATUS_INVALID_PARAMETER && !a.seen);
    a.draws->records[1].code = unix_vkDestroyDevice;
    assert(replay_draws(a.draws) == STATUS_INVALID_PARAMETER && !a.seen);
    a.draws->count = PW_VK_DRAW_MAX + 1;
    assert(replay_draws(a.draws) == STATUS_INVALID_PARAMETER && !a.seen);
    pw_vk_draw_free(a.draws);
#if PC5_TRACE
    assert(sample_calls && sample_ticks == sample_calls && sample_records);
    LONG64 sampled = 0;
    for (unsigned i = 0; i <= DRAW_SCISSOR; ++i) sampled += draw_totals[i];
    assert(sampled + draw_totals[DRAW_SCALAR] + draw_totals[DRAW_BUFFER_OFFSETS] == sample_records);
    assert(draw_totals[DRAW_END] + draw_totals[DRAW_BARRIER] + draw_totals[DRAW_OTHER] == sample_tails);
#endif
    puts("Wine Vulkan 64: 124 extra value commands via 2 packets, 8192 draws via 86 batches, 6 concurrent producers, reset, ordering and snapshots passed");
}
