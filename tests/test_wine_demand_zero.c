/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

typedef int BOOL;
typedef uintptr_t UINT_PTR;
typedef size_t SIZE_T;
typedef uint64_t ULONG64;
typedef unsigned char BYTE;
enum { FALSE, TRUE, VPROT_READ = 1, VPROT_WRITE = 2, VPROT_GUARD = 16, VPROT_COMMITTED = 32,
       host_page_size = 16384, host_page_mask = 16383, PAGES = 128, LENGTH = PAGES * host_page_size };
#define DECLSPEC_EXPORT
#define ROUND_ADDR(p,mask) ((char *)((uintptr_t)(p) & ~(uintptr_t)(mask)))
/* Span a real protection-cache leaf boundary (one GiB at 16 KiB/page).
 * Page contents stay in a separate test array, no fixed Linux mappings. */
static char *const start = (char *)((UINT_PTR)0x240000000ULL - LENGTH / 2);
static const UINT_PTR user_space_limit = 1ull << 46;
static unsigned char guest[PAGES], contents[PAGES], live[PAGES];
static unsigned attempts, budget = PAGES, max_pages = 16;
static int force_exec_prot, use_kernel_writewatch, reserved = 1;
struct file_view { unsigned protect; BOOL private; void *base; SIZE_T size; };
static BOOL is_view_valloc(struct file_view *view) { return view->private; }
static int mmap_is_in_reserved_area(void *p, size_t n) { (void)p; (void)n; return reserved; }
static unsigned index_for(const void *p)
{
    UINT_PTR offset = (UINT_PTR)p - (UINT_PTR)start;
    assert(offset < LENGTH && !(offset & host_page_mask));
    return offset / host_page_size;
}
static void set_page_vprot(void *p, SIZE_T n, BYTE value)
{
    memset(guest + index_for(p), value, n / host_page_size);
}
static BYTE get_host_page_vprot(const void *p) { return guest[index_for(p)]; }
static pthread_mutex_t virtual_mutex = PTHREAD_MUTEX_INITIALIZER;
static void server_enter_uninterrupted_section(pthread_mutex_t *m, sigset_t *s)
{
    (void)s;
    assert(!pthread_mutex_lock(m));
}
static void server_leave_uninterrupted_section(pthread_mutex_t *m, sigset_t *s)
{
    (void)s;
    assert(!pthread_mutex_unlock(m));
}
#include "zero.inc"

int __wine_ps5_zero_commit(void *p, size_t n)
{
    unsigned i = index_for(p), pages = n / host_page_size;
    assert(pages && pages <= 16 && i + pages <= PAGES && !(n & host_page_mask));
    ++attempts;
    if (pages > budget || pages > max_pages) return -1;
    budget -= pages;
    while (pages--) {
        assert(!live[i] && guest[i] == PS5_ZERO_RW);
        live[i] = 1;
        contents[i++] = 0;
    }
    return 0;
}

static void *prepare(void *p)
{
    assert(__wine_ps5_prepare_host_access(p, 16 * host_page_size));
    return NULL;
}

int main(void)
{
    struct file_view view = {VPROT_READ | VPROT_WRITE, TRUE, start, LENGTH};
    const size_t page = host_page_size;
    memset(contents, 0xa5, sizeof(contents));
    assert(!ps5_zero_mark(&view, start, LENGTH));
    host_prot_record(start, LENGTH, HOST_PROT_KNOWN | PROT_NONE);
    assert(!ps5_zero_mark(&view, start + 1, LENGTH));
    assert(!ps5_zero_mark(&view, start, page));
    view.private = FALSE;
    assert(!ps5_zero_mark(&view, start, LENGTH));
    view.private = TRUE;
    view.protect |= VPROT_GUARD;
    assert(!ps5_zero_mark(&view, start, LENGTH));
    view.protect &= ~VPROT_GUARD;
    reserved = 0;
    assert(!ps5_zero_mark(&view, start, LENGTH));
    reserved = 1;
    assert(ps5_zero_mark(&view, start, LENGTH));
    assert(!ps5_zero_mark(&view, start, LENGTH));
    assert(!attempts && ps5_zero_pending(start) && ps5_zero_pending(start + LENGTH - page));
    assert(__wine_ps5_prepare_host_access(start, 0) && !attempts);
    assert(!__wine_ps5_prepare_host_access((void *)(UINTPTR_MAX - 3), page));
    assert(!__wine_ps5_prepare_host_access((void *)(user_space_limit - 3), page));
    assert(__wine_ps5_prepare_host_access((void *)user_space_limit, page) && !attempts);
    /* Crossing a protection-cache leaf at the very last byte needs two pages. */
    assert(__wine_ps5_prepare_host_access(start + LENGTH / 2 - 1, 2));
    assert(live[63] && live[64] && !live[62] && !live[65]);
    const void *retry_page = NULL, *retry_pc = NULL;
    const void *published = start + 63 * page;
    assert(ps5_zero_peer(published, start, &retry_page, &retry_pc));
    assert(!ps5_zero_peer(published, start, &retry_page, &retry_pc));
    assert(!ps5_zero_peer(start, start, &retry_page, &retry_pc));
    assert(ps5_zero_peer(published, start + 1, &retry_page, &retry_pc));
    contents[63] = 0x5a;
    assert(__wine_ps5_prepare_host_access(start + 62 * page, 4 * page));
    assert(live[62] && live[65] && contents[63] == 0x5a);
    unsigned before = attempts;
    assert(!ps5_zero_fill(start + 63 * page, page) && attempts == before);
    /* A full pool fails immediately, with a bounded fallback to one page. */
    budget = 0;
    assert(!__wine_ps5_prepare_host_access(start, 4 * page));
    assert(attempts - before <= 2 && !live[0] && ps5_zero_pending(start));
    budget = 1;
    assert(!__wine_ps5_prepare_host_access(start, 4 * page));
    assert(live[0] && !live[1]);
    contents[0] = 0x7f;
    budget = PAGES;
    max_pages = 1;
    assert(__wine_ps5_prepare_host_access(start, 4 * page));
    assert(contents[0] == 0x7f && live[3] && !live[4]);
    max_pages = 16;
    guest[5] |= VPROT_GUARD;
    assert(!__wine_ps5_prepare_host_access(start + 4 * page, 3 * page));
    assert(live[4] && !live[5] && !live[6]);
    guest[5] = PS5_ZERO_RW;
    pthread_t threads[16];
    before = attempts;
    for (unsigned i = 0; i < 16; ++i) assert(!pthread_create(&threads[i], NULL, prepare, start + 80 * page));
    for (unsigned i = 0; i < 16; ++i) assert(!pthread_join(threads[i], NULL));
    assert(attempts == before + 1 && live[80] && live[95] && !live[96]);
    assert(__wine_ps5_prepare_host_access(start + LENGTH - 1, 1));
    assert(live[PAGES - 1] && !live[PAGES - 2]);
    assert(__wine_ps5_prepare_host_access(start, LENGTH));
    for (unsigned i = 0; i < PAGES; ++i) assert(live[i] && !ps5_zero_pending(start + i * page));
    assert(contents[63] == 0x5a && contents[0] == 0x7f);
    puts("Wine demand-zero passed cross-leaf preparation, budgets, retry, guard and 16 concurrent imports");
    return 0;
}
