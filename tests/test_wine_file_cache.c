/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise PC5's actual read-only pager with real Linux shared-memory aliases,
 * the PS5's 16 KiB granularity and a deliberately tiny physical pool. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

enum { PAGE = 16384, KERNEL_FIXED = 16, KERNEL_NO_OVERWRITE = 128, MEMORY_TYPE = 12, POOL = 2560 };
static int phys, dmem, state = 1, map_protection = PROT_READ | PROT_WRITE;
static int occupied[POOL], count, fail_publication, refuse_reservation;
static int fail_maps, fail_fixed, fail_release, fail_unmap;
static unsigned unmap_attempts;
static unsigned map_attempts;
static unsigned allocation_calls, released;
static size_t available;
static unsigned capacity_walks;
static int capacity_complete = 1;
static int pw_wine_dmem_owns(int *d, uintptr_t base, size_t bytes)
{
    return d == &dmem && base && !(bytes % PAGE);
}
static size_t page_span(const void *base, size_t bytes)
{
    assert(!((uintptr_t)base % PAGE));
    return (bytes + PAGE - 1) & ~(size_t)(PAGE - 1);
}
static size_t sceKernelGetDirectMemorySize(void) { return (size_t)12 << 30; }
static size_t free_bytes_until(size_t pool, size_t threshold, int *complete)
{
    ++capacity_walks;
    assert(pool >= available);
    assert(threshold == (1024u << 20) || threshold == (1024u << 20) + 1u ||
           threshold == (1536u << 20) || threshold == (2056u << 20) ||
           threshold == (1608u << 20) || threshold == (768u << 20));
    if (complete) *complete = capacity_complete;
    return available > threshold ? threshold : available;
}
static int sceKernelAllocateMainDirectMemory(size_t bytes, size_t align, int type, int64_t *offset)
{
    assert(align == PAGE && type == MEMORY_TYPE && bytes && !(bytes % PAGE));
    allocation_calls++;
    for (size_t i = 0, run = 0; i < POOL; ++i) {
        run = occupied[i] ? 0 : run + 1;
        if (run * PAGE < bytes) continue;
        *offset = (int64_t)(i + 1 - run) * PAGE;
        for (size_t j = i + 1 - run; j <= i; ++j) { occupied[j] = 1; count++; }
        return 0;
    }
    return -1;
}
static int sceKernelReleaseDirectMemory(int64_t phys_offset, size_t bytes)
{
    if (fail_release) return -1;
    released++;
    for (size_t i = 0; i < bytes; i += PAGE) {
        unsigned j = (unsigned)((phys_offset + (int64_t)i) / PAGE);
        assert(j < POOL && occupied[j]);
        occupied[j] = 0;
        count--;
    }
    return 0;
}
static int sceKernelMapDirectMemory(void **at, size_t n, int prot, int flags, int64_t off, size_t align)
{
    assert(align == PAGE && !(off % PAGE));
    if (!!flags == fail_fixed) {
        map_attempts++;
        if (fail_maps) {
            fail_maps--;
            *at = MAP_FAILED;
            return (int)0x8002000c;
        }
    }
    if (flags) {
        assert(prot == PROT_READ && flags == KERNEL_FIXED);
        if (fail_publication) return -1;
    } else assert(!*at && prot == (PROT_READ | PROT_WRITE));
    void *p = mmap(*at, n, prot, MAP_SHARED | (flags ? MAP_FIXED : 0), phys, off);
    if (p == MAP_FAILED) return -1;
    *at = p;
    return 0;
}
static int sceKernelReserveVirtualRange(void **at, size_t n, int flags, size_t align)
{
#if defined(PC5_TEST_FILE_FRAMES)
    if (flags == KERNEL_FIXED) {
        assert(align == PAGE && *at && !(n % PAGE));
        if (refuse_reservation) return -1;
        return mmap(*at, n, PROT_NONE, MAP_ANONYMOUS | MAP_PRIVATE | MAP_FIXED, -1, 0) != *at;
    }
#endif
    assert(flags == (KERNEL_FIXED | KERNEL_NO_OVERWRITE) && align == PAGE);
    if (refuse_reservation) return -1;
    return mmap(*at, n, PROT_NONE, MAP_ANONYMOUS | MAP_PRIVATE | MAP_FIXED_NOREPLACE, -1, 0) != *at;
}
static int sceKernelMunmap(void *base, size_t size)
{
    ++unmap_attempts;
    return fail_unmap ? -1 : munmap(base, size);
}

/* Stop only the requested preads. The main thread can then change the VM
 * while a reader owns a private alias, before the first byte arrives. */
static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
enum read_mode { NORMAL, BLOCK, SHORT, FAIL };
static struct {
    enum read_mode mode;
    unsigned started, calls;
    off_t limit;
    int fd;
} io;

static ssize_t pager_pread(int fd, void *dst, size_t size, off_t offset)
{
    assert(!pthread_mutex_lock(&gate));
    enum read_mode mode = io.mode;
    unsigned call = ++io.calls;
    if (mode == BLOCK && offset < io.limit) {
        io.fd = fd;
        assert(!pthread_cond_broadcast(&changed));
        while (io.mode == BLOCK && offset < io.limit) assert(!pthread_cond_wait(&changed, &gate));
    }
    assert(!pthread_mutex_unlock(&gate));
    if (mode == FAIL || (mode == SHORT && call == 1)) {
        errno = mode == FAIL ? EIO : EINTR;
        return -1;
    }
    if (mode == SHORT && call == 2 && size > 113) size = 113;
    return pread(fd, dst, size, offset);
}

#define __real_open open
#define __real_close close
#define pread pager_pread
#include "pw_wine_file_cache.h"
#undef pread

static void check_clock(void)
{
    unsigned char visited[FILE_SLOTS] = { 0 };
    unsigned resident = 0, empty = 0;
    uint16_t id = file_hand;
    if (id) do {
        assert(id <= file_initialized && !visited[id - 1]++);
        const struct file_cache_slot *s = &file_slots[id - 1];
        assert(s->next && s->next <= file_initialized && file_slots[s->next - 1].prev == id);
        id = s->next;
        resident++;
    } while (id != file_hand);
    for (id = file_free; id; id = file_slots[id - 1].next) {
        assert(id <= file_initialized && !visited[id - 1]++ && !file_slots[id - 1].view);
        empty++;
    }
    assert(resident == file_used && empty + resident == file_initialized);
}

/* Drive the policy at the actual slot counts without allocating a second
 * physical pool. The mapping tests below use the same links. */
static void test_budget(void)
{
    cache_misses = 1;
    available = (size_t)3 << 30;
    while (file_used < FILE_NORMAL_SLOTS) file_claim();
    check_clock();
    file_pressure();
    assert(file_limit == FILE_NORMAL_SLOTS);
    cache_misses += 32;
    cache_refaults += 2;
    available = 2u << 30;
    file_pressure();
    assert(file_limit == FILE_NORMAL_SLOTS);
    available = (size_t)3 << 30;
    while (file_limit < FILE_REUSE_SLOTS) {
        unsigned old = file_limit;
        cache_misses += 32;
        cache_refaults += 2;
        file_pressure();
        assert(file_limit == old + 32);
        while (file_used < file_limit) file_claim();
    }
    /* Distant refaults alone cannot justify any more space. Even very
     * local churn must leave the reserve intact after the next window. */
    cache_misses += FILE_WINDOW;
    cache_refaults += FILE_WINDOW;
    file_pressure();
    assert(file_limit == FILE_REUSE_SLOTS);
    available = (1608u << 20) - 1;
    file_recent = FILE_WINDOW;
    cache_misses += FILE_WINDOW;
    cache_refaults += FILE_WINDOW;
    file_pressure();
    assert(file_limit == FILE_REUSE_SLOTS && !file_recent);
    available++;
    while (file_limit < FILE_SLOTS) {
        unsigned old = file_limit;
        cache_misses += FILE_WINDOW;
        cache_refaults += FILE_WINDOW / 4;
        file_recent = FILE_WINDOW / 4;
        file_pressure();
        assert(file_limit == old + FILE_WINDOW && !file_recent);
        while (file_used < file_limit) file_claim();
    }
    check_clock();
    cache_misses += 32;
    available = 1536u << 20;
    file_pressure();
    assert(file_limit == FILE_SLOTS);
    available--;
    while (file_limit > FILE_NORMAL_SLOTS) {
        unsigned old = file_limit;
        cache_misses += 32;
        file_pressure();
        assert(file_limit == old - 128);
    }
    for (unsigned i = 1; i < FILE_SLOTS; i += 2) file_unlink(&file_slots[i]);
    check_clock();
    while (file_hand) file_unlink(&file_slots[file_hand - 1]);
    check_clock();
    file_limit = FILE_SLOTS;
    available = 2u << 30;
    cache_misses += FILE_WINDOW;
    file_pressure();
    assert(file_limit == FILE_REUSE_SLOTS);
    file_limit = FILE_NORMAL_SLOTS;
    cache_misses = cache_refaults = last_refaults = 0;
}

static void test_uncertain_budget(void)
{
    unsigned old_limit;
    unsigned old_used;
    unsigned walks;

    file_limit = FILE_SLOTS;
    file_recent = FILE_WINDOW;
    file_park_limit = FILE_PARKED;
    cache_misses = 1;
    available = 0;
    capacity_complete = 0;
    old_limit = file_limit;
    walks = capacity_walks;
    file_pressure();
    assert(capacity_walks == walks + 1);
    assert(file_limit == old_limit && file_park_limit == FILE_PARKED);
    assert(file_recent == FILE_WINDOW);
    assert(cache_pressure_uncertain == 1);

    /* A short, incomplete pool walk must not trigger a cold-cache purge. */
    old_used = file_used;
    file_used = FILE_MIN_SLOTS + 1;
    old_limit = file_limit;
    walks = capacity_walks;
    __wine_ps5_file_commit_pressure(SIZE_MAX);
    assert(capacity_walks == walks + 1);
    assert(file_used == FILE_MIN_SLOTS + 1 && file_limit == old_limit);
    assert(cache_pressure_uncertain == 2);
    file_used = old_used;

    capacity_complete = 1;
    file_recent = 0;
    file_park_limit = 0;
    file_limit = FILE_NORMAL_SLOTS;
    cache_misses = cache_refaults = last_refaults = 0;
}

static void test_parked(unsigned char *base, int fd, const char *file)
{
    unsigned char *dst = base + 2 * FILE_BLOCK;
    /* Align the policy sample with the first fill, before overriding
     * the parking limit. Prior test cases can finish on any miss. */
    cache_misses = (cache_misses + FILE_WINDOW - 1) / FILE_WINDOW * FILE_WINDOW;
    available = 2u << 30;
    file_limit = FILE_NORMAL_SLOTS;
    file_park_limit = 2;
    struct file_cache_view *live = __wine_ps5_file_begin(base, 2 * FILE_BLOCK, 0, fd, file);
    assert(live && *base == 1);
    file_park_limit = 2;
    for (unsigned i = 1; i <= 3; ++i) {
        struct file_cache_view *part = __wine_ps5_file_begin(dst, 2 * FILE_BLOCK, i * FILE_BLOCK, fd, file);
        assert(part && *dst == i + 1);
        __wine_ps5_file_end(part);
    }
    assert(parked_count == 2 && cache_bytes == 3 * FILE_BLOCK);
    assert(!file_find_parked(live, FILE_BLOCK));
    assert(file_find_parked(live, 2 * FILE_BLOCK) && file_find_parked(live, 3 * FILE_BLOCK));
    fail_publication = 1;
    assert(!__wine_ps5_file_begin(dst, 2 * FILE_BLOCK, 2 * FILE_BLOCK, fd, file));
    assert(parked_count == 1 && file_used == 1 && cache_bytes == 2 * FILE_BLOCK && count == 32);
    fail_publication = 0;
    uint64_t reads = cache_misses;
    struct file_cache_view *part = __wine_ps5_file_begin(dst, 2 * FILE_BLOCK, 3 * FILE_BLOCK, fd, file);
    assert(part && *dst == 4 && cache_misses == reads && !parked_count);
    __wine_ps5_file_end(part);
    struct stat st;
    assert(!fstat(fd, &st));
    struct timespec times[2] = {st.st_atim, st.st_mtim};
    usleep(10000);
    assert(pwrite(fd, "Z", 1, 3 * FILE_BLOCK) == 1 && !futimens(fd, times));
    part = __wine_ps5_file_begin(dst, 2 * FILE_BLOCK, 3 * FILE_BLOCK, fd, file);
    assert(part && *dst == 'Z' && cache_misses == reads + 1);
    __wine_ps5_file_end(part);
    assert(parked_count);
    available = 128u << 20;
    cache_misses = (cache_misses + FILE_WINDOW - 1) / FILE_WINDOW * FILE_WINDOW;
    part = __wine_ps5_file_begin(dst, 2 * FILE_BLOCK, 5 * FILE_BLOCK, fd, file);
    assert(part && *dst == 6 && !file_park_limit && !parked_count);
    __wine_ps5_file_end(part);
    __wine_ps5_file_end(live);
    assert(!file_views && !file_used && !cache_bytes && !count && !parked_head && !parked_tail);
    for (unsigned i = 0; i < FILE_BUCKETS; ++i) assert(!parked_index[i]);
    check_clock();
}

static void test_map_pressure(unsigned char *base, int fd, const char *file)
{
    available = 2u << 30;
    file_limit = FILE_NORMAL_SLOTS;
    struct file_cache_view *v = __wine_ps5_file_begin(base, 32 * FILE_BLOCK, 0, fd, file);
    assert(v);
    for (unsigned i = 1; i < 16; i++)
        assert(!__wine_ps5_file_fault(v, base + i * FILE_BLOCK));
    for (fail_fixed = 0; fail_fixed <= 1; fail_fixed++) {
        unsigned i = 16 + fail_fixed;
        unsigned char *at = base + i * FILE_BLOCK;
        fail_maps = 1;
        map_attempts = 0;
        unsigned before = file_used;
        uint64_t reads = cache_misses;
#if PC5_TRACE
        uint64_t calls = pager_calls;
#endif
        errno = EDOM;
        assert(!__wine_ps5_file_fault(v, at));
        assert(errno == EDOM && map_attempts == 2 && !fail_maps);
        assert(cache_misses == reads + 1 && file_used == before);
#if PC5_TRACE
        assert(pager_calls == calls + 1);
#endif
        assert(at[0] == i + 1 && at[FILE_BLOCK - 1] == i + 1);
        assert(file_slot_id(v, 15) && base[15 * FILE_BLOCK] == 16);
        check_clock();
    }
    fail_fixed = 1;
    fail_maps = 100;
    map_attempts = 0;
    assert(__wine_ps5_file_fault(v, base + 18 * FILE_BLOCK) == -ENOMEM);
    assert(map_attempts == 4 && !file_slot_id(v, 18));
#if PC5_TRACE
    assert(pager_map_pressure == 3 && pager_map_recovered == 2 && pager_map_failed >= 1);
#endif
    assert(file_slot_id(v, 15) && base[15 * FILE_BLOCK] == 16);
    assert((size_t)count * PAGE == cache_bytes);
    fail_maps = 0;
    assert(!__wine_ps5_file_fault(v, base + 18 * FILE_BLOCK) && base[18 * FILE_BLOCK] == 19);
    assert(!__wine_ps5_file_fault(v, base) && base[0] == 1);
    __wine_ps5_file_end(v);
    assert(!file_used && !count && !cache_bytes);
    check_clock();
}

static pthread_mutex_t vm;
static struct file_cache_view *current;
static int readable;

static int valid_view(void *opaque, const void *address)
{
    return current && current == opaque && readable &&
           (uintptr_t)address - current->base < current->size;
}

struct fault_request {
    const void *address;
    int result;
};

static void *fault_worker(void *arg)
{
    struct fault_request *request = arg;
    assert(!pthread_mutex_lock(&vm));
    assert(!pthread_mutex_lock(&gate));
    ++io.started;
    assert(!pthread_cond_broadcast(&changed));
    assert(!pthread_mutex_unlock(&gate));
    errno = EDOM;
    request->result = __wine_ps5_file_fault_parallel(current, request->address, &vm, valid_view);
    assert(errno == EDOM);
    assert(!pthread_mutex_unlock(&vm));
    return NULL;
}

static void block_reads(void)
{
    io.mode = BLOCK;
    io.limit = 8 * FILE_BLOCK;
    io.started = io.calls = 0;
    io.fd = -1;
}

static void await_reads(unsigned workers, unsigned reads)
{
    struct timespec until;
    assert(!clock_gettime(CLOCK_REALTIME, &until));
    until.tv_sec += 5;
    assert(!pthread_mutex_lock(&gate));
    while (io.started < workers || io.calls < reads)
        assert(!pthread_cond_timedwait(&changed, &gate, &until));
    assert(!pthread_mutex_unlock(&gate));
}

static void resume_reads(void)
{
    assert(!pthread_mutex_lock(&gate));
    io.mode = NORMAL;
    assert(!pthread_cond_broadcast(&changed));
    assert(!pthread_mutex_unlock(&gate));
}

static void test_parallel_faults(unsigned char *base, int fd, const char *file)
{
    pthread_t workers[3];
    pthread_mutexattr_t attr;
    struct fault_request requests[] = {
        {base + FILE_BLOCK, -1}, {base + 2 * FILE_BLOCK, -1}, {base + FILE_BLOCK + 37, -1}
    };
    /* An accidental wait for the reader during teardown is a deadlock. */
    alarm(15);
    assert(!pthread_mutexattr_init(&attr));
    assert(!pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK));
    assert(!pthread_mutex_init(&vm, &attr));
    assert(!pthread_mutexattr_destroy(&attr));
    available = 2u << 30;
    file_limit = FILE_NORMAL_SLOTS;
    readable = 1;
    current = __wine_ps5_file_begin(base, 8 * FILE_BLOCK, 0, fd, file);
    assert(current);

    /* Two different blocks must both reach pread before either returns.
     * A third reader requests a different byte in the first block. */
    block_reads();
    for (unsigned i = 0; i < 3; ++i) {
        assert(!pthread_create(&workers[i], NULL, fault_worker, &requests[i]));
        await_reads(i + 1, i == 0 ? 1 : 2);
    }
    assert(!pthread_mutex_lock(&vm));
    assert(!file_slot_id(current, 1) && !file_slot_id(current, 2));
    assert(!pthread_mutex_unlock(&vm));
    resume_reads();
    for (unsigned i = 0; i < 3; ++i) {
        assert(!pthread_join(workers[i], NULL));
        assert(!requests[i].result);
    }
    assert(io.calls == 2 && file_used == 3);
    assert(base[FILE_BLOCK] == 2 && base[3 * FILE_BLOCK - 1] == 3);
    check_clock();

    /* Revoking read access while I/O is pending must prevent publication. */
    block_reads();
    requests[0].address = base + 4 * FILE_BLOCK;
    assert(!pthread_create(&workers[0], NULL, fault_worker, &requests[0]));
    await_reads(1, 1);
    assert(!pthread_mutex_lock(&vm));
    readable = 0;
    assert(!pthread_mutex_unlock(&vm));
    resume_reads();
    assert(!pthread_join(workers[0], NULL));
    assert(requests[0].result == -EAGAIN && !file_slot_id(current, 4));
    readable = 1;

    /* Leave the old pread blocked until another view occupies the exact VA.
     * The new view uses a disjoint file offset and bypasses the read gate. */
    block_reads();
    assert(!pthread_create(&workers[0], NULL, fault_worker, &requests[0]));
    await_reads(1, 1);
    assert(!pthread_mutex_lock(&vm));
    __wine_ps5_file_end(current);
    current = NULL;
    assert(fcntl(io.fd, F_GETFD) >= 0);
    current = __wine_ps5_file_begin(base, 8 * FILE_BLOCK, 8 * FILE_BLOCK, fd, file);
    assert(current && !__wine_ps5_file_fault(current, requests[0].address));
    assert(base[4 * FILE_BLOCK] == 13);
    assert(!pthread_mutex_unlock(&vm));
    resume_reads();
    assert(!pthread_join(workers[0], NULL));
    assert(requests[0].result == -EAGAIN);
    assert(base[4 * FILE_BLOCK] == 13 && base[5 * FILE_BLOCK - 1] == 13);

    assert(!pthread_mutex_lock(&vm));
    io.mode = FAIL;
    assert(__wine_ps5_file_fault_parallel(current, base + FILE_BLOCK, &vm, valid_view) < 0);
    assert(!file_slot_id(current, 1));
    io.mode = SHORT;
    io.calls = 0;
    assert(!__wine_ps5_file_fault_parallel(current, base + FILE_BLOCK, &vm, valid_view));
    assert(io.calls == 3 && base[FILE_BLOCK] == 10 && base[2 * FILE_BLOCK - 1] == 10);
    io.mode = NORMAL;
    __wine_ps5_file_end(current);
    current = NULL;
    assert(!pthread_mutex_unlock(&vm));
    assert(!pthread_mutex_destroy(&vm));
    assert(fcntl(io.fd, F_GETFD) == -1 && errno == EBADF);
    assert(!file_views && !file_used && !count && !cache_bytes);
    for (unsigned i = 0; i < FILE_HANDLES; ++i) assert(!file_handles[i]);
    check_clock();
    alarm(0);
    puts("parallel faults: independent reads, shared fill, revocation, remap, I/O retry and teardown passed");
}

static void test_retired_fills(int fd, const char *file)
{
    enum { BLOCKS = FILE_READERS + 2, SPAN = BLOCKS * FILE_BLOCK };
    unsigned char *raw = mmap(NULL, SPAN + PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(raw != MAP_FAILED);
    unsigned char *base = (void *)(((uintptr_t)raw + PAGE - 1) & ~(uintptr_t)(PAGE - 1));
    unsigned char *next = base + FILE_BLOCK;
    available = 2u << 30;
    file_limit = FILE_NORMAL_SLOTS;
    readable = 1;
    assert(!file_retired_count && !count && !cache_bytes);
    assert(!pthread_mutex_init(&vm, NULL));
    assert(!pthread_mutex_lock(&vm));

    /* No view survives this first failed read. The alias still owns
     * the offset, and a second failure must not retire it twice. */
    unsigned freed = released;
    fail_unmap = 1;
    assert(!__wine_ps5_file_begin(base, SPAN, 0, fd, file));
    assert(!file_views && file_retired_count == 1 && released == freed);
    assert(cache_bytes == FILE_BLOCK && count == FILE_BLOCK / PAGE);
    struct file_retired *old = &file_retired[file_retired_head];
    assert(old->alias && old->bytes == FILE_BLOCK && occupied[old->phys / PAGE]);
    assert(*(unsigned char *)old->alias == 1);
    fail_unmap = 0;
    fail_release = 1;
    current = __wine_ps5_file_begin(base, SPAN, 0, fd, file);
    assert(current && file_retired_count == 1 && !file_retired[file_retired_head].alias);
    assert(cache_bytes == 2 * FILE_BLOCK && count * PAGE == (int)cache_bytes);
    unsigned calls = unmap_attempts;
    fail_release = 0;
    assert(!__wine_ps5_file_fault(current, next) && *next == 2);
    assert(!file_retired_count && released == freed + 1 && unmap_attempts == calls + 1);

    /* Failed publication after a successful pread owns physical storage
     * only. Neither that block nor the guest VA may appear resident. */
    fail_publication = fail_release = 1;
    unsigned char *p = base + 2 * FILE_BLOCK;
    assert(__wine_ps5_file_fault_parallel(current, p, &vm, valid_view) == -EIO);
    assert(!file_slot_id(current, 2) && !current->pins && !file_inflight);
    assert(file_retired_count == 1 && !file_retired[file_retired_head].alias);
    assert(file_used == 2 && cache_bytes == 3 * FILE_BLOCK && count * PAGE == (int)cache_bytes);
    fail_publication = fail_release = 0;
    assert(!__wine_ps5_file_fault(current, p) && *p == 3 && !file_retired_count);

    /* At saturation, a new miss cannot overwrite storage held by
     * earlier faults. A hit never needs to retry unrelated cleanup. */
    fail_unmap = 1;
    p = base + 4 * FILE_BLOCK;
    freed = released;
    for (unsigned i = 0; i < FILE_RETIRED; ++i) {
        assert(__wine_ps5_file_fault_parallel(current, p, &vm, valid_view) == -EIO);
        assert(!file_slot_id(current, 4) && !current->pins && !file_inflight);
        assert(file_retired_count == i + 1 && released == freed);
        assert(cache_bytes == (file_used + file_retired_count) * FILE_BLOCK && count * PAGE == (int)cache_bytes);
    }
    calls = unmap_attempts;
    unsigned allocs = allocation_calls;
    assert(!__wine_ps5_file_fault(current, base) && unmap_attempts == calls);
    assert(__wine_ps5_file_fault(current, p) == -ENOMEM);
    assert(allocation_calls == allocs && unmap_attempts == calls + 1 && file_retired_count == FILE_RETIRED);
    fail_unmap = 0;
    assert(!__wine_ps5_file_fault(current, p) && *p == 5);
    assert(file_retired_count == FILE_RETIRED - 1 && released == freed + 1);
    __wine_ps5_file_end(current);
    current = NULL;
    assert(!pthread_mutex_unlock(&vm) && !pthread_mutex_destroy(&vm));
    assert(!file_used && !count && !cache_bytes && !file_retired_count);
    assert(!munmap(raw, SPAN + PAGE));
    check_clock();
    puts("pager cleanup: alias and physical ownership survived failed publication, saturation and retry");
}

static void test_reader_saturation(int fd, const char *file)
{
    enum { DISTINCT = FILE_READERS + 1, JOIN = FILE_READERS, EXTRA, TOTAL };
    pthread_t workers[TOTAL];
    struct fault_request r[TOTAL];
    alarm(15);
    assert(!pthread_mutex_init(&vm, NULL));
    available = 2u << 30;
    file_limit = FILE_NORMAL_SLOTS;
    readable = 1;
    /* Earlier views left holes in the test arena. Restore the complete
     * reservation Wine supplies before a new view, or Linux mmap(NULL)
     * can place a pending reader's alias in a future MAP_FIXED target. */
    const size_t span = (DISTINCT + 1) * FILE_BLOCK + PAGE;
    void *arena = mmap(NULL, span, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(arena != MAP_FAILED);
    unsigned char *base = (void *)(((uintptr_t)arena + PAGE - 1) & ~(uintptr_t)(PAGE - 1));
    current = __wine_ps5_file_begin(base, (DISTINCT + 1) * FILE_BLOCK, 0, fd, file);
    assert(current && file_gates == FILE_READERS);
    block_reads();
    io.limit = (DISTINCT + 1) * FILE_BLOCK;
    for (unsigned i = 0; i < TOTAL; ++i) {
        unsigned block = i == JOIN ? 1 : i == EXTRA ? DISTINCT : i + 1;
        r[i] = (struct fault_request){base + block * FILE_BLOCK, -1};
        assert(!pthread_create(&workers[i], NULL, fault_worker, &r[i]));
        await_reads(i + 1, i == JOIN ? FILE_READERS : block);
    }

    /* The extra distinct read uses the synchronous fallback. Let it
     * finish first while the original pool and a joiner are blocked. */
    assert(pthread_mutex_trylock(&vm) == EBUSY);
    assert(!pthread_mutex_lock(&gate));
    io.limit = DISTINCT * FILE_BLOCK;
    assert(!pthread_cond_broadcast(&changed));
    assert(!pthread_mutex_unlock(&gate));
    assert(!pthread_join(workers[EXTRA], NULL) && !r[EXTRA].result);
    assert(!pthread_mutex_lock(&vm));
    assert(file_inflight == FILE_READERS && current->pins == FILE_READERS);
    assert(io.calls == DISTINCT && base[DISTINCT * FILE_BLOCK] == DISTINCT + 1);
    __wine_ps5_file_end(current);
    assert(fcntl(io.fd, F_GETFD) >= 0);
    current = __wine_ps5_file_begin(base, (DISTINCT + 1) * FILE_BLOCK, 32 * FILE_BLOCK, fd, file);
    assert(current && !__wine_ps5_file_fault(current, base + FILE_BLOCK));
    assert(base[FILE_BLOCK] == 34);
    assert(!pthread_mutex_unlock(&vm));
    resume_reads();
    for (unsigned i = 0; i <= JOIN; ++i) {
        assert(!pthread_join(workers[i], NULL) && r[i].result == -EAGAIN);
    }
    assert(fcntl(io.fd, F_GETFD) == -1 && errno == EBADF);
    assert(!file_inflight && !current->pins && file_used == 2 && base[FILE_BLOCK] == 34);
    for (unsigned i = 0; i < FILE_READERS; ++i)
        assert(!file_requests[i].refs && !file_requests[i].view);
    __wine_ps5_file_end(current);
    current = NULL;
    assert(!pthread_mutex_destroy(&vm));
    assert(!count && !file_used && !cache_bytes);
    assert(!munmap(arena, span));
    check_clock();
    alarm(0);
    puts("pager saturation: 16 pending reads and one join survived remap after synchronous overflow");
}

static void test_commit_pressure(unsigned char *base, int fd, const char *file)
{
    enum { SLOTS = POOL * PAGE / FILE_BLOCK, WINDOW = FILE_WINDOW * FILE_BLOCK };
    _Static_assert(SLOTS == FILE_MIN_SLOTS + FILE_WINDOW, "one reclaim window");
    int64_t next;
    available = 2u << 30;
    file_limit = FILE_NORMAL_SLOTS;
    file_park_limit = FILE_PARKED;
    struct file_cache_view *v = __wine_ps5_file_begin(base, SLOTS * FILE_BLOCK, 0, fd, file);
    assert(v);
    for (unsigned i = 1; i < SLOTS; ++i)
        assert(!__wine_ps5_file_fault(v, base + i * FILE_BLOCK));
    assert(count == POOL && file_used == SLOTS && v->fd >= 0);
    assert(sceKernelAllocateMainDirectMemory(PAGE, PAGE, MEMORY_TYPE, &next));
    uint64_t misses = cache_misses, errors = cache_errors;
    __wine_ps5_file_commit_pressure(WINDOW);
    assert(count == POOL && file_limit == FILE_NORMAL_SLOTS);

    available = 0;
    __wine_ps5_file_commit_pressure(WINDOW - PAGE);
    assert(count == POOL && file_limit == FILE_NORMAL_SLOTS);
    ++v->pins;
    __wine_ps5_file_commit_pressure(PAGE);
    assert(count == POOL && file_limit == SLOTS && !file_park_limit);
    --v->pins;
    ++v->changed.tv_sec;
    __wine_ps5_file_commit_pressure(WINDOW);
    assert(count == POOL);
    --v->changed.tv_sec;
    refuse_reservation = 1;
    __wine_ps5_file_commit_pressure(WINDOW);
    assert(count == POOL);
    refuse_reservation = 0;

    /* The first live block gets a second chance. The second's old VA
     * must stay revoked even if its physical release fails twice. */
    struct file_cache_slot *warm = &file_slots[file_hand - 1];
    warm->credit = FILE_WARM;
    unsigned warm_index = warm->index, cold = file_slots[warm->next - 1].index;
    fail_release = 1;
    __wine_ps5_file_commit_pressure(WINDOW);
    assert(file_slot_id(v, warm_index) && !file_slot_id(v, cold));
    assert(parked_count == 1 && count == POOL && cache_bytes == POOL * PAGE);
    __wine_ps5_file_commit_pressure(WINDOW);
    assert(parked_count == 1 && count == POOL && cache_errors == errors + 2);
    fail_release = 0;
    errno = EDOM;
    __wine_ps5_file_commit_pressure(WINDOW);
    assert(errno == EDOM && cache_misses == misses && !parked_count);
    assert(file_used == FILE_MIN_SLOTS && file_limit == FILE_MIN_SLOTS);
    assert(file_slot_id(v, warm_index) && base[warm_index * FILE_BLOCK] == warm_index + 1);
    assert(cache_bytes == POOL * PAGE - WINDOW && (size_t)count * PAGE == cache_bytes);
    check_clock();
    assert(!sceKernelAllocateMainDirectMemory(PAGE, PAGE, MEMORY_TYPE, &next));
    assert(!sceKernelReleaseDirectMemory(next, PAGE));
    assert(!__wine_ps5_file_fault(v, base + cold * FILE_BLOCK));
    assert(base[cold * FILE_BLOCK] == cold + 1 && base[(cold + 1) * FILE_BLOCK - 1] == cold + 1);
    __wine_ps5_file_end(v);
    assert(!count && !file_used && !cache_bytes);
    check_clock();
    puts("commit pressure: reclaimed 8 MiB without a miss, preserved warm blocks and recovered after release failure");
}

static void test_hot_floor(unsigned char *base, int fd, const char *file)
{
    enum { SLOTS = POOL * PAGE / FILE_BLOCK, WINDOW = FILE_WINDOW * FILE_BLOCK };
    const size_t mib = 1u << 20;
    available = 400 * mib;
    file_limit = FILE_MIN_SLOTS;
    file_hot = file_near = file_quiet = file_cool = 0;
    last_refaults = cache_refaults;
    struct file_cache_view *v = __wine_ps5_file_begin(base, SLOTS * FILE_BLOCK, 0, fd, file);
    assert(v);
    /* A 40 MiB loop cannot fit the ordinary 32 MiB pressure floor.
     * Two recent windows should let the entire set settle into RAM. */
    for (unsigned pass = 0; pass < 6; ++pass)
        for (unsigned i = 0; i < SLOTS; ++i) {
            unsigned char *p = base + (size_t)i * FILE_BLOCK;
            assert(!__wine_ps5_file_fault(v, p) && p[1] == i + 1);
        }
    assert(file_hot == 2 && file_limit >= SLOTS && file_used == SLOTS && count == POOL);
    uint64_t before = cache_misses;
    for (unsigned i = 0; i < SLOTS; ++i)
        assert(!__wine_ps5_file_fault(v, base + i * FILE_BLOCK));
    assert(cache_misses == before);
    __wine_ps5_file_commit_pressure(WINDOW);
    assert(count == POOL && file_hot == 2);
    assert(!__wine_ps5_file_gpu_pressure(400 * mib, 464 * mib + 1));
    assert(file_hot == 2 && !file_cool && count == POOL);
    /* The urgent path must protect pinned, stale and recently used data. */
    ++v->pins;
    assert(!__wine_ps5_file_gpu_pressure(400 * mib, 464 * mib));
    assert(!file_hot && file_cool == 4 && count == POOL);
    --v->pins;
    ++v->changed.tv_sec;
    assert(!__wine_ps5_file_gpu_pressure(SIZE_MAX, 0));
    assert(count == POOL);
    --v->changed.tv_sec;
    for (unsigned i = 0; i < SLOTS; ++i)
        file_slots[file_slot_id(v, i) - 1].credit = FILE_WARM;
    __wine_ps5_file_gpu_pressure(400 * mib, 0);
    assert(count == POOL);
    for (unsigned i = 0; i < SLOTS; ++i)
        file_slots[file_slot_id(v, i) - 1].credit = 0;
    file_slots[file_slot_id(v, 0) - 1].credit = FILE_WARM;
    errno = EDOM;
    __wine_ps5_file_gpu_pressure(400 * mib, 0);
    assert(errno == EDOM && file_used < SLOTS && file_used >= FILE_MIN_SLOTS);
    assert(file_slot_id(v, 0) && cache_misses == before && *base == 1);
    for (unsigned i = 0; i < 4; ++i) {
        file_near = FILE_WINDOW;
        assert(file_sample_floor(available, FILE_WINDOW) == FILE_MIN_SLOTS);
    }
    for (unsigned i = 0; i < 3; ++i)
        assert(file_sample_floor(available, FILE_WINDOW) == FILE_MIN_SLOTS); /* long distance */
    file_near = FILE_WINDOW;
    assert(file_sample_floor(available, FILE_WINDOW) == FILE_MIN_SLOTS);
    file_near = FILE_WINDOW;
    assert(file_sample_floor(available, FILE_WINDOW) == FILE_HOT_SLOTS);
    assert(file_floor(256 * mib) == FILE_HOT_SLOTS);
    assert(file_sample_floor(available, 0) == FILE_HOT_SLOTS);
    assert(file_sample_floor(available, 0) == FILE_HOT_SLOTS);
    assert(file_sample_floor(available, 0) == FILE_MIN_SLOTS);
    file_hot = 2;
    assert(file_floor(256 * mib - 1) == FILE_MIN_SLOTS && !file_hot);
    __wine_ps5_file_end(v);
    assert(!count && !cache_bytes && !file_used);
    check_clock();
    puts("hot file floor: 40 MiB repeat pass without I/O, hysteresis and bounded GPU reclaim passed");
}

static void test_scan_pressure(unsigned char *base, int fd, const char *file)
{
    enum { SLOTS = 180, PASSES = 8 };
    const size_t mib = 1u << 20;
    file_limit = FILE_MIN_SLOTS;
    file_cool = file_recent = 0;
    available = 148 * mib;
    cache_misses = (cache_misses + FILE_WINDOW - 1) / FILE_WINDOW * FILE_WINDOW;
    last_refaults = cache_refaults;
    struct file_cache_view *v = __wine_ps5_file_begin(base, SLOTS * FILE_BLOCK, 0, fd, file);
    assert(v);
    uint64_t before = 0;
    for (unsigned pass = 0; pass < PASSES + 2; ++pass) {
        if (pass == 2) before = cache_misses;
        for (unsigned i = 0; i < SLOTS; ++i) {
            unsigned char *p = base + i * FILE_BLOCK;
            assert(!__wine_ps5_file_fault(v, p));
            assert(p[1] == i + 1 && p[FILE_BLOCK - 1] == i + 1);
            assert(file_limit == FILE_MIN_SLOTS && cache_bytes <= FILE_MIN_SLOTS * FILE_BLOCK);
        }
        check_clock();
    }
    assert(cache_misses - before < (uint64_t)SLOTS * PASSES * 3 / 4);
    assert(file_scan == 2 && file_used == FILE_MIN_SLOTS);
    printf("file scan: %llu reads for %u requests in 32 MiB\n",
           (unsigned long long)(cache_misses - before), SLOTS * PASSES);
    for (unsigned n = 0; n < 3; ++n) {
        file_near = 0;
        assert(file_sample_floor(available, 0) == FILE_MIN_SLOTS);
        assert(file_scan == (n == 2 ? 0u : 2u));
    }

    for (unsigned i = 0; i < file_initialized; ++i)
        if (file_slots[i].view) file_slots[i].credit = FILE_WARM;
    __wine_ps5_file_gpu_pressure(16 * mib, 32 * mib);
    assert(!file_urgent && file_used == FILE_MIN_SLOTS);
    available = 29 * mib;
    ++v->pins;
    __wine_ps5_file_gpu_pressure(16 * mib + 128, available);
    assert(file_urgent && file_used == FILE_MIN_SLOTS);
    --v->pins;
    ++v->changed.tv_sec;
    __wine_ps5_file_gpu_pressure(16 * mib + 128, available);
    assert(file_used == FILE_MIN_SLOTS);
    --v->changed.tv_sec;
    size_t clean = 0;
    for (unsigned i = 0; i < 8 && file_used > FILE_URGENT_SLOTS; ++i)
        clean += __wine_ps5_file_gpu_pressure(16 * mib + 128, available);
    assert(clean == (FILE_MIN_SLOTS - FILE_URGENT_SLOTS) * FILE_BLOCK);
    assert(file_limit == FILE_URGENT_SLOTS && file_used == FILE_URGENT_SLOTS);
    assert(cache_bytes == 24 * mib && count * PAGE == (int)cache_bytes);
    __wine_ps5_file_gpu_pressure(16 * mib + 128, 0);
    assert(file_used == FILE_URGENT_SLOTS);
    for (unsigned i = 0; i < SLOTS; ++i) {
        unsigned char *p = base + i * FILE_BLOCK;
        assert(!__wine_ps5_file_fault(v, p) && p[1] == i + 1);
        assert(cache_bytes <= 24 * mib);
    }
    assert(file_sample_floor(96 * mib, 0) == FILE_URGENT_SLOTS);
    assert(file_sample_floor(95 * mib, 0) == FILE_URGENT_SLOTS);
    assert(file_sample_floor(96 * mib, 0) == FILE_URGENT_SLOTS);
    assert(file_sample_floor(96 * mib, 0) == FILE_MIN_SLOTS);
    assert(file_limit == FILE_MIN_SLOTS && cache_bytes == 24 * mib);
    __wine_ps5_file_end(v);
    assert(!file_scan && !file_urgent && !count && !file_used && !cache_bytes);
    check_clock();
}

static void test_emergency_cache(unsigned char *base, int fd, const char *file)
{
    const size_t mib = 1u << 20;
    available = 7 * mib;
    file_limit = FILE_URGENT_SLOTS;
    file_urgent = 1;
    file_relief = 0;
    file_park_limit = 0;
    struct file_cache_view *v = __wine_ps5_file_begin(base, FILE_URGENT_SLOTS * FILE_BLOCK, 0, fd, file);
    assert(v);
    for (unsigned i = 1; i < FILE_URGENT_SLOTS; ++i)
        assert(!__wine_ps5_file_fault(v, base + i * FILE_BLOCK));
    assert(file_used == FILE_URGENT_SLOTS && cache_bytes == 24 * mib && !parked_count);
    for (unsigned i = 0; i < file_initialized; ++i)
        if (file_slots[i].view) file_slots[i].credit = FILE_WARM;
    assert(!__wine_ps5_file_emergency(0));
    ++v->pins;
    assert(!__wine_ps5_file_emergency(SIZE_MAX));
    --v->pins;
    ++v->modified.tv_sec;
    assert(!__wine_ps5_file_emergency(SIZE_MAX));
    --v->modified.tv_sec;
    refuse_reservation = 1;
    assert(!__wine_ps5_file_emergency(SIZE_MAX));
    refuse_reservation = 0;
    assert(file_used == FILE_URGENT_SLOTS && file_limit == FILE_URGENT_SLOTS);

    fail_release = 1;
    assert(!__wine_ps5_file_emergency(SIZE_MAX));
    assert(parked_count == 1 && cache_bytes == 24 * mib);
    assert(!__wine_ps5_file_emergency(1));
    fail_release = 0;
    assert(__wine_ps5_file_emergency(1) == FILE_BLOCK);
    assert(!parked_count && cache_bytes == 24 * mib - FILE_BLOCK);
    /* R88 split attempt held 20,643,840 of 33,554,432 bytes. */
    size_t deficit = 33554432 - 20643840;
    size_t given = 0;
    errno = EDOM;
    for (unsigned i = 0; i < 8 && given < deficit; ++i) {
        int before = count;
        size_t returned = __wine_ps5_file_emergency(deficit - given);
        assert(errno == EDOM && returned == (size_t)(before - count) * PAGE);
        given += returned;
    }
    assert(given >= deficit && given - deficit < FILE_BLOCK);
    assert(file_used == file_limit && cache_bytes == (size_t)count * PAGE);
    size_t cap = cache_bytes;
    for (unsigned i = 0; i < FILE_URGENT_SLOTS; ++i) {
        unsigned char *p = base + i * FILE_BLOCK;
        assert(!__wine_ps5_file_fault(v, p) && p[1] == i + 1 && p[FILE_BLOCK-1] == i + 1);
        assert(cache_bytes == cap);
    }
    for (unsigned i = 0; i < 8 && file_used > FILE_WINDOW; ++i)
        __wine_ps5_file_emergency(SIZE_MAX);
    assert(file_used == FILE_WINDOW && file_limit == FILE_WINDOW);
    assert(!__wine_ps5_file_emergency(SIZE_MAX));
    assert(file_sample_floor(96 * mib, 0) == FILE_WINDOW);
    assert(file_sample_floor(95 * mib, 0) == FILE_WINDOW);
    assert(file_sample_floor(96 * mib, 0) == FILE_WINDOW);
    assert(file_sample_floor(96 * mib, 0) == FILE_MIN_SLOTS);
    assert(!file_urgent && file_limit == FILE_MIN_SLOTS);
    __wine_ps5_file_end(v);
    assert(!count && !file_used && !cache_bytes);
    check_clock();
    printf("Emergency file recovery freed %zu KiB for %zu KiB shortage, preserved pins and restored hysteresis\n",
           given >> 10, deficit >> 10);
}

static void test_distant_scan(unsigned char *base, int fd, const char *file)
{
    enum { SLOTS = 176, PASSES = 6 };
    const size_t bytes = SLOTS * FILE_BLOCK;
    void *raw = mmap(NULL, bytes + PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(raw != MAP_FAILED);
    unsigned char *areas[] = {base, (void *)(((uintptr_t)raw + PAGE - 1) & ~(uintptr_t)(PAGE - 1))};
    struct file_cache_view *views[2];
    available = 7u << 20;
    file_limit = FILE_URGENT_SLOTS;
    file_urgent = 1;
    file_recent = file_relief = 0;
    cache_misses = (cache_misses + FILE_WINDOW - 1) / FILE_WINDOW * FILE_WINDOW;
    last_refaults = cache_refaults;
    for (unsigned j = 0; j < 2; ++j) {
        views[j] = __wine_ps5_file_begin(areas[j], bytes, 0, fd, file);
        assert(views[j]);
    }
    uint64_t before = 0;
    for (unsigned pass = 0; pass < PASSES + 2; ++pass) {
        if (pass == 2) before = cache_misses;
        for (unsigned j = 0; j < 2; ++j) {
            for (unsigned i = 0; i < SLOTS; ++i) {
                unsigned char *p = areas[j] + i * FILE_BLOCK;
                assert(!__wine_ps5_file_fault(views[j], p) && p[1] == i+1);
                assert(cache_bytes <= 24u << 20);
            }
        }
        check_clock();
    }
    printf("Distant file cycle: %llu reads for %u requests in 24 MiB\n",
           (unsigned long long)(cache_misses - before), 2 * SLOTS * PASSES);
    assert(file_scan == 2 && cache_misses - before < 2 * SLOTS * PASSES * 9 / 10);
    for (unsigned j = 0; j < 2; ++j) __wine_ps5_file_end(views[j]);
    assert(!count && !file_used && !cache_bytes && !file_urgent);
    assert(!munmap(raw, bytes + PAGE));
}

static void test_emergency_cycle(unsigned char *base, int fd, const char *file)
{
    enum { SLOTS = 56, PASSES = 16 };
    file_limit = FILE_WINDOW;
    file_urgent = 1;
    file_park_limit = file_recent = file_relief = 0;
    available = 8u << 20;
    cache_misses = (cache_misses + FILE_WINDOW - 1) / FILE_WINDOW * FILE_WINDOW;
    last_refaults = cache_refaults;
    struct file_cache_view *v = __wine_ps5_file_begin(base, SLOTS * FILE_BLOCK, 0, fd, file);
    assert(v);
    uint64_t start = 0;
    unsigned walks = 0;
    for (unsigned pass = 0; pass < PASSES + 4; ++pass) {
        if (pass == 4) { start = cache_misses; walks = capacity_walks; }
        for (unsigned j = 0; j < SLOTS; ++j) {
            unsigned char *p = base + j * FILE_BLOCK;
            assert(!__wine_ps5_file_fault(v, p));
            assert(*p == (j == 3 ? 'Z' : j + 1) && p[FILE_BLOCK - 1] == j + 1);
            assert(cache_bytes <= FILE_WINDOW * FILE_BLOCK && file_limit == FILE_WINDOW);
        }
        check_clock();
    }
    printf("Emergency cycle: %llu reads for %u requests, %u capacity walks, 8 MiB maximum\n",
           (unsigned long long)(cache_misses - start), SLOTS * PASSES, capacity_walks - walks);
    assert(file_scan == 2 && file_used == FILE_WINDOW);
    assert(cache_misses - start < SLOTS * PASSES * 9 / 10);
    assert(capacity_walks - walks < (cache_misses - start) / (2 * FILE_WINDOW));
    available = 160u << 20;
    for (unsigned k = 0; k < 8 * SLOTS && file_urgent; ++k)
        assert(!__wine_ps5_file_fault(v, base + (k % SLOTS) * FILE_BLOCK));
    assert(!file_urgent && !file_pressure_park && file_limit == FILE_MIN_SLOTS);
    __wine_ps5_file_end(v);
    assert(!count && !cache_bytes && !file_used);
}

int main(void)
{
    test_budget();
    test_uncertain_budget();
    enum { BLOCKS = 192, LENGTH = BLOCKS * FILE_BLOCK + 173 };
    char tmp[] = "/tmp/pc5-pager-XXXXXX", folder[256], file[512];
    assert(mkdtemp(tmp));
    snprintf(folder, sizeof(folder), "%s/Game Data", tmp);
    assert(!mkdir(folder, 0700));
    snprintf(file, sizeof(file), "%s/world.pak", folder);
    int fd = open(file, O_RDWR | O_CREAT | O_EXCL, 0600);
    assert(fd >= 0);
    static unsigned char block[FILE_BLOCK];
    for (int i = 0; i <= BLOCKS; i++) {
        size_t size = i < BLOCKS ? FILE_BLOCK : 173;
        memset(block, i + 1, size);
        assert(write(fd, block, size) == (ssize_t)size);
    }
    phys = memfd_create("pool", 0);
    assert(phys >= 0 && !ftruncate(phys, POOL * PAGE));
    const size_t reserve = LENGTH + PAGE * 2;
    void *raw = mmap(NULL, reserve, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(raw != MAP_FAILED);
    unsigned char *base = (void *)(((uintptr_t)raw + PAGE - 1) & ~(uintptr_t)(PAGE - 1));
    assert(!__wine_ps5_file_begin(base, LENGTH, 0, fd, "/unrelated.bin"));
    assert(!__wine_ps5_file_begin(base, PAGE, 0, fd, file));
    available = 2u << 30;
    fail_publication = 1;
    assert(!__wine_ps5_file_begin(base, LENGTH, 0, fd, file) && !count);
    fail_publication = 0;
    struct file_cache_view *view = __wine_ps5_file_begin(base, LENGTH, 0, fd, file);
    assert(view && *base == 1 && count == 16);
#if PC5_TRACE
    /* Both initial preads ran, even though publishing the first one failed. */
    assert(pager_first == 2 && pager_calls == 2 && pager_bytes == 2 * FILE_BLOCK);
    assert(!pager_open_fail && !pager_read_fail);
#endif
    uint64_t reads = cache_misses;
    assert(!__wine_ps5_file_fault(view, base) && cache_misses == reads);
#if PC5_TRACE
    assert(pager_calls == 2 && pager_bytes == 2 * FILE_BLOCK);
#endif
    for (int i = 1; i <= BLOCKS; ++i) {
        unsigned char *p = base + (size_t)i * FILE_BLOCK;
        assert(!__wine_ps5_file_fault(view, p) && p[0] == i + 1);
        assert(p[i == BLOCKS ? 172 : FILE_BLOCK - 1] == i + 1);
        assert(count <= POOL && cache_bytes == (size_t)count * PAGE);
        if (i == BLOCKS) assert(!p[173] && !p[PAGE - 1]);
    }
    assert(cache_evictions && !file_slot_id(view, 0));
#if PC5_TRACE
    assert(pager_calls == BLOCKS + 2 && pager_bytes == LENGTH + FILE_BLOCK);
    assert(pager_prepare_ns && pager_read_ns && pager_publish_ns);
#endif
    assert(!__wine_ps5_file_fault(view, base) && *base == 1 && cache_refaults);
    assert(__wine_ps5_file_fault(view, base + LENGTH));
    available = 16u << 20;
    unsigned initial = file_limit;
    for (int i = 0; i < BLOCKS; ++i) {
        unsigned char *p = base + (size_t)i * FILE_BLOCK;
        assert(!__wine_ps5_file_fault(view, p) && *p == i + 1);
    }
    assert(file_limit < initial);
    __wine_ps5_file_end(view);
    assert(!count && !file_used && !cache_bytes);
    check_clock();
    for (int i = 0; i < FILE_HANDLES; ++i) assert(!file_handles[i]);

    /* Keep the budget smaller than the physical pool. A streaming workload
     * must transfer ownership of each victim exactly once without allocating
     * physical storage for the next block or exposing stale bytes. */
    available = 768u << 20;
    file_limit = 4;
    view = __wine_ps5_file_begin(base, LENGTH, 0, fd, file);
    assert(view);
    for (unsigned i = 1; i < file_limit; ++i)
        assert(!__wine_ps5_file_fault(view, base + i * FILE_BLOCK));
    unsigned allocations = allocation_calls, releases = released;
    assert(cache_bytes == file_limit * FILE_BLOCK);
    /* Cross the tag's timestamp wrap between eviction and reuse. */
    uint64_t old_evictions = cache_evictions;
    cache_evictions = FILE_EVICTED - 2;
    for (int i = 4; i < BLOCKS; ++i) {
        unsigned char *p = base + (size_t)i * FILE_BLOCK;
        assert(!__wine_ps5_file_fault(view, p));
        assert(p[0] == i + 1 && p[FILE_BLOCK - 1] == i + 1);
        assert(cache_bytes == 4u * FILE_BLOCK && file_used == 4);
    }
    assert(allocation_calls == allocations && released == releases);
    assert(view->slots[0] == UINT32_MAX && !file_slot_id(view, 0));
    printf("pager reuse: %u consecutive full blocks, zero allocations or releases after warmup\n", BLOCKS - 4);
    /* A failed reservation may not cause reuse of a still reachable block. */
    refuse_reservation = 1;
    assert(__wine_ps5_file_fault(view, base));
    assert(!file_slot_id(view, 0) && file_used == 4 && count == 64);
    check_clock();
    for (int i = BLOCKS - 4; i < BLOCKS; ++i)
        assert(file_slot_id(view, i) && base[(size_t)i * FILE_BLOCK] == i + 1);
    refuse_reservation = 0;
    fail_publication = 1;
    file_recent = 0;
    assert(__wine_ps5_file_fault(view, base));
    assert(!file_recent && view->slots[0] == UINT32_MAX && file_used == 3 && count == 48);
    check_clock();
    fail_publication = 0;
    assert(!__wine_ps5_file_fault(view, base) && *base == 1);
    assert(file_recent == 1 && file_slot_id(view, 0));
    /* Refault statistics still include distant reads. They should not
     * cause a loan even when this file is scanned many times. */
    file_recent = 0;
    cache_evictions += FILE_SLOTS;
    uint64_t old_refaults = cache_refaults;
    assert(!__wine_ps5_file_fault(view, base + FILE_BLOCK) && base[FILE_BLOCK] == 2);
    assert(!file_recent && cache_refaults == old_refaults + 1);
    cache_evictions = old_evictions + (cache_evictions - (FILE_EVICTED - 2) - FILE_SLOTS);
    __wine_ps5_file_end(view);
    assert(!count && !file_used && !cache_bytes);
    file_limit = FILE_SLOTS;
    /* View padding beyond EOF can span the final block boundary. */
    size_t end_of_data = 2u * FILE_BLOCK - 37;
    assert(!__wine_ps5_file_begin(base + 1, LENGTH, 0, fd, file));
    assert(!__wine_ps5_file_begin(base, end_of_data + PAGE, LENGTH - end_of_data, fd, file));
    view = __wine_ps5_file_begin(base, end_of_data + PAGE - 1, LENGTH - end_of_data, fd, file);
    assert(view);
    assert(!__wine_ps5_file_fault(view, base + end_of_data - 1));
    assert(base[end_of_data - 1] == BLOCKS + 1 && !base[end_of_data]);
    assert(!__wine_ps5_file_fault(view, base + 2 * FILE_BLOCK));
    for (size_t k = 0; k < PAGE; ++k) assert(!base[2 * FILE_BLOCK + k]);
    assert(file_fill(view, 3, fd) < 0);
    __wine_ps5_file_end(view);
    assert(!count && !file_used && !cache_bytes);
    check_clock();

    test_map_pressure(base, fd, file);
    test_retired_fills(fd, file);
    /* A same-size rewrite in the same second invalidates a parked fd. */
    test_parked(base, fd, file);
    test_parallel_faults(base, fd, file);
    test_reader_saturation(fd, file);
    test_commit_pressure(base, fd, file);
    test_hot_floor(base, fd, file);
    test_scan_pressure(base, fd, file);
    test_emergency_cache(base, fd, file);
    test_distant_scan(base, fd, file);
    test_emergency_cycle(base, fd, file);
    struct timespec when[2] = {{.tv_sec = 100}, {.tv_sec = 100, .tv_nsec = 1}};
    assert(!futimens(fd, when));
    view = __wine_ps5_file_begin(base, LENGTH, 0, fd, file);
    assert(view);
    file_close(view);
    when[1].tv_nsec++;
    assert(!futimens(fd, when));
    assert(__wine_ps5_file_fault(view, base + FILE_BLOCK) && !view->slots[1]);
    __wine_ps5_file_end(view);
    assert(!count && !file_used && !cache_bytes);
    view = __wine_ps5_file_begin(base, 2 * FILE_BLOCK, FILE_BLOCK, fd, file);
    assert(view && *base == 2);
    file_close(view);
    assert(!unlink(file));
    int replacement = open(file, O_CREAT | O_WRONLY | O_EXCL, 0600);
    assert(replacement >= 0 && !ftruncate(replacement, LENGTH));
    assert(__wine_ps5_file_fault(view, base + FILE_BLOCK) && !view->slots[1]);
    __wine_ps5_file_end(view);
    assert(!count && !file_used && !cache_bytes);
    check_clock();
#if PC5_TRACE
    assert(pager_open_fail == 2 && pager_read_fail == 1);
#elif defined(PC5_TRACE)
    assert(!cache_slow && !cache_time_us && !cache_worst_us);
#endif
    close(phys);
    close(fd);
    close(replacement);
    assert(!munmap(raw, reserve));
    assert(!unlink(file) && !rmdir(folder) && !rmdir(tmp));
    printf("file cache: %llu reads, %llu evictions, %llu refaults, no retained pages or descriptors\n",
           (unsigned long long)cache_misses, (unsigned long long)cache_evictions,
           (unsigned long long)cache_refaults);
    return 0;
}
