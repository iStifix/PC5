/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Included by the full PS5 sync harness in trace and release modes. */
_Static_assert(sizeof(struct ps5_fast_sem) == 64, "keep slots on one cache line");

struct native_wait {
    HANDLE handles[2];
    int count, type;
    NTSTATUS result;
};

static void *native_wait_entry(void *arg)
{
    struct native_wait *w = arg;
    LARGE_INTEGER deadline = {-30000000};
    w->result = w->count == 1
        ? NtWaitForSingleObject(w->handles[0], FALSE, &deadline)
        : NtWaitForMultipleObjects(w->count, w->handles, w->type, FALSE, &deadline);
    return NULL;
}

static void native_wait_registered(HANDLE h, unsigned int count)
{
    unsigned int st = ps5_fast_sem_stripe(ps5_fast_sem_slot(h));
    LONGLONG end = monotonic_ticks() + 2 * TICKSPERSEC;
    while (__atomic_load_n(&ps5_sleepers[st].count, __ATOMIC_RELAXED) != count) {
        assert(monotonic_ticks() < end);
        sched_yield();
    }
}

static void test_native_sync(void)
{
    const uintptr_t saved = next_handle;
    LARGE_INTEGER poll = {0}, brief = {-10000};
    struct native_wait w = {.count = 1};
    HANDLE event, sem, other;
    pthread_t worker;
    next_handle = 4;
    assert(!NtCreateEvent(&w.handles[0], ACCESS, NULL, NotificationEvent, FALSE));
    next_handle += 4 * PS5_FSEM_LOCKS;
    assert(!NtCreateEvent(&event, ACCESS, NULL, SynchronizationEvent, FALSE));
    next_handle += 4 * PS5_FSEM_LOCKS;
    assert(!NtCreateSemaphore(&sem, ACCESS, NULL, 0, 1));
    assert(ps5_fast_sem_lock(ps5_fast_sem_slot(event)) == ps5_fast_sem_lock(ps5_fast_sem_slot(w.handles[0])));
    assert(ps5_fast_sem_lock(ps5_fast_sem_slot(sem)) == ps5_fast_sem_lock(ps5_fast_sem_slot(w.handles[0])));
    assert(!pthread_create(&worker, NULL, native_wait_entry, &w));
    native_wait_registered(w.handles[0], 1);
    unsigned before = broadcasts;
    for (unsigned i = 0; i < 4096; ++i) {
        assert(!NtSetEvent(event, NULL));
        assert(!NtWaitForSingleObject(event, FALSE, &poll));
        assert(!NtReleaseSemaphore(sem, 1, NULL));
        assert(!NtWaitForSingleObject(sem, FALSE, &poll));
    }
    assert(!ps5_fast_sem_demote(event));
    ps5_fast_sem_close(event);
    ps5_fast_sem_close(sem);
    assert(broadcasts == before);
    assert(!NtSetEvent(w.handles[0], NULL));
    assert(!pthread_join(worker, NULL) && w.result == STATUS_WAIT_0);
    assert(broadcasts == before + 1);
    assert(!NtResetEvent(w.handles[0], NULL));

    /* The second member has the same condition variable as the first.
     * WaitAny and WaitAll must each wake on *either* member. */
    next_handle = 4 + 4 * PS5_FSEM_LOCKS;
    assert(!NtCreateSemaphore(&w.handles[1], ACCESS, NULL, 0, 1));
    w.count = 2;
    for (unsigned i = 0; i < 4; ++i) {
        w.type = (i & 2) ? WaitAll : WaitAny;
        if (w.type == WaitAll) {
            if (i & 1) assert(!NtSetEvent(w.handles[0], NULL));
            else assert(!NtReleaseSemaphore(w.handles[1], 1, NULL));
        }
        before = broadcasts;
        assert(!pthread_create(&worker, NULL, native_wait_entry, &w));
        native_wait_registered(w.handles[0], 1);
        if (i & 1) assert(!NtReleaseSemaphore(w.handles[1], 1, NULL));
        else assert(!NtSetEvent(w.handles[0], NULL));
        assert(!pthread_join(worker, NULL));
        assert(w.result == STATUS_WAIT_0 + ((w.type == WaitAny) && (i & 1)));
        assert(broadcasts == before + 1);
        assert(!NtResetEvent(w.handles[0], NULL));
        assert(NtWaitForMultipleObjects(2, w.handles, WaitAny, FALSE, &brief) == STATUS_TIMEOUT);
        assert(!ps5_fast_sem_slot(w.handles[0])->local_waiters);
        assert(!ps5_fast_sem_slot(w.handles[1])->local_waiters);
    }

    /* Close a registered secondary, reuse its slot as a different kind
     * and inject a late unregister from the previous generation. */
    struct ps5_fast_sem *slot = ps5_fast_sem_slot(w.handles[1]);
    ULONGLONG old = slot->generation;
    unsigned int stripe = ps5_fast_sem_stripe(slot);
    w.type = WaitAny;
    assert(!pthread_create(&worker, NULL, native_wait_entry, &w));
    native_wait_registered(w.handles[0], 1);
    ps5_fast_sem_close(w.handles[1]);
    assert(!NtCreateEvent(&other, ACCESS, NULL, NotificationEvent, FALSE));
    assert(!pthread_join(worker, NULL) && w.result == STATUS_INVALID_HANDLE);
    assert(other == w.handles[1] && slot->generation != old && !slot->local_waiters);
    assert(!pthread_mutex_lock(ps5_fast_sem_lock(slot)));
    ps5_fast_link_locked(slot, stripe);
    ps5_fast_unlink_locked(slot, stripe, old);
    assert(slot->local_waiters == 1);
    ps5_fast_unlink_locked(slot, stripe, slot->generation);
    assert(!slot->local_waiters);
    assert(!pthread_mutex_unlock(ps5_fast_sem_lock(slot)));
    ps5_fast_sem_close(other);

    w.count = 1;
    assert(!pthread_create(&worker, NULL, native_wait_entry, &w));
    native_wait_registered(w.handles[0], 1);
    assert(!ps5_fast_sem_demote(w.handles[0]));
    assert(!pthread_join(worker, NULL) && w.result == SERVER_PATH);
    assert(!ps5_fast_sem_slot(w.handles[0])->local_waiters);
    ps5_fast_sem_close(w.handles[0]);
    next_handle = saved;
    puts("PS5 per-object registration, stripe collisions, WaitAny/All, reuse and demotion passed");
}
