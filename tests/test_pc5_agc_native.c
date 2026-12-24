// SPDX-License-Identifier: GPL-3.0-or-later
/* Real presenter + a deterministic host AGC/VideoOut device. The device holds
 * the DMA source, destination and DCB until explicitly retiring a submission. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pw_agc_ps5.c"
#include "pw_videoout_ps5.c"

enum { HANDLE=17, WORDS_WAIT=32, WORDS_FLIP=64 };
enum Fault {
    NONE, WAIT_SIZE, WAIT_ERROR, WAIT_SHORT, DMA_NULL, DMA_CURSOR, DMA_OVERFLOW, DMA_PADDED,
    FLIP_NULL, FLIP_EMPTY, FLIP_CURSOR, SUBMIT, SUSPEND, TIMEOUT, STUCK, CLOCK_ERROR, BACKWARD,
    BAD_FENCE, SLEEP_ERROR, VBLANK, UNREGISTER, DEFERRED, VIDEO_CLOSE, VIDEO_UNMAP, VIDEO_FREE,
    MAP_PARTIAL, MAP_INVALID, UNMAP_PARTIAL, UNMAP_ERROR, CMD_UNMAP, CMD_FREE, UNLOAD, ABORT_OPEN
};
static enum Fault fault;
static struct {
    unsigned loaded, allocated, reserved, mapped, opened, registered, video_phys, video_map;
    unsigned queried, waits, encoded, flips, submitted, accepted, suspended, clocks, slept, vblanks;
    unsigned wait_index, stage, busy, sleep_until;
    uint64_t argument;
    uintptr_t src, dst;
    uint32_t bytes;
    volatile uint64_t *fence;
    void *command, *video;
} hw;

static void complete(void)
{
    assert(hw.busy && *hw.fence==1);
    memcpy((void *)hw.dst,(void *)hw.src,hw.bytes);
    __atomic_store_n(hw.fence,0,__ATOMIC_RELEASE);
    hw.busy=0;
}

int sceSysmoduleLoadModuleInternal(unsigned int id,...)
{
    assert(id==AGC_MODULE && !hw.loaded);
    hw.loaded=1;
    return 0;
}
int sceSysmoduleUnloadModuleInternal(unsigned int id,...)
{
    assert(id==AGC_MODULE && hw.loaded && !hw.busy && !hw.allocated && !hw.reserved);
    if(fault==UNLOAD)return -1;
    hw.loaded=0;
    return 0;
}
int32_t sceAgcInit(void *s,uint32_t n)
{
    assert(hw.loaded && s && n==8);
    return 0;
}
int sceKernelReserveVirtualRange(void **ptr,size_t size,int flags,size_t alignment)
{
    assert(!hw.reserved && size==COMMAND_BYTES && flags==0 && alignment==COMMAND_ALIGNMENT);
    hw.command=aligned_alloc(alignment,size);
    assert(hw.command);
    memset(hw.command,0xa5,size);
    hw.reserved=1;
    *ptr=hw.command;
    return 0;
}
int sceKernelAllocateMainDirectMemory(size_t size,size_t align,int kind,int64_t *out)
{
    assert(!hw.allocated && size==COMMAND_BYTES && align==COMMAND_ALIGNMENT && kind==0x0c);
    *out=0x40000;
    hw.allocated=1;
    return 0;
}
int sceKernelBatchMap(void *entries,int n,int *done)
{
    BatchMapEntry *e=entries;
    assert(n==1 && hw.reserved && hw.allocated && !hw.busy);
    assert(e->address==hw.command && e->length==COMMAND_BYTES && e->protection==0xf2);
    if(e->operation==0) {
        assert(e->physical==0x40000 && e->memory_type==0x0c && !hw.mapped);
        if(fault==MAP_INVALID) {
            *done=0;
            return 0;
        }
        hw.mapped=1;
        *done=1;
        if(fault==MAP_PARTIAL)return -1;
    } else {
        assert(e->operation==1 && hw.mapped);
        if(fault==UNMAP_ERROR) {
            *done=0;
            return -1;
        }
        hw.mapped=0;
        *done=1;
        if(fault==UNMAP_PARTIAL)return -1;
    }
    return 0;
}
int sceKernelMunmap(void *ptr,size_t bytes)
{
    assert(!hw.busy);
    if(ptr==hw.command && bytes==COMMAND_BYTES) {
        assert(!hw.mapped && hw.reserved);
        if(fault==CMD_UNMAP)return -1;
        hw.command=NULL;
        hw.reserved=0;
    } else {
        assert(ptr==hw.video && bytes==MEMORY_BYTES && hw.video_map && !hw.registered && !hw.opened);
        if(fault==VIDEO_UNMAP)return -1;
        hw.video=NULL;
        hw.video_map=0;
    }
    free(ptr);
    return 0;
}
int sceKernelReleaseDirectMemory(int64_t pa,size_t size)
{
    assert(!hw.busy);
    if(pa==0x40000) {
        assert(size==COMMAND_BYTES && hw.allocated && !hw.mapped && !hw.reserved);
        if(fault==CMD_FREE)return -1;
        hw.allocated=0;
    } else {
        assert(pa==0x200000 && size==MEMORY_BYTES && hw.video_phys && !hw.video_map);
        if(fault==VIDEO_FREE)return -1;
        hw.video_phys=0;
    }
    return 0;
}
uint32_t sceAgcDriverGetWaitRenderingPacketSizeInDwords(void)
{
    ++hw.queried;
    return fault==WAIT_SIZE ? COMMAND_SLOT_DWORDS : WORDS_WAIT;
}
uint32_t sceAgcDriverWaitUntilSafeForRendering(uint32_t **out,uint32_t n,
                                              uint32_t flags,uint32_t handle,int32_t index)
{
    assert(!hw.busy && hw.mapped && *out==hw.command && n==WORDS_WAIT && flags==0);
    assert(handle==HANDLE && (index==0 || index==1));
    hw.wait_index=(unsigned)index;
    hw.stage=1;
    ++hw.waits;
    for(unsigned i=0;i<16;i++)(*out)[i]=0x10000+hw.waits;
    *out+=n-(fault==WAIT_SHORT);
    return fault==WAIT_ERROR;
}
uint32_t *sceAgcDcbDmaData(void *w,uint32_t engine,uint32_t ds,uint32_t p,uint64_t dst,
                          uint32_t ss,uint32_t q,uint64_t src,uint32_t size,
                          uint32_t raw,uint32_t dw,uint32_t sync)
{
    AgcWriter *writer=w;
    uint32_t *packet=writer->up;
    assert(hw.stage==1 && !engine && ds==3 && ss==3 && !p && !q && !raw && !dw && sync==1);
    assert(packet==(uint32_t *)hw.command+WORDS_WAIT && writer->top-packet>=8);
    hw.encoded++;
    const uint32_t words[]={0xc0055000,0xe0300000,(uint32_t)src,(uint32_t)(src>>32),
                            (uint32_t)dst,(uint32_t)(dst>>32),size};
    memcpy(packet,words,sizeof(words));
    writer->up+=7+(fault==DMA_PADDED);
    if(fault==DMA_CURSOR)writer->down--;
    if(fault==DMA_OVERFLOW)writer->up=writer->top+1;
    return fault==DMA_NULL ? NULL : packet;
}
uint32_t *sceAgcDcbSetFlip(void *w,uint32_t handle,int32_t index,uint32_t mode,int64_t arg)
{
    AgcWriter *writer=w;
    uint32_t *packet=writer->up;
    assert(hw.stage==1 && handle==HANDLE && (unsigned)index==hw.wait_index && mode==1);
    assert(writer->top-packet>=WORDS_FLIP);
    hw.argument=(uint64_t)arg;
    hw.stage=2;
    hw.flips++;
    for(unsigned i=0;i<19;i++)packet[i]=0x20000+hw.flips;
    if(fault!=FLIP_EMPTY)writer->up+=WORDS_FLIP;
    if(fault==FLIP_CURSOR)writer->up=(uint32_t *)((uintptr_t)writer->up-1);
    return fault==FLIP_NULL ? NULL : packet;
}
int32_t sceAgcDriverSubmitDcb(void *raw)
{
    const AgcSubmit *s=raw;
    const uint32_t *cmd=s->words,*dma=cmd+WORDS_WAIT;
    const uint32_t *flip=dma+7+(fault==DMA_PADDED),*release=flip+WORDS_FLIP;
    assert(!hw.busy && hw.mapped && hw.stage==2 && cmd==hw.command && !s->flag);
    assert(cmd+s->count==release+8);
    for(unsigned i=0;i<WORDS_WAIT;i++)assert(cmd[i]==(i<16 ? 0x10000+hw.waits : 0));
    for(unsigned i=0;i<WORDS_FLIP;i++)assert(flip[i]==(i<19 ? 0x20000+hw.flips : 0));
    assert(dma[0]==0xc0055000 && dma[1]==0xe0300000);
    assert(release[0]==0xc0064900 && release[1]==0x06000528 && release[2]==0x42010000);
    assert(!release[5] && !release[6] && !release[7]);
    hw.src=dma[2]|((uint64_t)dma[3]<<32);
    hw.dst=dma[4]|((uint64_t)dma[5]<<32);
    hw.bytes=dma[6];
    hw.fence=(volatile uint64_t *)(uintptr_t)(release[3]|((uint64_t)release[4]<<32));
    assert((uintptr_t)hw.fence==(uintptr_t)hw.command+FENCE_OFFSET && *hw.fence==1);
    if(hw.video) {
        assert(hw.registered && hw.src==(uintptr_t)hw.video+2*FRAME_BYTES);
        assert(hw.dst==(uintptr_t)hw.video+hw.wait_index*FRAME_BYTES && hw.bytes==SCANOUT_BYTES);
    }
    hw.submitted++;
    if(fault==SUBMIT)return -1;
    hw.accepted++;
    hw.stage=3;
    hw.busy=1;
    return 0;
}
int32_t sceAgcSuspendPoint(void)
{
    assert(hw.busy && hw.stage==3 && hw.accepted==hw.suspended+1);
    hw.suspended++;
    hw.stage=0;
    if(fault==BAD_FENCE)*hw.fence=2;
    if((fault==NONE || fault==DMA_PADDED || fault==VBLANK) && !hw.sleep_until)complete();
    if(fault==SUSPEND)hw.sleep_until=hw.slept+2;
    return fault==SUSPEND ? -1 : 0;
}
int sceKernelClockGettime(clockid_t clock_id,struct timespec *t)
{
    assert(hw.busy && clock_id==CLOCK_MONOTONIC);
    ++hw.clocks;
    t->tv_sec=10;
    t->tv_nsec=0;
    if(fault==TIMEOUT)t->tv_sec+=hw.clocks;
    if(fault==BACKWARD)t->tv_sec-=hw.clocks;
    return fault==CLOCK_ERROR ? -1 : 0;
}
int sceKernelUsleep(uint32_t us)
{
    assert(hw.busy && us>0 && us<=512);
    if(++hw.slept==hw.sleep_until) {
        hw.sleep_until=0;
        complete();
    }
    return fault==SLEEP_ERROR ? -1 : 0;
}
size_t sceKernelGetDirectMemorySize(void){return 12ull<<30;}
int sceKernelAllocateDirectMemory(int64_t a,int64_t b,size_t n,size_t align,int type,int64_t *out)
{
    assert(!a && b==(12ll<<30) && n==MEMORY_BYTES && align==0x200000 && type==3 && !hw.video_phys);
    *out=0x200000;
    hw.video_phys=1;
    return 0;
}
int sceKernelMapDirectMemory(void **p,size_t n,int prot,int flags,int64_t pa,size_t align)
{
    assert(hw.video_phys && !hw.video_map && n==MEMORY_BYTES && prot==0x33);
    assert(!flags && pa==0x200000 && align==0x200000);
    hw.video=aligned_alloc(align,n);
    assert(hw.video);
    hw.video_map=1;
    *p=hw.video;
    return 0;
}
int sceVideoOutOpen(int32_t user,int32_t type,int32_t index,const void *param)
{
    assert(!hw.opened && user==0xff && !type && !index && !param);
    hw.opened=1;
    return HANDLE;
}
int sceVideoOutClose(int32_t handle)
{
    assert(handle==HANDLE && hw.opened && !hw.busy);
    if(fault==VIDEO_CLOSE || fault==ABORT_OPEN)return -1;
    hw.opened=0;
    hw.registered=0;
    return 0;
}
int sceVideoOutUnregisterBuffers(int32_t handle,int32_t group)
{
    assert(hw.registered && !hw.busy && handle==HANDLE && !group);
    if(fault==UNREGISTER)return -1;
    if(fault==DEFERRED)return (int32_t)0x80290009u;
    hw.registered=0;
    return 0;
}
int sceVideoOutSetFlipRate(int32_t handle,int32_t rate)
{
    assert(handle==HANDLE && !rate);
    return 0;
}
void sceVideoOutSetBufferAttribute2(void *attr,uint64_t format,uint32_t mode,uint32_t width,
                                    uint32_t height,uint64_t a,uint32_t b,uint64_t c)
{
    assert(attr && format==PW_VIDEOOUT_PS5_PIXEL_FORMAT && !mode && width==1920 && height==1080);
    assert(!a && !b && !c);
}
int sceVideoOutRegisterBuffers2(int32_t handle,int32_t a,int32_t b,void *ptr,int32_t count,
                                void *attr,int32_t c,void *d)
{
    VideoBuffer *buffer=ptr;
    assert(handle==HANDLE && !a && !b && count==2 && attr && !c && !d);
    assert(buffer[0].data==hw.video && buffer[1].data==(uint8_t *)hw.video+0x1000000);
    assert(!buffer[0].metadata && !buffer[1].metadata && hw.video_map);
    if(fault==ABORT_OPEN)return -1;
    hw.registered=1;
    return 0;
}
int sceVideoOutWaitVblank(int32_t handle)
{
    assert(!hw.busy && hw.registered && handle==HANDLE);
    if(fault==VBLANK)return -1;
    ++hw.vblanks;
    return 0;
}
int sceVideoOutIsOutputSupported(int32_t handle,uint32_t mode,const void *p,const void *q,const void *r)
{
    assert(handle==HANDLE && mode==15 && !p && !q && !r);
    return 1;
}
int sceSystemServiceHideSplashScreen(void){return 0;}

static void reset(void)
{
    assert(!hw.busy && !hw.loaded && !hw.reserved && !hw.allocated && !hw.mapped);
    assert(!hw.video_phys && !hw.video_map && !hw.registered && !hw.opened);
    memset(&hw,0,sizeof(hw));
    fault=NONE;
}
static void test_commands(void)
{
    PwAgcPs5 agc;
    _Alignas(64) uint8_t src[768],dst[768];
    memset(src,0xaa,sizeof(src));
    memset(dst,0,sizeof(dst));
    assert(pw_agc_ps5_open(&agc)==PW_OK);
    assert(pw_agc_ps5_copy_flip(&agc,HANDLE,0,src,src+1,64,1)==PW_ERR_PRECONDITION);
    assert(pw_agc_ps5_copy_flip(&agc,HANDLE,0,src,agc.command,64,1)==PW_ERR_PRECONDITION);
    assert(pw_agc_ps5_copy_flip(&agc,HANDLE,0,agc.command,dst,64,1)==PW_ERR_PRECONDITION);
    assert(pw_agc_ps5_copy_flip(&agc,HANDLE,0,(void *)(UINTPTR_MAX-8),dst,64,1)==PW_ERR_PRECONDITION);
    assert(pw_agc_ps5_copy_flip(&agc,HANDLE,0,src,dst,0x04000000u,1)==PW_ERR_PRECONDITION);
    assert(pw_agc_ps5_copy_flip(&agc,HANDLE,2,src,dst,64,1)==PW_ERR_PRECONDITION);
    assert(!hw.queried);
    for(unsigned i=0;i<6;i++) {
        if(i==4)agc.clflushopt=0;
        assert(pw_agc_ps5_copy_flip(&agc,HANDLE,i%2,src+63,dst+(i%2)*320,260,100+i)==PW_OK);
        assert(hw.argument==100+i && hw.wait_index==i%2);
        assert(!memcmp(src+63,dst+(i%2)*320,260) && !dst[(i%2)*320+260]);
        assert(!agc.pending && agc.submits==i+1);
    }
    assert(hw.queried==1 && hw.waits==6 && hw.flips==6 && hw.encoded==2);
    assert(hw.accepted==6 && hw.suspended==6 && !hw.clocks && !hw.slept);
    assert(pw_agc_ps5_copy_flip(&agc,HANDLE,0,src+64,dst,260,1)==PW_OK);
    assert(pw_agc_ps5_copy_flip(&agc,HANDLE,0,src+64,dst+1,260,1)==PW_OK);
    assert(pw_agc_ps5_copy_flip(&agc,HANDLE,0,src+64,dst+1,261,1)==PW_OK);
    assert(hw.encoded==5);
    fault=DMA_PADDED;
    for(int i=0;i<2;i++)assert(pw_agc_ps5_copy_flip(&agc,HANDLE,0,src,dst,261,1)==PW_OK);
    assert(hw.encoded==7);
    fault=NONE;
    hw.sleep_until=4;
    assert(pw_agc_ps5_copy_flip(&agc,HANDLE,0,src,dst,261,1)==PW_OK);
    assert(hw.slept==4 && hw.clocks==4);
    assert(pw_agc_ps5_close(&agc)==PW_OK);
    reset();
}
static void test_failures(void)
{
    _Alignas(64) uint8_t src[64]={1},dst[64]={0};
    const enum Fault errors[]={WAIT_SIZE,WAIT_ERROR,WAIT_SHORT,DMA_NULL,DMA_CURSOR,DMA_OVERFLOW,
                               FLIP_NULL,FLIP_EMPTY,FLIP_CURSOR,SUBMIT,SUSPEND,TIMEOUT,STUCK,
                               CLOCK_ERROR,BACKWARD,BAD_FENCE,SLEEP_ERROR};
    for(unsigned i=0;i<sizeof(errors)/sizeof(errors[0]);i++) {
        PwAgcPs5 agc;
        assert(pw_agc_ps5_open(&agc)==PW_OK);
        fault=errors[i];
        const int expected=(fault==TIMEOUT || fault==STUCK) ? PW_ERR_LIMIT : PW_ERR_STATE;
        assert(pw_agc_ps5_copy_flip(&agc,HANDLE,1,src,dst,64,1)==expected);
        if(fault==SUSPEND)assert(hw.slept==2 && !hw.busy && !agc.pending);
        if(fault==STUCK)assert(hw.slept==4096);
        if(fault==TIMEOUT)assert(hw.slept==2);
        if(fault==BACKWARD)assert(hw.slept==1);
        assert(hw.accepted==hw.suspended && hw.accepted==(fault>=SUSPEND));
        assert(agc.submits==hw.accepted && agc.pending==hw.busy);
        if(hw.busy) {
            unsigned waits=hw.waits;
            assert(pw_agc_ps5_copy_flip(&agc,HANDLE,0,src,dst,64,2)!=PW_OK);
            assert(hw.waits==waits && hw.busy && hw.mapped);
            if(fault==BAD_FENCE)*hw.fence=1;
            complete();
        }
        fault=NONE;
        assert(pw_agc_ps5_copy_flip(&agc,HANDLE,0,src,dst,64,3)==PW_OK);
        assert(pw_agc_ps5_close(&agc)==PW_OK);
        reset();
    }
}
static void test_surface(void)
{
    PwVideoOutPs5 v;
    assert(pw_videoout_ps5_open(&v)==PW_OK);
    assert(v.bytes==48u<<20 && v.frame_bytes==16u<<20 && SCANOUT_BYTES==9u<<20);
    assert(SCANOUT_BYTES==2048*1152*4 && pw_videoout_ps5_high_rate(&v)==1);
    uint8_t *seen=calloc(SCANOUT_BYTES/4,1);
    uint32_t *pixels=malloc(WIDTH*HEIGHT*4);
    assert(seen && pixels);
    for(unsigned y=0;y<HEIGHT;y++)for(unsigned x=0;x<WIDTH;x++) {
        size_t idx=pw_videoout_tile_pixel(x,y);
        assert(idx==pw_videoout_tiles_index(&tiles,x,y));
        assert(idx<(y/128)*128*WIDTH+(x/512+1)*512*128);
        assert(idx<SCANOUT_BYTES/4 && !seen[idx]);
        seen[idx]=1;
        pixels[y*WIDTH+x]=y*WIDTH+x;
    }
    free(seen);
    PwPresentView view={(uint8_t *)pixels,WIDTH,HEIGHT,WIDTH*4,WIDTH*HEIGHT*4};
    PwPresentFrame frame;
    assert(pw_present_frame_from_view(&view,&frame)==PW_OK);
    memset(v.memory,0x55,MEMORY_BYTES);
    memset(draw_frame(&v),0x33,FRAME_BYTES);
    view.bytes--;
    assert(pw_videoout_ps5_present(&v,&view)==PW_ERR_TRUNCATED);
    view.bytes++;
    for(unsigned i=0;i<3;i++) {
        pixels[0]=0x900+i;
        int result=i%2 ? pw_videoout_ps5_present_scaled(&v,&frame,PW_PRESENT_SCALE_FIT,0) :
                         pw_videoout_ps5_present(&v,&view);
        assert(result==PW_OK && v.index==(i+1)%2 && v.flips==i+1 && hw.vblanks==v.flips);
        const uint32_t *out=(uint32_t *)hw.dst;
        for(unsigned y=0;y<HEIGHT;y++)for(unsigned x=0;x<WIDTH;x++)
            assert(out[pw_videoout_tile_pixel(x,y)]==pw_videoout_rgbx(pixels[y*WIDTH+x]));
        assert(!memcmp(out,draw_frame(&v),SCANOUT_BYTES));
        assert(out[SCANOUT_BYTES/4]==0x55555555 && out[FRAME_BYTES/4-1]==0x55555555);
    }
    assert(hw.encoded==2 && hw.queried==1);
    fault=TIMEOUT;
    assert(pw_videoout_ps5_present_scaled(&v,&frame,PW_PRESENT_SCALE_FIT,0)==PW_ERR_LIMIT);
    uint32_t frozen=draw_frame(&v)[0];
    pixels[0]=0x123456;
    assert(pw_videoout_ps5_present_scaled(&v,&frame,PW_PRESENT_SCALE_FIT,0)==PW_ERR_LIMIT);
    assert(pw_videoout_ps5_present(&v,&view)==PW_ERR_LIMIT);
    assert(draw_frame(&v)[0]==frozen && hw.waits==4 && hw.vblanks==3);
    assert(pw_videoout_ps5_close(&v)==PW_ERR_LIMIT);
    assert(hw.busy && hw.registered && hw.mapped && hw.video_map && hw.loaded && v.opened);
    complete();
    fault=NONE;
    assert(pw_videoout_ps5_present(&v,&view)==PW_OK);
    assert(hw.vblanks==5 && v.index==1 && hw.argument==5);
    fault=VBLANK;
    assert(pw_videoout_ps5_present(&v,&view)==PW_ERR_STATE);
    assert(hw.vblanks==5 && hw.accepted==6 && v.index==1);
    fault=SUSPEND;
    assert(pw_videoout_ps5_present(&v,&view)==PW_ERR_STATE);
    assert(hw.vblanks==7 && hw.accepted==7 && v.index==1 && !hw.busy);
    fault=DEFERRED;
    assert(pw_videoout_ps5_close(&v)==PW_OK && (uint32_t)v.unregister_rc==0x80290009);
    free(pixels);
    reset();
}
static void test_lifetime(void)
{
    const enum Fault errors[]={UNREGISTER,VIDEO_CLOSE,VIDEO_UNMAP,VIDEO_FREE,UNMAP_PARTIAL,
                               UNMAP_ERROR,CMD_UNMAP,CMD_FREE,UNLOAD};
    for(unsigned i=0;i<sizeof(errors)/sizeof(errors[0]);i++) {
        PwVideoOutPs5 v;
        assert(pw_videoout_ps5_open(&v)==PW_OK);
        fault=errors[i];
        assert(pw_videoout_ps5_close(&v)==PW_ERR_STATE);
        assert(!v.opened && hw.loaded);
        if(fault==VIDEO_UNMAP)assert(hw.video_phys && hw.video_map && v.memory);
        if(fault==UNMAP_ERROR)assert(hw.mapped && hw.allocated && v.agc.command);
        if(fault==CMD_FREE)assert(hw.allocated && !hw.reserved && v.agc.physical==0x40000);
        fault=NONE;
        assert(pw_videoout_ps5_close(&v)==PW_OK);
        assert(pw_videoout_ps5_close(&v)==PW_OK);
        reset();
    }
    PwAgcPs5 agc;
    fault=MAP_PARTIAL;
    assert(pw_agc_ps5_open(&agc)==PW_ERR_VM);
    reset();
    fault=MAP_INVALID;
    assert(pw_agc_ps5_open(&agc)==PW_ERR_VM);
    reset();
}

/* Run the actual Wine release callback through the sink. Its simulated
 * one-millisecond sleep yields to the real title-loop handoff code.
 * No real-time scheduling, lock-order, or device timing assumptions. */
#include "pw_wine_sink.c"

static int video_status;
static unsigned owner_closes, release_sleeps, recover_on_close, stall_owner;
static int owner_close(PwVideoOutPs5 *v);
static void title_sleep(const struct timespec *time);
#define pw_videoout_ps5_close owner_close
#include "release.inc"
#undef pw_videoout_ps5_close

static int owner_close(PwVideoOutPs5 *v)
{
    assert(v==&video && !display_closed && !stats.display_released);
    if(++owner_closes==recover_on_close) {
        if(hw.busy)complete();
        fault=NONE;
    }
    return pw_videoout_ps5_close(v);
}

static void owner_step(void)
{
#define pw_videoout_ps5_close owner_close
#define PS5LOG_LOG(...) ((void)0)
#include "owner.inc"
#undef PS5LOG_LOG
#undef pw_videoout_ps5_close
}

static void title_sleep(const struct timespec *time)
{
    assert(time==&title_release && time->tv_nsec==1000000 && !time->tv_sec);
    PwWineSinkStats state;
    pw_wine_sink_stats(&state); /* release must not hold the main input lock */
    assert(!state.display_released);
    ++release_sleeps;
    if(!stall_owner)owner_step();
}

static void begin_handoff(int open)
{
    reset();
    display_request=display_closed=0;
    owner_closes=release_sleeps=recover_on_close=stall_owner=0;
    stats.display_released=0;
    pw_wine_set_display_release(wine_release_display,NULL);
    assert(video.handle==-1);
    video_status=PW_ERR_STATE;
    if(open) {
        video_status=pw_videoout_ps5_open(&video);
        assert(video_status==PW_OK);
    }
    owner_step();
    assert(!owner_closes && !display_closed && display_request==0);
}

static void check_released(unsigned attempts)
{
    assert(!hw.busy && !hw.opened && !hw.allocated && !hw.registered && !hw.loaded);
    assert(display_closed && stats.display_released && video_status!=PW_OK);
    unsigned sleeps=release_sleeps;
    owner_step();
    assert(pw_wine_release_display()==0 && owner_closes==attempts && release_sleeps==sleeps);
    reset();
}

static void test_handoff(void)
{
    begin_handoff(0);
    assert(pw_wine_release_display()==0);
    check_released(0);
    /* Register failed and even the open error path could not close the
     * handle. A failed video_status does not prove absence of an owner. */
    begin_handoff(0);
    fault=ABORT_OPEN;
    video_status=pw_videoout_ps5_open(&video);
    assert(video_status!=PW_OK && hw.opened && hw.video_map && !video.opened);
    assert(pw_wine_release_display()==-1 && owner_closes==2);
    assert(display_request==-1 && !display_closed && !stats.display_released);
    fault=NONE;
    assert(pw_wine_release_display()==0);
    check_released(3);
    begin_handoff(1);
    stall_owner=1;
    assert(pw_wine_release_display()==-1 && release_sleeps==5000);
    assert(!display_closed && !stats.display_released && hw.opened && !owner_closes);
    stall_owner=0;
    assert(pw_wine_release_display()==0);
    check_released(1);

    const enum Fault errors[]={TIMEOUT,UNREGISTER,VIDEO_CLOSE,VIDEO_UNMAP,VIDEO_FREE,
                               UNMAP_ERROR,UNMAP_PARTIAL,CMD_UNMAP,CMD_FREE,UNLOAD};
    for(unsigned i=0;i<sizeof(errors)/sizeof(errors[0]);i++) {
        for(unsigned recover=0;recover<=1;recover++) {
            begin_handoff(1);
            fault=errors[i];
            if(fault==TIMEOUT) {
                uint32_t pixel=0xaabbcc;
                PwPresentFrame frame={(const uint8_t *)&pixel,1,1,4,PW_PRESENT_BGRX8};
                assert(pw_videoout_ps5_present_scaled(&video,&frame,PW_PRESENT_SCALE_FIT,0)==PW_ERR_LIMIT);
                assert(hw.busy && video.agc.pending);
            }
            if(recover)recover_on_close=2;
            int status=pw_wine_release_display();
            assert(owner_closes==2 && release_sleeps==1);
            if(recover || errors[i]==UNMAP_PARTIAL) {
                assert(!status);
                check_released(2);
                continue;
            }
            assert(status==-1 && !display_closed && display_request==-1 && !stats.display_released);
            if(fault==TIMEOUT)assert(hw.busy && hw.opened && hw.video_map && hw.mapped);
            owner_step();
            assert(owner_closes==2 && !display_closed && !stats.display_released);
            if(hw.busy)complete();
            fault=NONE;
            assert(pw_wine_release_display()==0);
            check_released(3);
        }
    }
}

int main(void)
{
    test_commands();
    test_failures();
    test_surface();
    test_lifetime();
    test_handoff();
    puts("PC5 native AGC: DCB, bounded retirement, teardown, Wine display handoff and 2073600 tiled pixels passed");
    return 0;
}
