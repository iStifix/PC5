/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Use the existing queue fixture to exercise the production PM4 walker and reporter. */
#define main submit_fixture
#include "test_radv_ps5_submit.c"
#undef main

#define CTX(reg) (((reg) - SI_CONTEXT_REG_OFFSET) / 4)
#define GE ((R_03096C_GE_CNTL - CIK_UCONFIG_REG_OFFSET) / 4)

static void report_draw(void)
{
    _Alignas(8) uint32_t gpu[2] = {0};
    uint32_t payload[] = {
        PKT3(PKT3_SET_CONTEXT_REG, 2, 0), CTX(R_028238_CB_TARGET_MASK), 0, 0xf,
        PKT3(PKT3_SET_CONTEXT_REG, 2, 0), CTX(R_028710_SPI_SHADER_Z_FORMAT), 1, 4,
        PKT3(PKT3_SET_CONTEXT_REG, 3, 0), CTX(R_028804_DB_EQAA), 2, 3, 5,
        PKT3(PKT3_SET_CONTEXT_REG, 1, 0), CTX(R_028A44_VGT_GS_ONCHIP_CNTL), 6,
        PKT3(PKT3_SET_UCONFIG_REG, 2, 0), GE - 1, 0xdeadcafe, 7,
        PKT3(PKT3_DRAW_INDEX_2, 4, 0), 120, 0xdeadcafe, 0xbaadf00d, 6, S_0287F0_NOT_EOP(1),
        PKT3(PKT3_DRAW_INDEX_2, 4, 0), 120, 0xdeadcafe, 0xbaadf00d, 12, 0,
        PKT3(PKT3_SET_CONTEXT_REG, 1, 0), CTX(R_02880C_DB_SHADER_CONTROL), 0x34,
        0, [35 + RADV_PS5_BARRIER_DW - 1] = 0,
    };
    const unsigned start = WORDS(payload) - RADV_PS5_BARRIER_DW;
    struct radv_ps5_cs stream = { .base = {payload, WORDS(payload)} };
    radv_ps5_barrier_record(&stream.barriers, payload, start, (uintptr_t)gpu, 20, 0);
    struct ac_cmdbuf *list[] = { &stream.base };
    struct radv_winsys_submit_info submit = { NULL, list, NULL, 0, 1, 0 };
    struct radv_ps5_layout layout;
    assert(radv_ps5_plan(&submit, 0, &layout));
    queue.barrier = gpu;
    struct radv_ps5_trace_slot *slot = radv_ps5_trace_plan(&queue, &submit, &layout, 11);
    assert(slot && slot->record.count == 5 && slot->record.points[2].kind == RADV_PS5_BEFORE);
    const struct radv_ps5_draw *d = &slot->record.releases[1];
    assert(d->regs.known == 0x1ff && d->regs.db == 5 && d->regs.ge == 7);
    assert(d->draws == 2 && d->elements == 12 && d->ordinal == 7);
    memset(payload, 0xab, sizeof(payload));
    slot->record.seq = 11;
    slot->busy = 0;
    values[11][0] = values[11][2] = radv_ps5_trace_token(11);
    radv_ps5_trace_report(&queue, 11); /* hole */
    values[11][1] = radv_ps5_trace_token(11);
    radv_ps5_trace_report(&queue, 11);
    queue.completed_seq = 11;
    radv_ps5_trace_report(&queue, 11); /* already retired */
    queue.barrier = NULL;
}

int main(void)
{
    report_draw();
    struct radv_ps5_record *r = &trace.slots[0].record;
    struct radv_ps5_walk w = { .record = r, .limit = RADV_PS5_TRACE_POINTS, .stride = 16, .barrier_va = 8 };
    const uint32_t set[] = { PKT3(PKT3_SET_UCONFIG_REG_INDEX, 1, 0), GE, 11,
                             PKT3(PKT3_DRAW_INDEX_AUTO, 1, 0), 42, 0 };
    const uint32_t cond[] = { PKT3(PKT3_COND_EXEC, 3, 0), 0, 0, 0, 3 };
    const uint32_t pred[] = { PKT3(PKT3_SET_CONTEXT_REG, 1, 1), CTX(R_028238_CB_TARGET_MASK), 0x1 };
    const uint32_t load[] = { PKT3(PKT3_LOAD_CONTEXT_REG_INDEX, 3, 0), 0, 0, 0, 0 };
    const uint32_t bad[] = { PKT3(PKT3_SET_CONTEXT_REG, 1, 0), UINT16_MAX, 0xf };
    assert(radv_ps5_trace_chunk(&w, set, WORDS(set)));
    assert(w.draw.regs.ge == 11 && w.draw.regs.known == 256 && w.draw.elements == 42);
    assert(radv_ps5_trace_chunk(&w, cond, WORDS(cond)));
    assert(radv_ps5_trace_chunk(&w, set, 3) && !w.guard && !w.draw.draws && !w.regs.known);
    assert(radv_ps5_trace_chunk(&w, set, WORDS(set)));
    assert(radv_ps5_trace_chunk(&w, pred, WORDS(pred)) && !w.regs.known && !w.draw.draws);
    assert(radv_ps5_trace_chunk(&w, set, WORDS(set)));
    assert(radv_ps5_trace_chunk(&w, load, WORDS(load)) && !w.regs.known && w.draw.regs.ge == 11);
    assert(radv_ps5_trace_chunk(&w, set, WORDS(set)));
    assert(radv_ps5_trace_chunk(&w, bad, WORDS(bad)) && !w.regs.known);
    assert(!radv_ps5_trace_chunk(&w, bad, 2));
    uint32_t packet[RADV_PS5_BARRIER_DW];
    struct radv_ps5_barriers chain = {0};
    radv_ps5_barrier_record(&chain, packet, 0, 8, 20, 0);
    r->count = RADV_PS5_TRACE_POINTS - 2;
    assert(radv_ps5_trace_chunk(&w, packet, WORDS(packet)));
    assert(r->releases[RADV_PS5_TRACE_POINTS / 2 - 1].elements == 42);
    assert(radv_ps5_trace_chunk(&w, packet, WORDS(packet)) && r->skipped == 1);
    assert(!w.draw.draws && r->count == RADV_PS5_TRACE_POINTS);
    return 0;
}
