/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <ps5platform/agc.h>

#define ARRAY_SIZE(x) (sizeof(x)/sizeof((x)[0]))
static struct util_cpu_caps_t { unsigned cacheline,has_clflushopt; } caps;
static uintptr_t cursor;
static size_t seen, fences, generic, queries;
static const struct util_cpu_caps_t *util_get_cpu_caps(void) { ++queries; return &caps; }
static void radv_ps5_cpu_flush(const void *p,size_t bytes)
{
    assert(p && bytes && !seen && !fences);
    ++generic;
}
static void writeback(uintptr_t line)
{
    assert(line==cursor && fences==1 && !generic);
    cursor+=64;
    ++seen;
}
static unsigned mode,lookups,tf_count,hs_count,enumerations;
static int32_t get_tf(uintptr_t *address,uint32_t *size)
{
    ++tf_count;
    *address=0x12340000;
    *size=0x10000;
    return mode==5 ? -3 : 0;
}
static int32_t get_hs(uint16_t *granularity,uint16_t *buffering)
{
    ++hs_count;
    *granularity=3;
    *buffering=511;
    return mode==5 ? -4 : 0;
}
#include "output.inc"

int sceKernelGetModuleList(int32_t *modules,size_t n,size_t *count)
{
    assert(n>=4);
    ++enumerations;
    *count=mode==1 ? n+1 : 4;
    for (unsigned i=0;i<4;++i) modules[i]=i+1;
    return mode==0 ? -1 : 0;
}
int sceKernelGetModuleInfo(int32_t module,void *info)
{
    uint64_t *bytes=info;
    assert(*bytes==0x160);
    *bytes=module==1 ? 7 : 0;
    const char *name=module==2 ? "libSceAgcDriverExtra" : "libSceAgcDriver.sprx";
    memcpy((uint8_t*)info+8,name,strlen(name)+1);
    return module==3 ? -1 : 0;
}
int sceKernelDlsym(int32_t module,const char *symbol,void **p)
{
    assert(module==4 && p && !*p);
    ++lookups;
    if (!strcmp(symbol,"sceAgcDriverGetTFRing")) *p=get_tf;
    else { assert(!strcmp(symbol,"sceAgcDriverGetHsOffchipParam")); *p=get_hs; }
    return mode==2 || (mode==3 && *p==(void*)get_hs) ? -1 : 0;
}
int main(void)
{
    unsigned trials=0;
    for (unsigned backend=0;backend<3;++backend) {
        caps.cacheline=backend==2 ? 128 : 64;
        caps.has_clflushopt=backend==1;
        for (unsigned shift=0;shift<64;++shift) {
            for (unsigned n=0;n<=1025;++n) {
                const uintptr_t p=0x10000+shift;
                cursor=0x10000;
                seen=fences=generic=queries=0;
                radv_ps5_agc_publish((const void*)p,n);
                assert(queries==(n && shift+n>64));
                if (!n) assert(!seen && !generic && !fences);
                else if (backend==2 || shift+n<=64) assert(generic==1 && !seen);
                else assert(!generic && fences==2 && seen==(shift+n+63)/64);
                ++trials;
            }
        }
    }
    for (mode=0;mode<5;++mode) {
        lookups=0;
        struct radv_ps5_agc_getters g=radv_ps5_agc_getters();
        assert(lookups==(mode>=2 ? 2u : 0u));
        assert((g.tf!=NULL)==(mode>=3) && (g.hs!=NULL)==(mode>=4));
    }
    mode=4;
    enumerations=lookups=0;
    radv_ps5_agc_verify(true,0x12340000,0x10000,0,0);
    radv_ps5_agc_verify(false,0,0,7,1023);
    ++mode;
    radv_ps5_agc_verify(true,0x12340000,0x10000,0,0);
    radv_ps5_agc_verify(false,0,0,3,511);
    assert(tf_count==2 && hs_count==2 && enumerations==1 && lookups==2);
    printf("AGC: %u line ranges, one capability lookup, optional getters and return codes passed\n",trials);
    return 0;
}
