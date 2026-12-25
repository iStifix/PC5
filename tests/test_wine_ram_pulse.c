/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise the real Wine pulse and its adapter policy. MAP and compression
 * are controlled endpoints. No guest VA is dereferenced in this model. */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

typedef uint64_t ULONG64;
typedef uintptr_t UINT_PTR;
typedef size_t SIZE_T;
typedef int BOOL;
enum { TRUE=1, VPROT_READ=1, VPROT_WRITE=2, VPROT_COMMITTED=4,
       PS5_HISTORY=32768, KEEP=16384, SAMPLE=128000000, MIB=1<<20 };
static UINT_PTR host_page_size=16384, page_size=4096;
static int ps5_walking, ps5_foreground, ps5_pulse_io, ps5_wait_count, ps5_exclude_end;
static int ps5_retry_owner, ps5_closing, force_exec_prot, use_kernel_writewatch, ps5_saved_pages;
static unsigned ps5_history[PS5_HISTORY], ps5_depth, ps5_head;
static ULONG64 ps5_scanned, ps5_out;
static struct { ULONG64 backoff; } ps5_cold;
static struct { unsigned active; } pc5_batch;
static struct { unsigned active, pending; } pc5_store;
static struct {
    uint64_t check, restored, last_in, last_out, until;
    unsigned pages, mode, groups, windows, inline_credit, stalled;
} pc5_ram;
static int fault_recycling;
static unsigned pc5_capacity(void) { return 280000; }

static uint64_t stamp=1000000000, step, pool_size=UINT64_C(12)<<30;
static SIZE_T largest=4*MIB;
static unsigned polls, windows, allocations, attempts, calls[1024], stop_after;
static int churn, access_mode, rejected, full;
static unsigned char states[PS5_HISTORY], bad_rw[PS5_HISTORY];
struct file_view { unsigned protect; int private; };
static struct file_view views[PS5_HISTORY];

static ULONG64 ps5_uma_now(void)
{
    uint64_t now=stamp;
    stamp+=step;
    return now;
}
static int ps5_churn_active(ULONG64 now) { assert(now<=stamp); return churn; }
static SIZE_T __wine_ps5_pool_available(SIZE_T threshold,SIZE_T *capacity,SIZE_T *extent)
{
    assert(threshold==16384 && !extent && !ps5_walking);
    ++polls;
    *capacity=pool_size;
    return largest;
}
static unsigned char *host_prot_entry(UINT_PTR id,int create)
{
    assert(ps5_walking && !create && id<PS5_HISTORY);
    return id ? &states[id] : NULL;
}
static int ps5_first_touch_rw(const char *page) { return !bad_rw[(uintptr_t)page>>14]; }
static struct file_view *find_view(char *page,SIZE_T bytes)
{
    assert(bytes==host_page_size);
    unsigned i=(uintptr_t)page>>14;
    return views[i].protect ? &views[i] : NULL;
}
static int is_view_valloc(const struct file_view *view) { return view->private; }
static void pc5_ram_service(uint64_t now,int mode)
{
    assert(!ps5_walking && now<=stamp && mode>=0 && mode<=2);
    ++windows;
    access_mode=mode;
    if (mode==2 && !pc5_ram.groups && !fault_recycling && !pc5_batch.active && !pc5_store.pending) {
        ++allocations;
        pc5_ram.groups=1;
    }
    errno=EAGAIN;
}
#include "ram.inc"

int __wine_ps5_ram_compress(void *addr)
{
    unsigned i=(uintptr_t)addr>>14;
    assert(ps5_walking && i && i<PS5_HISTORY && states[i]==PS5_ZERO_READY && !bad_rw[i]);
    assert(views[i].private && views[i].protect==7 && attempts<1024 && !ps5_closing);
    calls[attempts++]=i;
    if (stop_after && attempts==stop_after) ps5_closing=1;
    if (full==(int)i) return -1;
    if (rejected<0 || rejected==(int)i) return 0;
    ++pc5_ram.pages;
    return 1;
}
static void populate(unsigned extra)
{
    ps5_head=PS5_HISTORY-4;
    ps5_depth=0;
    for (unsigned i=1;i<=KEEP+extra;i++) {
        states[i]=PS5_ZERO_READY;
        views[i]=(struct file_view){7,1};
        ps5_queue_page((void *)((uintptr_t)i<<14));
    }
}
static void pulse(void)
{
    int saved=errno=ENOSPC;
    ps5_ram_pulse(stamp);
    assert(!ps5_walking && errno==saved);
}
static unsigned tail(unsigned offset)
{
    return ps5_history[(ps5_head+ps5_depth-1-offset)&(PS5_HISTORY-1)];
}
static void queue(void)
{
    populate(10);
    states[1]=PS5_ZERO_HOT;
    states[2]=PS5_ZERO_PINNED;
    states[3]=PS5_ZERO_SAVED;
    bad_rw[4]=1;
    views[5].protect=0;
    views[6].private=0;
    views[7].protect|=8;
    rejected=8;
    full=10;
    pulse();
    assert(attempts==3 && calls[0]==8 && calls[1]==9 && calls[2]==10);
    assert(ps5_depth==KEEP+2 && tail(1)==8 && tail(0)==10);
    assert(states[8]==PS5_ZERO_READY && states[9]==PS5_ZERO_SAVED && states[10]==PS5_ZERO_READY);
    assert(ps5_saved_pages && ps5_out==1 && ps5_scanned==10*PC5_TELEMETRY);
    assert(states[1]==PS5_ZERO_HOT && states[2]==PS5_ZERO_PINNED);
    rejected=full=0;
    pulse();
    assert(ps5_depth==KEEP && ps5_out==3 && attempts==5 && calls[4]==12);
    pulse();
    assert(access_mode==0 && attempts==5 && ps5_depth==KEEP);
}
static void gates(void)
{
    populate(200);
    int *guards[]={&ps5_pulse_io,&ps5_wait_count,&ps5_exclude_end,&ps5_closing,&force_exec_prot,
                   &use_kernel_writewatch,&ps5_retry_owner,&ps5_foreground};
    for (unsigned i=0;i<sizeof(guards)/sizeof(*guards);++i) {
        *guards[i]=1;
        pulse();
        *guards[i]=0;
    }
    ps5_walking=1;
    ps5_ram_pulse(stamp);
    assert(ps5_walking);
    ps5_walking=0;
    page_size=16384;
    pulse();
    page_size=4096;
    host_page_size=4096;
    pulse();
    host_page_size=16384;
    ps5_ram_pulse(stamp+1);
    assert(!polls && !windows && !attempts);
    pc5_batch.active=1;
    pulse();
    pc5_batch.active=0;
    pc5_store.pending=1;
    pulse();
    pc5_store.pending=0;
    fault_recycling=1;
    pulse();
    fault_recycling=0;
    pc5_store.active=pc5_capacity()-1024;
    pulse();
    pc5_store.active=0;
    assert(!attempts && !ps5_saved_pages);
    stop_after=1;
    pulse();
    assert(ps5_closing && attempts==1 && ps5_out==1);
    pulse();
    assert(attempts==1 && !ps5_walking);
}
static void mode(void)
{
    populate(512);
    largest=pool_size/5;
    pulse();
    assert(!access_mode && !attempts && !pc5_ram.inline_credit);
    stamp+=SAMPLE;
    largest=2*MIB-16384;
    pulse();
    assert(access_mode==1 && !allocations && !attempts && !pc5_ram.inline_credit);
    stamp+=SAMPLE;
    largest=2*MIB;
    pulse();
    assert(access_mode==2 && allocations==1 && attempts==24 && pc5_ram.inline_credit==32);
    stamp+=SAMPLE;
    largest=0;
    pulse();
    assert(access_mode==1 && allocations==1 && attempts==48 && !pc5_ram.inline_credit);
    stamp+=SAMPLE;
    pool_size=0;
    pulse();
    assert(!access_mode && attempts==48 && polls==5);
    stamp+=250000000; /* independent resident-pool feedback interval */
    pool_size=UINT64_C(12)<<30;
    largest=4*MIB;
    pc5_ram.pages-=32;
    pc5_ram.restored=32;
    pulse();
    assert(access_mode==1 && attempts==50 && !pc5_ram.inline_credit);
    stamp+=1000000000;
    pulse();
    assert(access_mode==2 && attempts==74 && pc5_ram.inline_credit==32);
}
static void limits(void)
{
    populate(512);
    memset(states+1,PS5_ZERO_HOT,96);
    pulse();
    assert(!attempts && ps5_depth==KEEP+416 && ps5_scanned==96*PC5_TELEMETRY);
    ps5_ram_pulse(stamp-800001);
    assert(!attempts && windows==1);
    stamp+=SAMPLE;
    ps5_ram_pulse(stamp-800001);
    assert(attempts==2 && windows==2 && polls==2 && !ps5_walking);
    ps5_cold.backoff=stamp+1000000000;
    pulse();
    assert(attempts==4);
    ps5_cold.backoff=0;
    churn=1;
    pulse();
    assert(attempts==6);
    step=75000;
    pulse();
    assert(attempts==7); /* first page at 75 us, second at 150 us */
    churn=0;
    step=150000;
    pulse();
    assert(attempts==9); /* third attempt stops exactly at 450 us */
    step=450000;
    pulse();
    assert(attempts==9 && !ps5_walking);
}
static void cooldown(void)
{
    populate(512);
    rejected=-1;
    for (unsigned i=0;i<11;i++) pulse();
    assert(attempts==264 && windows==11 && ps5_depth==KEEP+512 && !ps5_out);
    stamp+=249999999;
    pulse();
    assert(attempts==264 && windows==11);
    rejected=0;
    ++stamp;
    pulse();
    assert(attempts==288 && windows==12 && ps5_out==24);
}
int main(int argc,char **argv)
{
    assert(argc==2);
    if (!strcmp(argv[1],"queue")) queue();
    else if (!strcmp(argv[1],"gates")) gates();
    else if (!strcmp(argv[1],"mode")) mode();
    else if (!strcmp(argv[1],"limits")) limits();
    else if (!strcmp(argv[1],"cooldown")) cooldown();
    else assert(0);
    return 0;
}
