#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Use the actual command storage and reset implementations with a finite heap."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    ps5 = Path(sys.argv[1]) / "src/amd/vulkan/winsys/ps5"
    src = (ps5 / "radv_ps5_cs.c").read_text()
    ws = (ps5 / "radv_ps5_winsys.h").read_text()
    initial = src.index("#define RADV_PS5_CS_INITIAL_DW")
    start = src.index("unsigned radv_ps5_cs_pressure;")
    reset = src.index("static void\nradv_ps5_cs_reset(")
    parts = [ws[ws.index("struct radv_ps5_cs_chunk {"):ws.index("/* Pressure sampled by")],
             src[initial:src.index("/* The most words", initial)],
             src[start:src.index("static enum radeon_bo_domain", start)],
             src[src.index("static void\nradv_ps5_cs_grow("):src.index("static void\nradv_ps5_cs_emit_nops(")],
             src[reset:src.index("static bool\nradv_ps5_cs_chain", reset)]]
    assert "cs_create_fail=%u cs_grow_fail=%u cs_backoff=%u cs_limited=%u cs_reused=%u cs_shrink=%u" in src
    with tempfile.TemporaryDirectory(prefix="pc5-record-") as tmp:
        exe = Path(tmp) / "record"
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-x", "c", "-", "-o", exe],
                       input=FIXTURE.replace("@SOURCE@", "\n".join(parts)), text=True, check=True, timeout=30)
        result = subprocess.run([exe], text=True, stderr=subprocess.PIPE, timeout=10)
        if result.returncode:
            sys.exit(result.stderr or f"recording test exited with {result.returncode}")
        assert "cs_failure words=20480 required=20480 growth=0 requested=20480" in result.stderr
        assert "cs_failure words=20480 required=20480 growth=1 requested=81920" in result.stderr


FIXTURE = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define __PROSPERO__ 1
#define PC5_TRACE 0
#define VK_SUCCESS 0
#define VK_ERROR_OUT_OF_HOST_MEMORY (-1)
#define MAX2(a,b) ((a) > (b) ? (a) : (b))
#define MIN2(a,b) ((a) < (b) ? (a) : (b))
typedef int VkResult;
enum amd_ip_type { IP };
struct ac_cmdbuf { uint32_t *buf, max_dw, cdw, reserved_dw; };
struct radv_ps5_barriers { unsigned first, last; };
struct radeon_winsys;
#define radv_ps5_winsys(ws) ((struct radv_ps5_winsys *)(ws))
struct util_dynarray { struct radv_ps5_cs_chunk *data; unsigned n; };
static bool refuse_slot;
#define util_dynarray_init(a,ctx) (*(a) = (struct util_dynarray){0})
#define util_dynarray_fini(a) free((a)->data)
#define util_dynarray_clear(a) ((a)->n = 0)
#define util_dynarray_num_elements(a,t) ((a)->n)
#define util_dynarray_element(a,t,i) (&(a)->data[i])
#define util_dynarray_grow(a,t,nr) (refuse_slot || (a)->n == 16 ? NULL : \
    ((a)->data ? (void)0 : (void)((a)->data = calloc(16, sizeof(t))), &(a)->data[(a)->n++]))
#define util_dynarray_pop(a,t) ((a)->data[--(a)->n])

/* The SDK wrapper owns both direct and libc words. A failed shrink
 * preserves the old allocation. No caller may resize a borrowed block. */
static size_t available, requested, calls, shrinks, wrapped, frees;
static size_t direct_frees, libc_frees;
static bool no_libc, refuse_shrink;
static void *borrowed;
static void *ps5_heap_malloc(size_t n) {
    ++calls;
    return n <= available ? malloc(n) : NULL;
}
static bool ps5_heap_owns(void *p) { return p && p != borrowed; }
static void *ps5_heap_realloc(void *p, size_t n) {
    assert(ps5_heap_owns(p) && n == 81920);
    ++shrinks;
    return refuse_shrink ? NULL : realloc(p, n);
}
static void *fallback(size_t n) {
    ++wrapped;
    requested = n;
    /* The linked SDK's __wrap_malloc always enters the PS5 heap
     * before libc, even when a preceding direct call just missed. */
    void *p = ps5_heap_malloc(n);
    if (p) return p;
    assert(!borrowed || no_libc);
    return no_libc ? NULL : (borrowed = malloc(n));
}
static void release(void *p) {
    if (p && p == borrowed) { borrowed = NULL; ++libc_frees; }
    else if (p) ++direct_frees;
    ++frees;
    free(p);
}
static struct radv_ps5_cs *radv_ps5_cs(struct ac_cmdbuf *base) { return (struct radv_ps5_cs *)base; }
#define malloc fallback
#define free release
@SOURCE@
#undef free
#undef malloc
enum { MIN_DW = RADV_PS5_CS_INITIAL_DW, MAX_DW = RADV_PS5_CS_MAX_CHUNK_DW };
static unsigned probes;
void *pc5_heap_try_growth(size_t n) {
    ++probes;
    return ps5_heap_malloc(n);
}

static struct radv_ps5_cs *create(void)
{
    struct ac_cmdbuf *base = radv_ps5_cs_create(NULL, IP, false);
    assert(base && base->buf && base->max_dw == MIN_DW);
    return radv_ps5_cs(base);
}
static void reset(struct radv_ps5_cs *cs, unsigned n)
{
    for (unsigned i = 0; i < n; ++i) {
        radv_ps5_cs_reset(&cs->base);
        assert(!cs->base.cdw && !cs->base.reserved_dw && !cs->words_in_chunks && !cs->chunks.n);
        assert(!cs->barriers.first && !cs->buf_starts_submission && !cs->split_at && !cs->status);
    }
}

static void grow(struct radv_ps5_cs *cs, unsigned min)
{
    uint32_t *before = cs->base.buf;
    unsigned last = cs->base.max_dw - 1;
    before[last] = last;
    cs->base.cdw = last + 1;
    cs->barriers = (struct radv_ps5_barriers){1, 29};
    cs->buf_starts_submission = true;
    radv_ps5_cs_grow(&cs->base, min);
    assert(!cs->status && cs->base.buf && cs->base.buf != before && cs->base.max_dw >= min + 16);
    assert(cs->base.max_dw >= MIN_DW && !cs->base.cdw && !cs->base.reserved_dw);
    struct radv_ps5_cs_chunk *old = &cs->chunks.data[cs->chunks.n - 1];
    assert(old->words == before && old->words[last] == last && old->cdw == last + 1);
    assert(old->starts_submission && old->barriers.first == 1 && old->barriers.last == 29);
    assert(!cs->buf_starts_submission && !cs->barriers.first);
}

static void shrinking(void)
{
    available = MAX_DW * 4;
    struct radv_ps5_cs *cs = create();
    grow(cs, 0);
    uint32_t *old = cs->base.buf;
    reset(cs, 16);
    assert(!cs->small_resets && !shrinks && cs->base.buf == old);
    assert(!probes);
    radv_ps5_recording_pressure(1);
    reset(cs, 7);
    cs->base.cdw = cs->base.max_dw;
    reset(cs, 1);
    assert(!cs->small_resets && !shrinks);
    size_t before = calls;
    available = 0;
    refuse_shrink = true;
    reset(cs, 8);
    assert(cs->base.buf == old && cs->base.max_dw == 2 * MIN_DW && shrinks == 1);
    refuse_shrink = false;
    reset(cs, 8);
    assert(cs->base.max_dw == MIN_DW && shrinks == 2 && wrapped == 1 && calls == before);
    assert(radv_ps5_cs_shrink == 1 && !radv_ps5_cs_trims);
    radv_ps5_cs_destroy(&cs->base);

    /* The wrapped libc owner is replaced only after a fresh allocation. */
    available = MIN_DW * 4;
    cs = create();
    available = 0;
    grow(cs, MIN_DW + 1);
    assert(borrowed == cs->base.buf && requested == (MIN_DW + 17) * 4);
    reset(cs, 9);
    assert(cs->base.buf == borrowed && shrinks == 2);
    available = MIN_DW * 4;
    reset(cs, 8);
    assert(!borrowed && cs->base.max_dw == MIN_DW && shrinks == 2 && radv_ps5_cs_trims == 1);
    radv_ps5_cs_destroy(&cs->base);
}

static void cycles(void)
{
    available = MAX_DW * 4;
    struct radv_ps5_cs *cs = create();
    size_t before = shrinks;
    /* Each cycle originally doubled then trimmed at eight small resets. */
    for (unsigned i = 0; i < 14739; ++i) {
        if (cs->base.max_dw == MIN_DW)
            grow(cs, 1);
        else
            cs->base.cdw = MIN_DW + 1;
        reset(cs, 9);
    }
    assert(shrinks == before + 1 && cs->trim_shift == 1 && cs->base.max_dw == 2 * MIN_DW);
    reset(cs, 8);
    assert(shrinks == before + 2 && cs->base.max_dw == MIN_DW);
    for (unsigned i = 2; i <= 5; ++i) {
        grow(cs, 0);
        unsigned shift = MIN2(i, 4u);
        assert(cs->trim_shift == shift);
        reset(cs, 8u << shift);
        assert(cs->base.max_dw == 2 * MIN_DW);
        reset(cs, 1);
        assert(cs->base.max_dw == MIN_DW);
    }
    assert(radv_ps5_cs_backoff == 4);
    reset(cs, 32);
    assert(!cs->trim_shift && !cs->trim_window);
    grow(cs, 1);
    reset(cs, 9);
    grow(cs, 1);
    radv_ps5_recording_pressure(0);
    reset(cs, 1);
    assert(!cs->trim_shift && !cs->trim_window && !cs->growth_hold);
    radv_ps5_cs_destroy(&cs->base);
}

static void refusals(void)
{
    radv_ps5_recording_pressure(1);
    no_libc = true;
    available = 0;
    size_t refused = calls;
    assert(!radv_ps5_cs_create(NULL, IP, false) && radv_ps5_cs_create_fail == 1);
    assert(calls == refused + 1);
    available = MAX_DW * 4;
    struct radv_ps5_cs *cs = create();
    uint32_t *first = cs->base.buf;
    grow(cs, 0);
    uint32_t *second = cs->base.buf;
    second[0] = 42;
    available = 0;
    radv_ps5_cs_grow(&cs->base, 8);
    assert(cs->status == VK_ERROR_OUT_OF_HOST_MEMORY && cs->base.buf == second && second[0] == 42);
    assert(radv_ps5_cs_grow_fail == 1 && cs->chunks.n == 1 && cs->base.max_dw == 2 * MIN_DW);
    size_t before = frees;
    reset(cs, 1);
    assert(cs->base.buf == first && cs->base.max_dw == MIN_DW && frees == before + 1);
    assert(probes);
    assert(radv_ps5_cs_reused == 1 && cs->growth_hold == 8);

    /* Suppress exactly eight refusals. A large mandatory packet still
     * gets all its words plus padding, including the last dword. */
    before = calls;
    for (unsigned i = 0; i < 8; ++i) {
        available = (MIN_DW + i + 16) * 4;
        grow(cs, MIN_DW + i);
        ++before;
        assert(cs->base.max_dw == MIN_DW + i + 16 && requested == available && calls == before);
        reset(cs, 1);
    }
    assert(!cs->growth_hold && radv_ps5_cs_limited == 8);
    available = MAX_DW * 4;
    grow(cs, 1);
    assert(calls == before + 1 && cs->base.max_dw > 2 * MIN_DW);
    reset(cs, 1);
    refuse_slot = true;
    before = calls;
    uint32_t *tail = cs->base.buf;
    radv_ps5_cs_grow(&cs->base, 1);
    assert(cs->status == VK_ERROR_OUT_OF_HOST_MEMORY && tail == cs->base.buf && !cs->chunks.n);
    assert(calls == before);
    reset(cs, 1);
    radv_ps5_cs_destroy(&cs->base);
    radv_ps5_recording_pressure(0);
}

static void required_storage(void)
{
    radv_ps5_recording_pressure(1);
    no_libc = false;
    refuse_slot = false;
    available = 0;
    size_t before = calls, fallback_frees = libc_frees;
    unsigned checks = probes;
    struct radv_ps5_cs *cs = create();
    assert(cs->base.buf == borrowed && calls == before + 1 && probes == checks);
    radv_ps5_cs_destroy(&cs->base);
    radv_ps5_recording_pressure(0);
    assert(!borrowed && libc_frees == fallback_frees + 1);
    radv_ps5_recording_pressure(1);

    available = MIN_DW * 4;
    cs = create();
    assert(!borrowed && calls == before + 2);
    size_t native_frees = direct_frees;
    /* A mandatory packet larger than a doubled buffer still has only
     * one native attempt, followed by libc if necessary. */
    cs->growth_hold = 3;
    grow(cs, 3 * MIN_DW);
    assert(calls == before + 3 && probes == checks && cs->growth_hold == 3);
    assert(cs->base.max_dw == 3 * MIN_DW + 16 && cs->base.buf == borrowed);
    radv_ps5_cs_destroy(&cs->base);
    radv_ps5_recording_pressure(0);
    assert(!borrowed && libc_frees == fallback_frees + 2 && direct_frees >= native_frees + 1);
    puts("RADV mandatory storage: one PS5 heap attempt each for create, oversized packet and exhaustion");
}

static void shared_retirement(void)
{
    struct radv_ps5_cs *streams[20];
    available = MAX_DW * 4;
    no_libc = true;
    radv_ps5_recording_pressure(1);
    size_t before = calls;
    for (unsigned i = 0; i < 20; ++i) {
        streams[i] = create();
        streams[i]->base.buf[MIN_DW - 1] = i;
        streams[i]->base.cdw = MIN_DW;
    }
    assert(calls == before + 20 && !pc5_cs_take());
    before = direct_frees;
    for (unsigned i = 0; i < 20; ++i)
        radv_ps5_cs_destroy(&streams[i]->base);
    assert(direct_frees == before + 20 + 4);
    available = 0;
    before = calls;
    for (unsigned i = 0; i < 16; ++i) {
        streams[i] = create();
        assert(!streams[i]->base.cdw && !streams[i]->base.reserved_dw);
        for (unsigned j = 0; j < i; ++j)
            assert(streams[i]->base.buf != streams[j]->base.buf);
        streams[i]->base.buf[MIN_DW - 1] = i;
    }
    assert(calls == before && !radv_ps5_cs_create(NULL, IP, false));
    for (unsigned i = 0; i < 16; ++i) {
        assert(streams[i]->base.buf[MIN_DW - 1] == i);
        radv_ps5_cs_destroy(&streams[i]->base);
    }
    before = direct_frees;
    radv_ps5_recording_pressure(0);
    assert(direct_frees == before + 16 && !pc5_cs_take());

    /* A mandatory packet can still consume retired words when both
     * growth and the minimal allocation fail. Oversize may never do so. */
    available = MIN_DW * 4;
    radv_ps5_recording_pressure(1);
    struct radv_ps5_cs *a = create(), *b = create();
    uint32_t *retired = b->base.buf;
    radv_ps5_cs_destroy(&b->base);
    available = 0;
    grow(a, MIN_DW - 16);
    assert(a->base.buf == retired && a->base.max_dw == MIN_DW);
    reset(a, 1);
    radv_ps5_cs_grow(&a->base, MIN_DW + 1);
    assert(a->status == VK_ERROR_OUT_OF_HOST_MEMORY && a->base.buf == retired);
    radv_ps5_cs_destroy(&a->base);
    radv_ps5_recording_pressure(0);
    assert(!pc5_cs_take());
}

int main(void)
{
    shrinking();
    cycles();
    refusals();
    required_storage();
    shared_retirement();
    puts("RADV recording passed both heap owners, 14739 trim cycles, growth backoff, reuse and rollback");
}
"""

if __name__ == "__main__":
    main()
