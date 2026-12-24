/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Compile with prism/fsr4i8_engine.c. No Vulkan loader or GPU needed. */
#include "pc5_fsr4.c"
#include <assert.h>
#include <stdio.h>

static void plan(unsigned preset)
{
    static const unsigned resolution[][2] = {
        {64,64},{83,67},{1366,768},{1920,1080},{2560,1440},{3840,2160}
    };
    static const unsigned ops[] = {0,1,1,2,3,3,2,3,3,4,3,4,1,5};
    static const unsigned y[] = {4,8,8,4,4,8};
    OptiFsr4i8Model m;
    const uint8_t *data = (const uint8_t *)packs[preset];
    assert(opti_fsr4i8_load_from_buffer(data, OPTI_FSR4I8_PACK_TOTAL_BYTES - 1,&m,NULL,0));
    assert(!opti_fsr4i8_load_from_buffer(data, OPTI_FSR4I8_PACK_TOTAL_BYTES,&m,NULL,0));
    assert(m.preset_id == preset && !m.is_synth && m.ssbo_bytes == 252960);
    OptiFsr4i8ArenaLayout a;
    assert(opti_fsr4i8_compute_arena(0,64,&a));
    assert(opti_fsr4i8_compute_arena(7680,4320,&a));
    for (unsigned r=0;r<COUNT(resolution);++r) {
        assert(!opti_fsr4i8_compute_arena(resolution[r][0],resolution[r][1],&a));
        assert(a.scratch_bytes == 40 * (uint64_t)a.w1 * a.h1);
        OptiFsr4i8DispatchItem items[PASSES];
        assert(opti_fsr4i8_build_plan(&m,&a,items) == PASSES);
        for (unsigned i=0;i<PASSES;++i) {
            OptiFsr4i8DispatchItem *it = &items[i];
            OptiFsr4i8Push *pc = &it->pc;
            int from_input = ops[i] == 4 || ops[i] == 5;
            assert(it->pass_idx == i && it->shader_id == ops[i] && it->gz == 1);
            assert(it->gx == ((from_input ? pc->in_w : pc->out_w)+7)/8);
            assert(it->gy == ((from_input ? pc->in_h : pc->out_h)+y[ops[i]]-1)/y[ops[i]]);
            assert((uint64_t)pc->src_w_off * 16 < a.scratch_bytes);
            assert((uint64_t)pc->dst_w_off * 16 < a.scratch_bytes);
            assert((uint64_t)pc->skip_w_off * 16 < a.scratch_bytes);
            for (unsigned k=0;k<4;k++) {
                assert((uint64_t)pc->w_off[k]*16 + m.passes[i].w_bytes[k]*(i ? 2u : 1u) <= m.ssbo_bytes);
                assert((uint64_t)pc->b_off[k]*16 + m.passes[i].b_count[k]*4u <= m.ssbo_bytes);
            }
        }
        assert(items[9].pc.skip_w_off == items[5].pc.dst_w_off);
        assert(items[11].pc.skip_w_off == items[2].pc.dst_w_off);
    }
    opti_fsr4i8_model_free(&m);
}

int main(void)
{
    for (unsigned i=0;i<PC5_FSR4_PRESETS;i++) plan(i);
    Pc5Fsr4 c = {.cfg={.width=1920,.height=1080,.preset=PC5_FSR4_AUTO}};
    Pc5Fsr4Frame f = {.render_width=1280,.render_height=720,.mv_scale_x=1280,.mv_scale_y=-720,
                       .jitter_x=.5f,.jitter_y=-.25f,.jittered_motion=1,.pre_exposure=2};
    assert(select_model(&c,&f)==PC5_FSR4_QUALITY);
    Constants reset = parameters(&c,&f,0);
    assert(reset.reset && reset.optimized && reset.pre==0.5f && !reset.cancel[0]);
    c.previous=reset;
    c.serial=1;
    f.jitter_x=-.5f;
    f.jitter_y=.25f;
    Constants next = parameters(&c,&f,0);
    assert(!next.reset && next.mv_scale[0]==1 && next.mv_scale[1]==-1);
    assert(next.cancel[0] == 1.f/1280 && next.cancel[1] == -.5f/720);
    assert(parameters(&c,&f,1).reset);
    f.display_motion=1;
    assert(parameters(&c,&f,0).mv_scale[0]==1280.f/1920);
    f.render_width=1920; assert(select_model(&c,&f)==PC5_FSR4_NATIVE);
    f.render_width=1130; assert(select_model(&c,&f)==PC5_FSR4_BALANCED);
    f.render_width=960; assert(select_model(&c,&f)==PC5_FSR4_PERFORMANCE);
    f.render_width=640; assert(select_model(&c,&f)==PC5_FSR4_ULTRA_PERFORMANCE);
    c.cfg.preset=PC5_FSR4_DRS; assert(select_model(&c,&f)==PC5_FSR4_DRS);
    puts("FSR4: six real AMD packs, six dimensions, all passes, bounds, motion scale, jitter, reset and DRS passed");
}
