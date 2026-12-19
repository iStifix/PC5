#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the production state-word wait protocol with real host waiters."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


CHECK = r"""
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <sched.h>

enum { thrd_success, thrd_timedout, thrd_error };
static void timeline_lock(pthread_mutex_t *m)
{
    int rc = pthread_mutex_lock(m);
    assert(rc == 0);
}
static void timeline_unlock(pthread_mutex_t *m)
{
    int rc = pthread_mutex_unlock(m);
    assert(rc == 0);
}
struct vk_sync_timeline_state {
    pthread_mutex_t mutex;
    uint32_t epoch, sleepers;
};
static uint32_t ps5_timeline_errors;
static struct vk_sync_timeline_state state = {PTHREAD_MUTEX_INITIALIZER, UINT32_MAX, 0};
static pthread_mutex_t kernel = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static unsigned accepted, value;
static int simulated, wakeups;
static int futex_wait(uint32_t *word, int32_t expected, const struct timespec *deadline)
{
    if (simulated) return simulated;
    timeline_lock(&kernel);
    int result = 0;
    if (__atomic_load_n(word, __ATOMIC_ACQUIRE) != (uint32_t)expected) result = EBUSY;
    else if (deadline) result = pthread_cond_timedwait(&cond, &kernel, deadline);
    else result = pthread_cond_wait(&cond, &kernel);
    timeline_unlock(&kernel);
    return result;
}
static __attribute__((noinline)) int futex_wake(uint32_t *word, int32_t count)
{
    assert(word == &state.epoch && count == INT_MAX);
    timeline_lock(&kernel);
    ++wakeups;
    int result = pthread_cond_broadcast(&cond);
    timeline_unlock(&kernel);
    return result;
}
@CODE@
static void *waiter(void *arg)
{
    timeline_lock(&state.mutex);
    while (value < (uintptr_t)arg)
        assert(ps5_timeline_park(&state, NULL) == thrd_success);
    ++accepted;
    timeline_unlock(&state.mutex);
    return NULL;
}
int main(void)
{
    struct timespec expired = {0};
    pthread_t pool[12];
    timeline_lock(&state.mutex);
    assert(!ps5_timeline_notify(&state) && !wakeups);
    assert(ps5_timeline_park(&state, &expired) == thrd_timedout);
    simulated = EINTR;
    assert(!ps5_timeline_park(&state, NULL));
    simulated = EAGAIN;
    assert(!ps5_timeline_park(&state, NULL));
    simulated = EINVAL;
    assert(ps5_timeline_park(&state, NULL) == thrd_error && ps5_timeline_errors == 1);
    simulated = 0;
    assert(!state.sleepers);
    timeline_unlock(&state.mutex);
    for (unsigned round = 0; round < 64; ++round) {
        accepted = value = 0;
        for (uintptr_t i = 0; i < 12; ++i)
            assert(!pthread_create(&pool[i], NULL, waiter, (void *)(1 + i%2)));
        for (unsigned target = 1; target <= 2; ++target) {
            for (;;) {
                timeline_lock(&state.mutex);
                if (state.sleepers == (target == 1 ? 12 : 6) && accepted == (target-1) * 6) break;
                timeline_unlock(&state.mutex);
                sched_yield();
            }
            value = target;
            assert(!ps5_timeline_notify(&state));
            timeline_unlock(&state.mutex);
        }
        for (unsigned i = 0; i < 12; ++i) assert(!pthread_join(pool[i], NULL));
        assert(accepted == 12 && !state.sleepers);
    }
    assert(wakeups == 128 && state.epoch == 127);
    puts("PS5 timeline: deadline, cancellation errors, generation wrap and 768 predicate waits passed");
}
"""


def main():
    src = (Path(sys.argv[1]) / "src/vulkan/runtime/vk_sync_timeline.c").read_text()
    begin = src.index("/* PC5 timeline begin */")
    end = src.index("/* PC5 timeline end */", begin)
    with tempfile.TemporaryDirectory(prefix="pc5-timeline-") as tmp:
        exe = Path(tmp) / "wait"
        subprocess.run([os.getenv("CC", "cc"), "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-pthread",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-O2", "-x", "c", "-", "-o", exe],
                       input=CHECK.replace("@CODE@", src[begin:end]), text=True, timeout=30, check=True)
        subprocess.run([exe], check=True, timeout=15)


if __name__ == "__main__":
    main()
