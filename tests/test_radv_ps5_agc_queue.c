/* SPDX-License-Identifier: GPL-3.0-or-later */
#define main reference_submit_main
#include "test_radv_ps5_submit.c"
#undef main
#include <ps5platform/agc.h>
#include <time.h>

enum { MAXD = 1024 * 1024, CHUNKS = 32, CS = 10 };
static _Alignas(64) uint32_t src[MAXD], saved[MAXD], expected[MAXD], gpu[MAXD];
static struct util_cpu_caps_t { unsigned cacheline; bool has_clflushopt; } caps = {64, true};
static const struct util_cpu_caps_t *util_get_cpu_caps(void) { return &caps; }
static unsigned calls, suspended, full;
static int fail;
struct radv_ps5_agc_sample { uint64_t flush_ns, submit_ns, suspend_ns; bool invalid; };
static uint64_t radv_ps5_agc_clock(void) { static uint64_t t; return ++t; }

#ifndef PC5_AGC_BENCH
static unsigned fences, next;
static void observe(uintptr_t line)
{
    assert(line == (uintptr_t)(gpu + next) && next < full);
    assert(!memcmp(gpu + next, expected + next, 64));
    next += 16;
}
static void flush_one(const void *p, size_t bytes)
{
    assert(bytes && bytes <= 64);
    ++fences;
    observe((uintptr_t)p);
    ++fences;
}
#define radv_ps5_cpu_flush flush_one
#else
static void real_flush(const void *p, size_t bytes)
{
    assert(bytes && bytes <= 64);
    __builtin_ia32_mfence();
    __builtin_ia32_clflush(p);
    __builtin_ia32_mfence();
}
#define radv_ps5_cpu_flush real_flush
#endif

int32_t sceAgcDriverSubmitDcb(struct ps5_agc_submit_description *desc)
{
    assert(desc->words == gpu && desc->word_count == full && !desc->flag);
#ifndef PC5_AGC_BENCH
    assert(next == ((full + 15u) & ~15u) && fences == 4);
#endif
    ++calls;
    return fail == 1 ? -10 : 0;
}
int32_t sceAgcSuspendPoint(void)
{
    ++suspended;
    return fail == 2 ? -20 : 0;
}
#include "publish_queue.inc"
#undef radv_ps5_cpu_flush

static struct radv_ps5_cs streams[CS];
static struct radv_ps5_cs_chunk chunks[CS][CHUNKS];
static struct ac_cmdbuf *list[CS];
static struct radv_winsys_submit_info task;
static struct radv_ps5_layout layout;
static unsigned begin, words;
static uint32_t token;
static void create(unsigned n, unsigned pieces, unsigned width, unsigned step, unsigned offset, bool stamp)
{
    memset(streams, 0, sizeof(streams));
    memset(chunks, 0, sizeof(chunks));
    unsigned used = offset;
    for (unsigned i = 0; i < n; ++i) {
        struct radv_ps5_cs *cs = &streams[i];
        list[i] = &cs->base;
        cs->chunks.size = (pieces - 1) * sizeof(chunks[0][0]);
        cs->chunks.data = chunks[i];
        for (unsigned j = 0; j < pieces; ++j) {
            bool tail = j + 1 == pieces;
            unsigned len = width ? width : ((i+j)%4 ? draw(390) : draw(5000));
            assert(used + len + 64 < MAXD);
            uint32_t *buf = src + used;
            struct radv_ps5_barriers links = {0};
            for (unsigned k = 0; k < len; ++k) buf[k] = (used+k) ^ 0xa5119u;
            for (unsigned k = offset; step && k + RADV_PS5_BARRIER_DW <= len; k += step)
                radv_ps5_barrier_record(&links, buf, k, 0x10000, 20, 12u << 12);
            if (tail) {
                cs->base.buf = buf;
                cs->base.cdw = len;
                cs->barriers = links;
            } else {
                chunks[i][j] = (struct radv_ps5_cs_chunk){.words = buf, .cdw = len, .barriers = links,
                                                          .starts_submission = (j & 1) != 0};
                cs->words_in_chunks += len;
                if (j & 1) cs->split_at = cs->words_in_chunks;
            }
            used += len;
        }
    }
    task = (struct radv_winsys_submit_info){list, list + 1, list + n - 1, 1, n-2, 1};
    assert(radv_ps5_plan(&task, stamp ? 14 : 0, &layout));
    assert(layout.parts == 1);
    begin = stamp ? 6 : 0;
    words = layout.peak;
    full = layout.words;
    token = UINT32_MAX - offset;
    assert(used == offset + words && full < MAXD - 32);
}

#ifndef PC5_AGC_BENCH
static void compare(unsigned seed)
{
    uint32_t old_value = token, new_value = token;
    memset(expected, 0x56, (full + 16) * 4);
    memset(gpu, 0x56, (full + 16) * 4);
    memcpy(saved, src, (words + 16) * 4);
    next = fences = calls = suspended = 0;
    fail = seed % 3;
    assert(radv_ps5_assemble(&task, &layout, expected, expected + begin, NULL, &old_value) == expected + begin + words);
    uint32_t *dirty = gpu;
    uint32_t *at = pc5_agc_assemble(&task, gpu + begin, &new_value, &dirty);
    assert(at == gpu + begin + words && dirty == gpu + next && old_value == new_value);
    assert(fences == 2 && !memcmp(expected, gpu, (full + 16) * 4));
    assert(!memcmp(saved, src, (words + 16) * 4));
    for (unsigned i = words + begin; i < full; ++i) gpu[i] = expected[i] = 0x419317u ^ i;
    struct radv_ps5_agc_sample sample = {0};
    assert(radv_ps5_submit_dcb_range(gpu, full, dirty, seed & 1 ? &sample : NULL) == -10 * fail);
    assert(calls == 1 && suspended == (fail != 1));
    assert(!memcmp(expected, gpu, (full + 16) * 4));
    assert(pc5_agc_line_copy(&layout, gpu) == (layout.peak >= 16384));
}

int main(void)
{
    unsigned cases = 0;
    const unsigned steps[] = {0, 17, 18, 32, 127, 144, 145, 163, 313, 1231, 4126};
    for (unsigned k = 0; k < 768; ++k) {
        create(3 + draw(7), 1 + draw(16), 0, steps[k % 11], k % 16, k & 1);
        compare(cases++);
    }
    for (unsigned i = 0; i < 16; ++i) {
        create(4, 32, 2049, 145, i, i & 1);
        compare(cases++);
        create(3, 1, 1024, 0, i, i & 1);
        compare(cases++);
    }
    create(4, 1, 4096, 0, 0, false);
    assert(pc5_agc_line_copy(&layout, gpu));
    assert(!pc5_agc_line_copy(&layout, gpu + 1));
    caps.cacheline = 128;
    assert(!pc5_agc_line_copy(&layout, gpu));
    caps.cacheline = 64;
    caps.has_clflushopt = false;
    assert(!pc5_agc_line_copy(&layout, gpu));
    caps.has_clflushopt = true;
    layout.parts = 2;
    assert(!pc5_agc_line_copy(&layout, gpu));
    printf("AGC queue passed %u comparisons, exact lines and barriers, immutable recordings and native failure order\n", cases);
}
#else
static uint64_t ns(void)
{
    struct timespec ts;
    assert(!clock_gettime(CLOCK_MONOTONIC, &ts));
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}
static uint64_t run(bool fast, unsigned count)
{
    uint64_t start = ns();
    for (unsigned i = 0; i < count; ++i) {
        uint32_t value = i;
        uint32_t *dirty = gpu;
        if (fast)
            pc5_agc_assemble(&task, gpu + begin, &value, &dirty);
        else
            radv_ps5_assemble(&task, &layout, gpu, gpu + begin, NULL, &value);
        for (unsigned j = words + begin; j < full; ++j) gpu[j] = value + j;
        radv_ps5_submit_dcb_range(gpu, full, dirty, NULL);
        __asm__ volatile("" : : "r"(gpu), "r"(value) : "memory");
    }
    return ns() - start;
}
static uint64_t median(uint64_t *times)
{
    for (unsigned i = 0; i < 9; ++i)
        for (unsigned j = i + 1; j < 9; ++j)
            if (times[j] < times[i]) {
                uint64_t x = times[i]; times[i] = times[j]; times[j] = x;
            }
    return times[4];
}
int main(void)
{
    (void)saved; (void)expected;
    const unsigned steps[] = {0, 1531, 137, 17};
    const unsigned widths[] = {2048,8192,65536};
    for (unsigned w = 0; w < 3; ++w) {
        unsigned width = widths[w];
        for (unsigned k = 0; k < 4; ++k) {
            create(4, 3, width, steps[k], 13, true);
            assert(pc5_agc_line_copy(&layout, gpu));
            const unsigned reps = 1 + 1000000u / full;
            uint64_t old[9], opt[9];
            run(false, 2); run(true, 2);
            for (unsigned r = 0; r < 9; ++r) {
                if (r & 1) {old[r] = run(false, reps); opt[r] = run(true, reps);}
                else {opt[r] = run(true, reps); old[r] = run(false, reps);}
            }
            printf("%u KiB step=%u R132=%.1f R133=%.1f ns/submit\n", words/256, steps[k],
                   (double)median(old)/reps, (double)median(opt)/reps);
        }
    }
    return 0;
}
#endif
