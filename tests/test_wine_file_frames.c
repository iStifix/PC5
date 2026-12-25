/* SPDX-License-Identifier: GPL-3.0-or-later */
#define PC5_TEST_FILE_FRAMES 1
#define main run_cache_reference
#include "test_wine_file_cache.c"
#undef main

static void fill_rest(void)
{
    for (unsigned j = 0; j < POOL; ++j)
        if (!occupied[j]) occupied[j] = 2;
    available = 0;
}

static void release_rest(void)
{
    for (unsigned j = 0; j < POOL; ++j)
        if (occupied[j] == 2) occupied[j] = 0;
}

static void check_page(struct file_cache_view *v, unsigned char *base, unsigned i)
{
    unsigned char *at = base + i * FILE_FRAME_BYTES;
    errno = ENOSPC;
    assert(!__wine_ps5_file_fault(v, at + 17) && errno == ENOSPC);
    unsigned char value = i + 1;
    assert(*at == value && at[FILE_FRAME_BYTES - 1] == value);
    uint32_t word = v->slots[i / 4];
    assert(file_is_partial(word) && (word & (1u << (i % 4))) && !file_slot_id(v, i / 4));
    unsigned calls = io.calls;
    assert(!__wine_ps5_file_fault(v, at) && !__wine_ps5_file_fault(v, at + FILE_FRAME_BYTES - 1));
    assert(io.calls == calls);
}

static void test_empty_clock_probes(unsigned char *base, int fd, const char *path)
{
    available = 2u << 30;
    file_limit = FILE_NORMAL_SLOTS;
    struct file_cache_view *v = __wine_ps5_file_begin(base, 32 * FILE_BLOCK, 0, fd, path);
    assert(v && file_frames.count && !file_frames.skip);
    assert(!file_drop(&file_slots[file_slot_id(v, 0) - 1], 1, 0, NULL));
    fill_rest();
    unsigned calls = allocation_calls;
    uint64_t before = file_frames.bypassed, probes = file_frames.probes;
    for (unsigned j = 0; j < 16; ++j) check_page(v, base, 4 * j);
    assert(allocation_calls == calls + 1 && file_frames.bypassed - before == 15);
    assert(file_frames.probes == probes + 1 && !file_frames.skip);
    check_page(v, base, 4 * 16);
    assert(file_frames.skip == 15);
    release_rest();
    for (unsigned j = 17; j < 32; ++j) check_page(v, base, 4 * j);
    assert(!file_frames.skip && file_frames.bypassed - before == 30);
    /* All frames are occupied and the first one is recycled. It
     * becomes eligible again for ordinary full-block admission. */
    check_page(v, base, 4 * 16 + 1);
    assert(!file_slot_id(v, 0) && !file_is_partial(v->slots[0]));
    assert(!__wine_ps5_file_fault(v, base) && file_slot_id(v, 0));
    assert(base[0] == 1 && base[FILE_BLOCK - 1] == 4);
    assert(allocation_calls == calls + 3 && !file_frames.skip);
    __wine_ps5_file_end(v);
    assert(!file_views && !file_used && !count && !cache_bytes);
}

static void test_simultaneous_parts(unsigned char *base, int fd, const char *path)
{
    enum { N = 3 };
    pthread_t readers[N];
    struct fault_request req[N] = {{base + FILE_BLOCK, -1}, {base + FILE_BLOCK + FILE_FRAME_BYTES, -1},
                                    {base + FILE_BLOCK + 16385, -1}};
    assert(!pthread_mutex_init(&vm, NULL));
    available = 2u << 30;
    file_limit = FILE_NORMAL_SLOTS;
    readable = 1;
    current = __wine_ps5_file_begin(base, 4 * FILE_BLOCK, 0, fd, path);
    assert(current && file_frames.count);
    assert(!file_drop(&file_slots[file_slot_id(current, 0) - 1], 1, 0, NULL));
    fill_rest();
    unsigned parallel = file_frames.parallel, joined = file_frames.joined;
    for (unsigned stale = 0; stale <= 1; ++stale) {
        block_reads();
        for (unsigned j = 0; j < N; ++j) {
            assert(!pthread_create(readers + j, NULL, fault_worker, req + j));
            await_reads(j + 1, j ? 2 : 1);
        }
        assert(!pthread_mutex_lock(&vm));
        assert(!file_inflight && file_frames.inflight == 2 && current->pins == 2);
        assert(current->slots[1 + stale] == (FILE_PARTIAL | 0x30));
        assert(file_frames.joined == ++joined);
        assert(file_frames.parallel == (parallel += 2));
        int oldfd = current->fd;
        if (stale) {
            __wine_ps5_file_end(current);
            current = NULL;
            assert(!file_views && file_frames.alias && fcntl(oldfd, F_GETFD) >= 0);
        }
        resume_reads();
        assert(!pthread_mutex_unlock(&vm));
        for (unsigned j = 0; j < N; ++j) {
            assert(!pthread_join(readers[j], NULL));
            assert(req[j].result == (stale ? -EAGAIN : 0));
            req[j].address = (const char *)req[j].address + FILE_BLOCK;
        }
        assert(io.calls == 2 && !file_frames.inflight);
        if (!stale) {
            assert(current->slots[1] == (FILE_PARTIAL | 3));
            assert(base[FILE_BLOCK] == 5 && base[FILE_BLOCK + FILE_FRAME_BYTES] == 6);
            assert(!current->pins && count == 128 && cache_bytes == 8 * FILE_BLOCK);
        } else {
            assert(!file_frames.alias && !file_frames.count && !cache_bytes && !count);
            assert(fcntl(oldfd, F_GETFD) < 0 && errno == EBADF);
        }
    }
    release_rest();
    assert(!pthread_mutex_destroy(&vm));
}

static void test_replaced_readers(unsigned char *base, int fd, const char *path)
{
    enum { N = 2 };
    pthread_t readers[N];
    struct fault_request req[N] = {{base + FILE_BLOCK, -1}, {base + FILE_BLOCK + FILE_FRAME_BYTES, -1}};
    assert(!pthread_mutex_init(&vm, NULL));
    available = 2u << 30;
    file_limit = FILE_NORMAL_SLOTS;
    readable = 1;
    current = __wine_ps5_file_begin(base, 4 * FILE_BLOCK, 0, fd, path);
    assert(current && file_frames.count);
    block_reads();
    for (unsigned j = 0; j < N; j++) {
        assert(!pthread_create(readers + j, NULL, fault_worker, req + j));
        await_reads(j + 1, 1);
    }
    assert(!pthread_mutex_lock(&vm));
    assert(file_inflight == 1 && file_requests[0].refs == N);
    __wine_ps5_file_end(current);
    assert(!file_frames.count && !file_views);
    current = __wine_ps5_file_begin(base, 4 * FILE_BLOCK, 8 * FILE_BLOCK, fd, path);
    assert(current && file_frames.count);
    assert(!file_drop(&file_slots[file_slot_id(current, 0) - 1], 1, 0, NULL));
    fill_rest();
    assert(!__wine_ps5_file_fault(current, req[0].address));
    assert(base[FILE_BLOCK] == 37 && current->slots[1] == (FILE_PARTIAL | 1));
    resume_reads();
    assert(!pthread_mutex_unlock(&vm));
    for (unsigned j = 0; j < N; ++j) {
        assert(!pthread_join(readers[j], NULL));
        assert(req[j].result == -EAGAIN);
    }
    assert(!file_inflight && current->slots[1] == (FILE_PARTIAL | 1) && base[FILE_BLOCK] == 37);
    __wine_ps5_file_end(current);
    current = NULL;
    release_rest();
    assert(!count && !cache_bytes && !file_views && !file_used);
    assert(!pthread_mutex_destroy(&vm));
}

/* Keep a wave of preads inside the emergency budget throughout a scan of
 * the same view. The 2 MiB frame bank and pending aliases both compete
 * with the CLOCK. No synthetic pins, cache hits or data sources. */
static void test_pressure_scan(int fd,const char *path,unsigned readers)
{
    enum { BLOCKS=32, WARMUP=12, PASSES=24 };
    const size_t bytes=BLOCKS*FILE_BLOCK;
    void *raw=mmap(NULL,bytes+PAGE,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    assert(raw!=MAP_FAILED);
    unsigned char *base=(void *)(((uintptr_t)raw+PAGE-1)&~(uintptr_t)(PAGE-1));
    assert(!pthread_mutex_init(&vm,NULL));
    available=0;
    file_limit=FILE_WINDOW;
    file_urgent=1;
    file_park_limit=file_recent=file_relief=0;
    cache_misses=(cache_misses+FILE_WINDOW-1)/FILE_WINDOW*FILE_WINDOW;
    last_refaults=cache_refaults;
    readable=1;
    current=__wine_ps5_file_begin(base,bytes,0,fd,path);
    assert(current && file_frames.count==32 && file_reserve_slots==8);
    pthread_t workers[FILE_READERS];
    struct fault_request requests[FILE_READERS];
    block_reads();
    io.limit=(off_t)(readers+1)*FILE_BLOCK;
    for (unsigned i=0;i<readers;i++) {
        requests[i]=(struct fault_request){base+(i+1)*FILE_BLOCK,-1};
        assert(!pthread_create(workers+i,NULL,fault_worker,requests+i));
        await_reads(i+1,i+1);
    }
    assert(!pthread_mutex_lock(&vm));
    assert(file_inflight==readers && current->pins==readers);
    const unsigned first=readers+1;
    unsigned reads=0, hot=0, hot_reads=0;
    unsigned calls=0;
    for (unsigned pass=0;pass<WARMUP+PASSES;pass++) {
        if (pass==WARMUP) { reads=io.calls; calls=allocation_calls; }
        for (unsigned i=first;i<BLOCKS;i++) {
            unsigned char *at=base+i*FILE_BLOCK;
            assert(!__wine_ps5_file_fault(current,at+17));
            assert(at[0]==4*i+1 && at[FILE_BLOCK-1]==4*i+4);
            if (i>first && !(i%4)) {
                unsigned saved=io.calls;
                assert(!__wine_ps5_file_fault(current,base+first*FILE_BLOCK));
                assert(base[first*FILE_BLOCK]==first*4+1);
                if (pass>=WARMUP) { ++hot; hot_reads+=io.calls-saved; }
            }
            assert(file_inflight==readers && current->pins==readers && file_limit==FILE_WINDOW);
            assert(cache_bytes+(size_t)file_inflight*FILE_BLOCK==(size_t)count*PAGE);
            assert(count*PAGE<=8<<20);
        }
        check_clock();
    }
    const unsigned total=(BLOCKS-first)*PASSES+hot;
    reads=io.calls-reads;
    printf("8 MiB emergency cache, %u active readers: %u preads / %u requests, hot %u / %u\n",
           readers,reads,total,hot_reads,hot);
    /* R133 took 652/792, 558/672 and 372/432 preads with 28/144,
     * 30/120 and 36/72 for the hot block alone. Allow different CLOCK
     * phases while requiring a reduction for every reader count. */
    assert(reads*100 < total*(readers==FILE_READERS ? 69u : 54u));
    assert(hot_reads*100 < hot*(readers==FILE_READERS ? 44u : 17u));
    assert(file_scan==2 && allocation_calls==calls && file_used+file_reserve_slots+file_inflight==FILE_WINDOW);
    /* Fault and reuse logic cannot consume a pending read's physical run. */
    for (unsigned i=0;i<readers;i++) {
        struct file_request *r=&file_requests[i];
        assert(r->refs && !r->published && r->view==current && !r->frame && r->load.alias);
        assert(!file_slot_id(current,r->index));
        uint16_t id=file_hand;
        do {
            const struct file_cache_slot *s=&file_slots[id-1];
            assert(s->offset!=r->load.phys);
            id=s->next;
        } while (id!=file_hand);
    }
    /* Unmap refusal must leave the old mappings, pins and fds intact. */
    unsigned char *miss=NULL;
    for (unsigned i=first;i<BLOCKS;i++)
        if (!file_slot_id(current,i)) { miss=base+i*FILE_BLOCK; break; }
    assert(miss);
    unsigned before=file_used;
    unsigned attempts=unmap_attempts;
    int64_t phys=-1;
    ++current->pins; /* an unknown owner cannot be inferred from a pread */
    assert(!file_victim(FILE_BLOCK,&phys) && phys==-1 && file_used==before && unmap_attempts==attempts);
    --current->pins;
    fail_unmap=1;
    assert(file_fill_context(current,(unsigned)(miss-base)/FILE_BLOCK,-1,NULL)==-ENOMEM);
    assert(file_used==before && current->pins==readers && fcntl(current->fd,F_GETFD)>=0);
    fail_unmap=0;
    fail_publication=1;
    assert(file_fill_context(current,(unsigned)(miss-base)/FILE_BLOCK,-1,NULL)==-EIO);
    assert(!file_slot_id(current,(unsigned)(miss-base)/FILE_BLOCK) && current->pins==readers);
    fail_publication=0;
    assert(!__wine_ps5_file_fault(current,miss));
    assert(file_used==before && *miss==(unsigned char)(4*((miss-base)/FILE_BLOCK)+1));
    resume_reads();
    assert(!pthread_mutex_unlock(&vm));
    for (unsigned i=0;i<readers;i++) {
        assert(!pthread_join(workers[i],NULL) && !requests[i].result);
        unsigned char *at=base+(i+1)*FILE_BLOCK;
        assert(file_slot_id(current,i+1) && at[0]==4*(i+1)+1 && at[FILE_BLOCK-1]==4*(i+1)+4);
    }
    assert(!file_inflight && !current->pins && !pthread_mutex_destroy(&vm));
    /* Isolate a joined completion and inconsistent metadata after the
     * read threads have exited. None of these cases grants ownership. */
    struct file_cache_slot *candidate=&file_slots[file_hand-1];
    struct file_request *ticket=&file_requests[0];
    assert(!ticket->refs && !file_scan_busy(candidate));
    ticket->refs=ticket->published=1;
    ticket->view=current;
    ticket->index=candidate->index;
    assert(file_scan_busy(candidate));
    ticket->index^=1u;
    ticket->published=0;
    ++current->pins;
    ticket->load=(struct file_load){.fd=current->fd,.alias=file_frames.alias,.bytes=PAGE,
                                    .phys=candidate->offset+FILE_BLOCK-PAGE};
    assert(file_scan_busy(candidate)); /* partial overlap */
    ticket->load.phys=candidate->offset+FILE_BLOCK;
    assert(!file_scan_busy(candidate));
    ++ticket->load.fd;
    assert(file_scan_busy(candidate));
    ticket->view=NULL;
    ticket->refs=0;
    --current->pins;
    __wine_ps5_file_end(current);
    current=NULL;
    assert(!count && !file_views && !file_used && !file_urgent && !cache_bytes && !file_frames.count);
    assert(!munmap(raw,bytes+PAGE));
}

int main(void)
{
    enum { CHUNKS = 128, BYTES = CHUNKS * FILE_FRAME_BYTES, END = BYTES + 173 };
    static unsigned char data[FILE_FRAME_BYTES];
    char path[] = "/tmp/pc5-frames-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    for (unsigned j = 0; j <= CHUNKS; ++j) {
        size_t n = j == CHUNKS ? END - BYTES : FILE_FRAME_BYTES;
        memset(data, j + 1, n);
        assert(write(fd, data, n) == (ssize_t)n);
    }
    phys = memfd_create("frame-pool", 0);
    assert(phys >= 0 && !ftruncate(phys, POOL * PAGE));
    available = 2u << 30;
    size_t span = END + 3 * PAGE + 2 * FILE_BLOCK;
    unsigned char *raw = mmap(NULL, span, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(raw != MAP_FAILED);
    unsigned char *base = (void *)(((uintptr_t)raw + PAGE - 1) & ~(uintptr_t)(PAGE - 1));
    struct file_cache_view *v = __wine_ps5_file_begin(base, END + PAGE - 1, 0, fd, path);
    assert(v && file_frames.count == 32 && file_reserve_slots == 8);
    assert(cache_bytes == 9 * FILE_BLOCK && count == 144);
    /* No full blocks can be borrowed. The CPU bank is the only physical
     * memory still owned by the file cache. Simulate other UMA owners. */
    assert(!file_drop(&file_slots[file_slot_id(v, 0) - 1], 1, 0, NULL));
    fill_rest();
    assert(!file_used && count == 128 && cache_bytes == 8 * FILE_BLOCK);
    for (unsigned j = 0; j < FILE_FRAMES; ++j) check_page(v, base, j);
    assert(!file_frames.free && !file_frames.recycled && file_frames.fills == 32);
    refuse_reservation = 1;
    assert(__wine_ps5_file_fault(v, base + 9 * FILE_BLOCK) == -ENOMEM);
    assert(file_frames.denied == FILE_FRAMES && file_frames.missed == 1);
    for (unsigned j = 0; j < FILE_FRAMES; ++j) check_page(v, base, j);
    refuse_reservation = 0;
    uint64_t evictions = cache_evictions;
    check_page(v, base, 32);
    assert(cache_evictions == evictions && !(v->slots[0] & 1));
    for (unsigned j = 33; j < 36; ++j) check_page(v, base, j);
    assert(cache_evictions == evictions + 1 && (v->slots[0] & FILE_EVICTED));
    /* A map failure never installs a hit, and invalid source I/O must
     * not masquerade as an allocation refusal or expose old bytes. */
    fail_fixed = fail_maps = 1;
    assert(__wine_ps5_file_fault(v, base + 9 * FILE_BLOCK) == -ENOMEM);
    assert(file_frames.maps == 1 && file_frames.free && !v->slots[9]);
    io.mode = FAIL;
    assert(__wine_ps5_file_fault(v, base + 9 * FILE_BLOCK) == -EIO);
    assert(file_frames.failed == 2 && !v->slots[9]);
    io.mode = SHORT;
    io.calls = 0;
    check_page(v, base, 36);
    assert(io.calls == 3);
    io.mode = NORMAL;
    for (unsigned j = 0; j < 4096; ++j) check_page(v, base, (j * 53) % CHUNKS);
    assert(count == 128 && file_frames.recycled > 4000);
    assert(!__wine_ps5_file_fault(v, base + BYTES + 173));
    for (unsigned j = 0; j < 2 * PAGE; ++j)
        assert(base[BYTES + j] == (j < 173 ? CHUNKS + 1 : 0));
    assert(__wine_ps5_file_fault(v, base + v->size) == -1);
    unsigned char *next = base + BYTES + 2 * PAGE;
    struct file_cache_view *second = __wine_ps5_file_begin(next, 2 * FILE_BLOCK, 0, fd, path);
    assert(second && second->fd == -1 && *next == 1 && (second->slots[0] & FILE_PARTIAL));
    __wine_ps5_file_end(second);
    assert(file_views == 1 && file_frames.count == 32 && count == 128);
    /* A newer ordinary fill takes precedence over a late joined failure. */
    struct file_request *r = &file_requests[0];
    r->view = v;
    r->index = 9;
    r->refs = 1;
    r->published = 0;
    assert(!file_is_partial(v->slots[9]) || v->slots[9] != (FILE_PARTIAL | 15));
    unsigned part = 0;
    if (file_is_partial(v->slots[9])) while (v->slots[9] & (1u << part)) ++part;
    assert(part < 4 && file_frame_read(v, 9, part, NULL, -1) == -EAGAIN);
    r->view = NULL;
    r->refs = 0;
    __wine_ps5_file_end(v);
    release_rest();
    assert(!file_frames.count && !file_frames.alias && !file_reserve_slots);
    assert(!count && !file_used && !cache_bytes && !file_views && !file_frames.held);
    for (unsigned j = 0; j < POOL; ++j) assert(!occupied[j]);
    test_replaced_readers(base, fd, path);
    test_simultaneous_parts(base, fd, path);
    test_empty_clock_probes(base, fd, path);
    test_pressure_scan(fd,path,4);
    test_pressure_scan(fd,path,8);
    test_pressure_scan(fd,path,FILE_READERS);
    /* Initialization uses the largest group available inside the normal
     * physical budget. Losing a release quarantines the full group. */
    available = 2u << 30;
    file_limit = 3;
    v = __wine_ps5_file_begin(base, END, 0, fd, path);
    assert(v && file_frames.count == 8 && cache_bytes == 3 * FILE_BLOCK);
    assert(!file_drop(&file_slots[file_slot_id(v, 0) - 1], 1, 0, NULL));
    fail_release = 1;
    __wine_ps5_file_end(v);
    assert(!file_frames.count && file_frames.held == 8 && !file_frames.alias && !file_frames.free);
    assert(count == 32 && cache_bytes == 2 * FILE_BLOCK);
    fail_release = 0;
    file_frames_open();
    assert(!file_frames.count && file_frames.held == 8);
    assert(!munmap(raw, span) && !close(fd) && !close(phys) && !unlink(path));
    puts("File frames: zero free direct pages, 4096 refaults, header, EOF, recycled VA, read and release failures OK");
    return 0;
}
