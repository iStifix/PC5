/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>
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
    puts("frame timing: percentiles, long gaps and maximum passed");
    return 0;
}
