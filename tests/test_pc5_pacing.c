/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>
#ifndef PC5_TRACE
#define PC5_TRACE 1
#endif
#include "pw_pc5_pacing.h"

int main(void)
{
    PwPc5Pacing p = { 0 };
    assert(!pw_pc5_pacing_percentile(&p, 95));
    for (int i = 0; i < 95; i++) pw_pc5_pacing_note(&p, 16666667);
    for (int i = 0; i < 4; i++) pw_pc5_pacing_note(&p, 33333333);
    pw_pc5_pacing_note(&p, 245000000);
    assert(p.count == 100 && p.over25 == 5 && p.over50 == 1);
    assert(pw_pc5_pacing_percentile(&p, 50) == 17 && pw_pc5_pacing_percentile(&p, 95) == 17);
    assert(pw_pc5_pacing_percentile(&p, 99) == 33 && p.max_us == 245000);
    assert(pw_pc5_pacing_percentile(&p, 100) == 128);
#if PC5_TRACE
    assert(p.over33 == 5 && !p.lost);
    assert(p.flip_us[94] == 16666 && p.flip_us[95] == 33333 && p.flip_us[99] == 245000);

    memset(&p, 0, sizeof(p));
    pw_pc5_pacing_note(&p, 33000000);
    pw_pc5_pacing_note(&p, 33001000);
    assert(p.over33 == 1);
    for (unsigned i = 2; i < PW_PC5_FLIP_CAPACITY; ++i) pw_pc5_pacing_note(&p, 17000000);
    assert(!p.lost && p.count == PW_PC5_FLIP_CAPACITY);
    PwPc5Pacing full = p;
    pw_pc5_pacing_note(&p, 51000000);
    pw_pc5_pacing_note(&p, 73000000);
    assert(p.lost == 2 && p.count - p.lost == PW_PC5_FLIP_CAPACITY);
    assert(p.over25 == 4 && p.over33 == 3 && p.over50 == 2 && p.max_us == 73000);
    assert(!memcmp(full.flip_us, p.flip_us, sizeof(p.flip_us)));

    memset(&p, 0, sizeof(p));
    pw_pc5_pacing_note(&p, UINT64_C(4294967296000));
    assert(p.count == 1 && !p.lost && p.flip_us[0] == UINT64_C(4294967296));
    assert(p.max_us == UINT32_MAX);
#endif
    puts("frame timing: percentiles, long gaps and maximum passed");
    return 0;
}
