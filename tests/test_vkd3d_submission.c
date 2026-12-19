/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { VKD3D_SUBMISSION_DRAIN, EXECUTE, STOP, CLIENTS = 8, BURST = 513 };
struct d3d12_command_queue_submission { unsigned type, id; };
struct d3d12_command_queue {
    void *device;
    pthread_mutex_t queue_lock;
    pthread_cond_t queue_cond, drain_cond;
    struct d3d12_command_queue_submission *submissions;
    size_t submissions_count, submissions_size;
    uint64_t drain_count, queue_drain_count;
};
static struct d3d12_command_queue q;
static pthread_cond_t observed = PTHREAD_COND_INITIALIZER;
static unsigned wake_worker, drain_broadcasts, parked_worker, parked_clients, done, barriers;

static __attribute__((noinline)) int tracked_signal(pthread_cond_t *cond)
{
    assert(cond == &q.queue_cond && q.submissions_count == 1);
    ++wake_worker;
    return pthread_cond_signal(cond);
}

static __attribute__((noinline)) int tracked_broadcast(pthread_cond_t *cond)
{
    assert(cond == &q.drain_cond && q.queue_drain_count == drain_broadcasts + 1);
    ++drain_broadcasts;
    return pthread_cond_broadcast(cond);
}

static __attribute__((noinline)) int tracked_wait(pthread_cond_t *cond, pthread_mutex_t *lock)
{
    assert(lock == &q.queue_lock);
    if (cond == &q.queue_cond) {
        assert(!q.submissions_count);
        ++parked_worker;
    } else {
        assert(cond == &q.drain_cond);
        ++parked_clients;
    }
    assert(!pthread_cond_broadcast(&observed));
    return pthread_cond_wait(cond, lock);
}

#define pthread_cond_signal tracked_signal
#define pthread_cond_broadcast tracked_broadcast
#define pthread_cond_wait tracked_wait
#define vkd3d_realloc realloc
#define max(a,b) ((a) > (b) ? (a) : (b))
#define d3d12_device_use_embedded_mutable_descriptors(dev) ((dev) != NULL)
#define vkd3d_memcpy_non_temporal_barrier() ((void)++barriers)
#include "submission.inc"
#undef pthread_cond_wait
#undef pthread_cond_broadcast
#undef pthread_cond_signal

static void *drain(void *arg)
{
    uintptr_t ticket = (uintptr_t)arg;
    d3d12_command_queue_acquire_serialized(&q);
    assert(q.queue_drain_count >= ticket);
    ++done;
    assert(!pthread_cond_broadcast(&observed));
    d3d12_command_queue_release_serialized(&q);
    return NULL;
}

static void *consume(void *arg)
{
    (void)arg;
    for (unsigned i = 0; i < BURST; ++i) {
        struct d3d12_command_queue_submission sub = take(&q);
        assert(sub.type == EXECUTE && sub.id == i);
    }
    assert(take(&q).type == STOP);
    return NULL;
}

static void wait_for(unsigned *value, unsigned want)
{
    assert(!pthread_mutex_lock(&q.queue_lock));
    while (*value < want) assert(!pthread_cond_wait(&observed, &q.queue_lock));
    assert(!pthread_mutex_unlock(&q.queue_lock));
}

int main(void)
{
    pthread_t clients[CLIENTS], worker;
    struct d3d12_command_queue_submission sub = {.type = EXECUTE};
    assert(!pthread_mutex_init(&q.queue_lock, NULL));
    assert(!pthread_cond_init(&q.queue_cond, NULL));
    assert(!pthread_cond_init(&q.drain_cond, NULL));
    q.device = &q;

    /* Hold the worker back until every ticket is queued. Start clients in
     * order so each can verify its own ticket, even on a spurious wake. */
    for (uintptr_t i = 1; i <= CLIENTS; ++i) {
        assert(!pthread_create(&clients[i - 1], NULL, drain, (void *)i));
        assert(!pthread_mutex_lock(&q.queue_lock));
        while (q.drain_count < i) assert(!pthread_cond_wait(&observed, &q.queue_lock));
        assert(!pthread_mutex_unlock(&q.queue_lock));
    }
    assert(!pthread_mutex_lock(&q.queue_lock));
    assert(parked_clients >= CLIENTS && !done && wake_worker == 1);
    unsigned before = parked_clients;
    assert(!pthread_cond_broadcast(&q.drain_cond));
    while (parked_clients < before + CLIENTS)
        assert(!pthread_cond_wait(&observed, &q.queue_lock));
    assert(!done);
    assert(!pthread_mutex_unlock(&q.queue_lock));

    for (unsigned i = 1; i <= CLIENTS; ++i) {
        assert(take(&q).type == VKD3D_SUBMISSION_DRAIN);
        d3d12_command_queue_complete_drain(&q);
        wait_for(&done, i);
    }
    for (unsigned i = 0; i < CLIENTS; ++i) assert(!pthread_join(clients[i], NULL));
    assert(done == CLIENTS && drain_broadcasts == CLIENTS && wake_worker == 1);

    /* The isolated worker cannot miss an empty-to-nonempty transition.
     * Keep it off the lock for one whole burst to force repeated growth. */
    assert(!pthread_create(&worker, NULL, consume, NULL));
    wait_for(&parked_worker, 1);
    assert(!pthread_mutex_lock(&q.queue_lock));
    for (unsigned i = 0; i < BURST; ++i) {
        sub.id = i;
        d3d12_command_queue_add_submission_locked(&q, &sub);
    }
    assert(wake_worker == 2 && q.submissions_size >= BURST && q.submissions_count == BURST);
    assert(!pthread_mutex_unlock(&q.queue_lock));
    sub.type = STOP;
    d3d12_command_queue_add_submission(&q, &sub);
    assert(!pthread_join(worker, NULL));
    assert(!q.submissions_count && barriers == 1 && drain_broadcasts == CLIENTS);
    assert(!pthread_cond_destroy(&q.queue_cond));
    assert(!pthread_cond_destroy(&q.drain_cond));
    assert(!pthread_cond_destroy(&observed));
    assert(!pthread_mutex_destroy(&q.queue_lock));
    free(q.submissions);
    puts("VKD3D: eight drain tickets, spurious wakes, 513 ordered commands, one burst wake and stop passed");
}
