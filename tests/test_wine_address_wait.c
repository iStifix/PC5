/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>
#include <stddef.h>
#include <string.h>
typedef uint8_t UCHAR;
typedef uint16_t USHORT;
typedef uint32_t ULONG, DWORD;
typedef uint64_t ULONG64;
typedef uintptr_t ULONG_PTR, DWORD_PTR;
typedef size_t SIZE_T;
typedef int BOOL, NTSTATUS, LONG;
typedef int64_t LARGE_INTEGER;
typedef void *HANDLE;
enum { FALSE, TRUE, STATUS_SUCCESS=0, STATUS_ALERTED=11, STATUS_TIMEOUT=12, STATUS_INVALID_PARAMETER=13 };
#define WINAPI
#define TRACE(...) ((void)0)
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define DECLSPEC_ALIGN(n) __attribute__((aligned(n)))
#define YieldProcessor() ((void)0)
#define ReadNoFence(p) __atomic_load_n(p,__ATOMIC_RELAXED)
#define WriteRelease(p,v) __atomic_store_n(p,v,__ATOMIC_RELEASE)
#define InterlockedCompareExchange(p,v,e) __sync_val_compare_and_swap(p,e,v)
#define CONTAINING_RECORD(ptr,type,field) ((type *)((char *)(ptr)-offsetof(type,field)))
#define GetCurrentThreadId() ((DWORD)1)
#ifdef __x86_64__
#define _WIN64
#endif
static unsigned woke[520], woke_count;
static unsigned single_calls, group_calls;
static void check_detach_order(void);
static NTSTATUS NtAlertThreadByThreadId(HANDLE tid)
{
    ++single_calls;
    assert(woke_count < ARRAY_SIZE(woke));
    woke[woke_count++] = (unsigned)(uintptr_t)tid;
    return STATUS_SUCCESS;
}
static void NtAlertMultipleThreadByThreadId(HANDLE *tids, unsigned count, void *arg1, void *arg2)
{
    ++group_calls;
    check_detach_order();
    (void)arg1;
    (void)arg2;
    for (unsigned i=0; i<count; ++i) NtAlertThreadByThreadId(tids[i]);
}
static NTSTATUS NtWaitForAlertByThreadId(const void *addr, const LARGE_INTEGER *timeout)
{
    (void)addr;
    (void)timeout;
    return STATUS_TIMEOUT;
}

#include "address_wait.inc"

static struct futex_entry *next_group;
static struct futex_entry replacement;
static const void *group_addr;
static int cancel_last;
static void enqueue(struct futex_entry *entry, const void *addr, DWORD tid);

static void check_detach_order(void)
{
    /* The previous group can take arbitrarily long to signal. A waiter
     * must still own the next stack record until its tid has been read. */
    if (next_group) {
        struct futex_queue *queue = get_futex_queue(group_addr);
        assert(next_group->addr == group_addr);
        assert(queue->lock != -1);
        if (cancel_last) {
            /* A timeout during the first alert removes its own stack entry
             * under the queue lock. A new arrival belongs to the next wake. */
            lock_futex_queue(queue);
            list_remove(&next_group->entry);
            next_group->addr = NULL;
            unlock_futex_queue(queue);
            enqueue(&replacement, group_addr, 512);
        }
        next_group = NULL;
    }
}

static void enqueue(struct futex_entry *entry, const void *addr, DWORD tid)
{
    struct futex_queue *q = get_futex_queue(addr);
    lock_futex_queue(q);
    if (!q->queue.next) list_init(&q->queue);
    entry->tid = tid;
    entry->addr = addr;
    list_add_tail(&q->queue,&entry->entry);
    unlock_futex_queue(q);
}

int main(void)
{
    uint64_t word = 0, unequal = 1;
    LARGE_INTEGER poll = 0;
    for (unsigned width=1; width<=8; width*=2) {
        assert(RtlWaitOnAddress(&word,&unequal,width,&poll) == STATUS_SUCCESS);
        assert(RtlWaitOnAddress(&word,&word,width,&poll) == STATUS_TIMEOUT);
    }
    assert(RtlWaitOnAddress(&word,&word,3,&poll) == STATUS_INVALID_PARAMETER);
    assert(list_empty(&get_futex_queue(&word)->queue));

    /* An unrelated address in the same queue must stay asleep, and the
     * oldest waiter on one address must be removed by the first wake. */
    assert(!address_waiters(&word));
    struct futex_queue *queue = get_futex_queue(&word);
    lock_futex_queue(queue);
    assert(address_waiters(&word));
    unlock_futex_queue(queue);
    assert(!address_waiters(&word));
    struct futex_entry entries[4];
    const void *same = &word, *other = NULL;
    for (uintptr_t i=1; i<=65536; ++i) {
        const void *candidate = (const void *)((uintptr_t)same+i);
        if (get_futex_queue(candidate) == get_futex_queue(same)) {
            other = candidate;
            break;
        }
    }
    assert(other);
    enqueue(&entries[0], same, 4);
    enqueue(&entries[1], other, 8);
    enqueue(&entries[2], same, 12);
    enqueue(&entries[3], same, 16);
    assert(address_waiters(same));
    RtlWakeAddressSingle(same);
    assert(woke_count==1 && woke[0]==4);
    RtlWakeAddressAll(same);
    assert(woke_count==3 && woke[1]==12 && woke[2]==16);
    assert(entries[1].addr==other && address_waiters(other));
    RtlWakeAddressAll(same);
    assert(woke_count == 3 && entries[1].addr == other && address_waiters(other));
    RtlWakeAddressAll(other);
    assert(woke_count==4 && woke[3]==8);
    assert(list_empty(&get_futex_queue(same)->queue));

    assert(!address_waiters(same));
    group_addr = same;
    struct futex_entry group[257];
    woke_count = single_calls = group_calls = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(group); ++i)
        enqueue(&group[i], same, i + 1);
    next_group = &group[256];
    RtlWakeAddressAll(same);
    assert(!next_group && woke_count == 257 && single_calls == 257 && group_calls == 1);
    for (unsigned i = 0; i < ARRAY_SIZE(group); ++i)
        assert(woke[i] == i + 1 && !group[i].addr);
    assert(list_empty(&get_futex_queue(same)->queue));

    woke_count = single_calls = group_calls = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(group); ++i)
        enqueue(&group[i], same, i + 1);
    next_group = &group[256];
    cancel_last = 1;
    RtlWakeAddressAll(same);
    assert(!next_group && woke_count == 256 && group_calls == 1);
    assert(address_waiters(same) && replacement.addr == same);
    RtlWakeAddressSingle(same);
    assert(woke_count == 257 && woke[256] == 512 && !address_waiters(same));

    struct futex_entry large[513];
    woke_count = single_calls = group_calls = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(large); ++i)
        enqueue(&large[i], same, i + 1);
    RtlWakeAddressAll(same);
    assert(woke_count == 513 && group_calls == 2 && !address_waiters(same));
    for (unsigned i = 0; i < ARRAY_SIZE(large); ++i)
        assert(woke[i] == i + 1 && !large[i].addr);

    const uintptr_t strides[] = {4, 64, 4096, 16384, 65536};
    for (unsigned i=0; i<ARRAY_SIZE(strides); ++i) {
        unsigned hist[ARRAY_SIZE(futex_queues)] = {0}, used=0;
        for (uintptr_t n=0; n<64; ++n) {
            const void *addr = (const void *)(0x40000000u+strides[i]*n);
            struct futex_queue *q = get_futex_queue(addr);
            if (!hist[q-futex_queues]++) ++used;
        }
        assert(used >= 32);
    }
    puts("Wine address waits: page strides, queued collisions, FIFO, wake-all and timeout passed");
}
