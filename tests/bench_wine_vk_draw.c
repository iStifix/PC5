/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test_wine_vk_draw.py generates the matching PE fallback and Unix replay. */
#define _GNU_SOURCE
#include <time.h>
#include "draw.inc"

struct run_case {
    unsigned variant, length, profile, rounds, salt;
    uint64_t digest, commands, elapsed;
};
static pthread_barrier_t gate;
static _Thread_local uint64_t hash, delivered;
static _Thread_local unsigned old_replay;
static uint64_t read_clock(void)
{
    struct timespec t;
    assert(!clock_gettime(CLOCK_MONOTONIC, &t));
    return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static inline void fold(uint64_t x)
{
    hash = ((hash << 7) | (hash >> 57)) ^ x;
}

static NTSTATUS mock_device(unsigned int code, void *data)
{
    fold(code);
    ++delivered;
    switch (code)
    {
    case unix_vkCmdDrawIndexed:
    {
        const struct vkCmdDrawIndexed_params *p = data;
        fold(p->firstIndex + p->instanceCount + (uint64_t)p->indexCount * 17);
        fold((uint32_t)p->vertexOffset + (uint64_t)p->firstInstance);
        break;
    }
    case unix_vkCmdBindPipeline:
    {
        const struct vkCmdBindPipeline_params *p = data;
        fold(p->pipeline ^ p->pipelineBindPoint);
        break;
    }
    case unix_vkCmdBindDescriptorSets:
    {
        const struct vkCmdBindDescriptorSets_params *p = data;
        fold(p->layout ^ p->firstSet ^ p->pipelineBindPoint);
        assert(p->descriptorSetCount == 1 && p->pDescriptorSets);
        fold(p->pDescriptorSets[0]);
        if (p->dynamicOffsetCount) fold(p->pDynamicOffsets[0]);
        break;
    }
    case unix_vkCmdBindVertexBuffers:
    {
        const struct vkCmdBindVertexBuffers_params *p = data;
        assert(p->bindingCount == 1);
        fold(p->pBuffers[0] + p->pOffsets[0] + p->firstBinding);
        break;
    }
    case unix_vkCmdDraw:
    {
        const struct vkCmdDraw_params *p = data;
        fold(p->vertexCount + (uint64_t)p->instanceCount * 17);
        fold(p->firstVertex + p->firstInstance);
        break;
    }
    case unix_vkCmdSetCullMode:
        fold(((struct vkCmdSetCullMode_params *)data)->cullMode);
        break;
    case unix_vkCmdSetFrontFace:
        fold(((struct vkCmdSetFrontFace_params *)data)->frontFace);
        break;
    case unix_vkCmdSetDepthTestEnable:
        fold(((struct vkCmdSetDepthTestEnable_params *)data)->depthTestEnable);
        break;
    case unix_vkCmdSetPrimitiveTopology:
        fold(((struct vkCmdSetPrimitiveTopology_params *)data)->primitiveTopology);
        break;
    case unix_vkCmdPipelineBarrier:
    case unix_vkEndCommandBuffer:
        --delivered;
        break;
    default: abort();
    }
    return STATUS_SUCCESS;
}

static NTSTATUS mock_unix(unsigned int code, void *args)
{
    if (code == unix_pw_vk_batch) return old_replay ? before_replay(args) : replay_draws(args);
    return STATUS_SUCCESS;
}

static void emit_commands(const struct run_case *work, VkCommandBuffer cb)
{
    unsigned value = work->salt;
    for (unsigned n = 0; n < work->rounds; ++n)
    {
        for (unsigned j = 0; j < work->length; ++j, ++value)
        {
            VkBuffer buffer = UINT64_C(0x100000000) + value;
            VkDeviceSize offset = value * 8;
            VkDescriptorSet set = UINT64_C(0x200000000) + value;
            uint32_t dynamic = value * 4;
            if (work->profile == 2)
            {
                switch (j % 4)
                {
                case 0: vkCmdSetCullMode(cb, value & 3); break;
                case 1: vkCmdSetFrontFace(cb, value & 1); break;
                case 2: vkCmdSetDepthTestEnable(cb, value & 1); break;
                case 3: vkCmdSetPrimitiveTopology(cb, value % 6); break;
                }
                continue;
            }
            switch (work->profile ? j % 8 : 0)
            {
            case 0: case 7: vkCmdDrawIndexed(cb, value, 2, j, -7, value); break;
            case 1: vkCmdBindPipeline(cb, 0, buffer); break;
            case 2: case 4: vkCmdBindDescriptorSets(cb, 0, buffer, 1, 1, &set, 0, NULL); break;
            case 3: case 6: vkCmdBindDescriptorSets(cb, 0, buffer, 0, 1, &set, 1, &dynamic); break;
            case 5: vkCmdBindVertexBuffers(cb, 0, 1, &buffer, &offset); break;
            }
        }
        if (cb->draws->count)
            assert(!pw_vk_draw_boundary(unix_vkCmdPipelineBarrier, &cb, FALSE));
    }
}

static void *worker(void *arg)
{
    struct run_case *work = arg;
    struct buffer buffer = {0};
    VkCommandBuffer cb = &buffer;
    assert(!pw_vk_draw_boundary(unix_vkBeginCommandBuffer, &cb, FALSE));
    assert(cb->draws);
    hash = delivered = 0;
    old_replay = !work->variant;
    pthread_barrier_wait(&gate);
    uint64_t start = read_clock();
    if (work->variant) emit_commands(work, cb);
    else emit_before(work, cb);
    work->elapsed = read_clock() - start;
    work->commands = delivered;
    work->digest = hash;
    pw_vk_draw_free(cb->draws);
    return NULL;
}

static uint64_t run(unsigned variant, unsigned length, unsigned profile, unsigned threads,
                    unsigned rounds, uint64_t *expected, int reference)
{
    pthread_t ids[6];
    struct run_case work[6] = {0};
    assert(!pthread_barrier_init(&gate, NULL, threads));
    for (unsigned i = 0; i < threads; ++i)
    {
        work[i] = (struct run_case){.variant = variant, .length = length, .profile = profile,
                                    .rounds = rounds, .salt = i * 12345 + 3};
        assert(!pthread_create(&ids[i], NULL, worker, &work[i]));
    }
    uint64_t slowest = 0;
    for (unsigned i = 0; i < threads; ++i)
    {
        assert(!pthread_join(ids[i], NULL));
        assert(work[i].commands == (uint64_t)length * rounds);
        if (work[i].elapsed > slowest) slowest = work[i].elapsed;
        if (reference) expected[i] = work[i].digest;
        else assert(expected[i] == work[i].digest);
    }
    assert(!pthread_barrier_destroy(&gate));
    return slowest;
}

static void compare(unsigned threads, unsigned profile, unsigned length)
{
    unsigned rounds = 550000 / length;
    uint64_t expected[6] = {0};
    for (unsigned trial = 0; trial < 10; ++trial)
    {
        uint64_t pair[2];
        for (unsigned index = 0; index < 2; ++index)
        {
            unsigned variant = (index + trial) % 2;
            pair[variant] = run(variant, length, profile, threads, rounds, expected,
                                !trial && !index);
        }
        if (trial)
            printf("%u %u %u %.5f %.5f\n", threads, profile, length,
                   (double)pair[0] / (length * rounds), (double)pair[1] / (length * rounds));
    }
}

int main(void)
{
    const unsigned lengths[] = {8, 42, 96};
    for (unsigned threads = 1; threads <= 6; threads += 5)
        for (unsigned profile = 0; profile < 3; ++profile)
            for (unsigned i = 0; i < ARRAY_SIZE(lengths); ++i)
                compare(threads, profile, lengths[i]);
    return 0;
}
