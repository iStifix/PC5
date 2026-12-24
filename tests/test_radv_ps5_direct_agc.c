/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Reuse the command model and the generic production planner verbatim. */
#define main generic_submit_tests
#include "test_radv_ps5_submit.c"
#undef main

static void compare_flat(bool prefix, bool suffix, unsigned stamps, unsigned flags)
{
    struct radv_ps5_cs cs[3]={0};
    struct ac_cmdbuf *objects[]={&cs[0].base,&cs[1].base,&cs[2].base};
    struct radv_winsys_submit_info submit={objects,objects+1,objects+2,prefix,1,suffix};
    uint32_t recording[3][96];
    for (unsigned i=0;i<3;++i) {
        for (unsigned j=0;j<96;++j) recording[i][j]=i*0x100000+j;
        cs[i].base.buf=recording[i];
        cs[i].base.cdw=flags&(1u<<i) ? 0 : draw(95)+1;
        if ((flags&(8u<<i)) && cs[i].base.cdw>=RADV_PS5_BARRIER_DW) {
            assert(!cs[i].barriers.first && !cs[i].barriers.last);
            radv_ps5_barrier_record(&cs[i].barriers,recording[i],0,0x2000,20,0);
            if (cs[i].base.cdw>=2*RADV_PS5_BARRIER_DW)
                radv_ps5_barrier_record(&cs[i].barriers,recording[i],cs[i].base.cdw-RADV_PS5_BARRIER_DW,0x2000,20,0);
        }
    }
    uint32_t saved[3][96], reference[320], actual[320];
    memcpy(saved,recording,sizeof(recording));
    memset(reference,0xaf,sizeof(reference));
    memset(actual,0xaf,sizeof(actual));
    struct radv_ps5_agc_flat flat;
    struct radv_ps5_layout old={0}, fast={0};
    assert(radv_ps5_plan(&submit,stamps,&old));
    assert(radv_ps5_agc_flat_plan(&submit,stamps,&flat,&fast));
    assert(old.words==fast.words && old.peak==fast.peak && old.preamble==fast.preamble);
    assert(old.room==fast.room && old.claim==fast.claim && old.parts==fast.parts && fast.parts==1);
    uint32_t a=UINT32_MAX-1,b=a;
    uint32_t *p=radv_ps5_assemble(&submit,&old,reference,reference+3,NULL,&a);
    uint32_t *q=radv_ps5_agc_flat_write(actual+3,&flat,&b);
    assert(p-reference==q-actual && a==b && !memcmp(reference,actual,sizeof(actual)));
    assert(!memcmp(saved,recording,sizeof(recording)));
}

int main(void)
{
    unsigned cases=0;
    for (unsigned n=0;n<16384;++n) {
        compare_flat(n&1,n&2,n&4 ? 14 : 0,(n>>3)&63);
        ++cases;
    }
    struct radv_ps5_cs cs[3]={0};
    struct ac_cmdbuf *o[]={&cs[0].base,&cs[1].base,&cs[2].base};
    struct radv_winsys_submit_info s={o,o+1,o+2,1,1,1};
    struct radv_ps5_layout layout;
    struct radv_ps5_agc_flat flat;
    for (unsigned i=0;i<3;++i) {
        cs[i].chunks.size=sizeof(struct radv_ps5_cs_chunk);
        assert(!radv_ps5_agc_flat_plan(&s,0,&flat,&layout));
        cs[i].chunks.size=0;
        cs[i].base.cdw=UINT32_MAX;
        assert(!radv_ps5_agc_flat_plan(&s,0,&flat,&layout));
        cs[i].base.cdw=0;
    }
    cs[1].base.cdw=RADV_PS5_SUBMIT_MAX_DW-RADV_PS5_COMPLETION_WORDS;
    assert(radv_ps5_agc_flat_plan(&s,0,&flat,&layout));
    assert(!radv_ps5_agc_flat_plan(&s,14,&flat,&layout));
    s.cs_count=0;
    assert(!radv_ps5_agc_flat_plan(&s,0,&flat,&layout));
    s.cs_count=2;
    assert(!radv_ps5_agc_flat_plan(&s,0,&flat,&layout));
    s.cs_count=1;
    s.initial_preamble_count=2;
    assert(!radv_ps5_agc_flat_plan(&s,0,&flat,&layout));
    s.initial_preamble_count=1;
    s.postamble_count=2;
    assert(!radv_ps5_agc_flat_plan(&s,0,&flat,&layout));
    printf("AGC flat streams: %u byte-exact comparisons, barrier rollover, split and size limits passed\n",cases);
    return 0;
}
