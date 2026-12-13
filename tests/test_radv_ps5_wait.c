/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Called by test_radv_ps5_wait.py. Only this host fixture supplies the marker.
 * The extracted driver code decides which sequence has really completed. */
#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <time.h>

#define RADV_PS5_MAX_IN_FLIGHT 4096
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#define p_atomic_read(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define p_atomic_cmpxchg(p, a, b) __sync_val_compare_and_swap((p), (a), (b))
#define MS UINT64_C(1000000)

typedef enum { VK_SUCCESS, VK_TIMEOUT, VK_ERROR_DEVICE_LOST, VK_ERROR_UNKNOWN } VkResult;
enum { thrd_success, thrd_error };
enum vk_sync_wait_flags { VK_SYNC_WAIT_ANY = 1, VK_SYNC_WAIT_PENDING = 2 };
struct vk_device { bool lost; };
struct radv_ps5_sync { bool pending; uint64_t seq; };
struct vk_sync_wait { struct radv_ps5_sync *sync; };
struct radv_ps5_in_flight { uint64_t seq; int dedicated; };
struct radv_ps5_queue {
    volatile uint32_t *marker;
    uint64_t completed_seq, submitted_seq;
    uint32_t lost, in_flight_count, in_flight_first;
    struct { uint64_t seq; uint32_t words, parts, streams, waits; } trace[RADV_PS5_MAX_IN_FLIGHT];
    struct radv_ps5_in_flight in_flight[2];
    struct { uint8_t *cpu; } stamps;
    void *checkpoints;
    int sync_lock, sync_cond;
};

/* Checkpoint placement and contents are exercised by test_radv_ps5_submit. */
static void radv_ps5_trace_report(struct radv_ps5_queue *queue, uint64_t seq)
{
    (void)queue;
    (void)seq;
    assert(!"unexpected checkpoint inspection");
}
static struct radv_ps5_queue q;
static struct vk_device device;
static struct radv_ps5_sync syncs[2];
static const struct vk_sync_wait waits[2] = { { &syncs[0] }, { &syncs[1] } };
static uint64_t radv_ps5_allocated_bytes = UINT64_C(321) << 20;
static uint64_t now, finish_at, signal_at, timestamps[2 * RADV_PS5_MAX_IN_FLIGHT];
static unsigned polls, releases, naps, first_nap;
static uint64_t sleep_deadline;
static uint32_t marker, finish_marker;
static bool race, fail_wait;
static struct radv_ps5_queue *radv_ps5_sync_queue(void) { return &q; }
static struct radv_ps5_sync *radv_ps5_sync(struct radv_ps5_sync *sync) { return sync; }
static void mtx_lock(int *lock) { assert(!*lock); *lock = 1; }
static void mtx_unlock(int *lock) { assert(*lock); *lock = 0; }
static uint64_t os_time_get_nano(void) { return now += 50000; }
static void radv_ps5_sleep_us(unsigned us)
{
    assert(us && us <= 1000);
    if (!naps++) first_nap = us;
    now += us * UINT64_C(1000);
    assert(now <= sleep_deadline);
}
static int u_cnd_monotonic_timedwait(int *cond, int *lock, const struct timespec *until)
{
    assert(cond == &q.sync_cond && *lock);
    if (fail_wait)
        return thrd_error;
    uint64_t wake = (uint64_t)until->tv_sec * 1000 * MS + until->tv_nsec;
    assert(wake > now && wake <= now + MS);
    now = wake;
    if (signal_at && now >= signal_at)
        syncs[1] = (struct radv_ps5_sync){ true, 0 };
    return thrd_success;
}
static VkResult vk_device_set_lost(struct vk_device *d, const char *message)
{
    assert(!q.sync_lock && message && d == &device);
    d->lost = true;
    return VK_ERROR_DEVICE_LOST;
}
static void radv_ps5_cpu_flush(const void *p, size_t length)
{
    if (p != &marker) {
        assert(length == 16);
        return;
    }
    assert(length == 4 && ++polls < 1000000);
    if (race) {
        /* A concurrent submission completes between poll entry and marker read. */
        q.submitted_seq++;
        marker++;
        race = false;
    }
    if (finish_at && now >= finish_at)
        marker = finish_marker;
}
static void radv_ps5_stamp_count(struct radv_ps5_queue *queue, uint64_t seq)
{
    assert(queue == &q && seq <= q.completed_seq);
}
static void radv_ps5_memory_free(int *dedicated) { assert(*dedicated); releases++; }

#include "queue.inc"

static void reset(uint64_t completed, uint64_t submitted)
{
    now = MS;
    finish_at = signal_at = polls = releases = 0;
    sleep_deadline = UINT64_MAX;
    naps = first_nap = 0;
    marker = (uint32_t)completed;
    q = (struct radv_ps5_queue){ .marker = &marker, .completed_seq = completed, .submitted_seq = submitted };
    device.lost = false;
    syncs[0] = (struct radv_ps5_sync){ true, submitted };
    syncs[1] = (struct radv_ps5_sync){ false, 0 };
}
static VkResult wait_for(unsigned count, enum vk_sync_wait_flags flags, uint64_t deadline)
{
    VkResult r = radv_ps5_sync_wait_many(&device, count, waits, flags, deadline);
    assert(!q.sync_lock);
    return r;
}

int main(void)
{
    reset(8, 8);
    assert(wait_for(1, 0, 0) == VK_SUCCESS && !polls);
    assert(radv_ps5_queue_wait_seq(&q, 8, 0) && !polls);
    radv_ps5_queue_retire(&q);
    assert(!polls);
    race = true;
    assert(radv_ps5_queue_poll(&q) == 9 && q.completed_seq <= q.submitted_seq);
    marker = 10; /* Impossible future value must never retire unsubmitted work. */
    assert(radv_ps5_queue_poll(&q) == 9);
    marker = UINT32_MAX;
    assert(radv_ps5_queue_poll(&q) == 9);
    reset(UINT32_MAX - 1, UINT64_C(1) << 32);
    marker = UINT32_MAX;
    assert(radv_ps5_queue_poll(&q) == UINT32_MAX);
    marker = 0;
    assert(radv_ps5_queue_poll(&q) == (UINT64_C(1) << 32));

    reset(6, 7);
    sleep_deadline = now + 491123;
    assert(!radv_ps5_queue_wait_seq(&q, 7, sleep_deadline));
    assert(naps >= 2 && first_nap == 64 && !q.lost);
    assert(now >= sleep_deadline && now - sleep_deadline <= 50000);

    reset(11, 13);
    syncs[1] = (struct radv_ps5_sync){ true, 12 };
    assert(wait_for(2, VK_SYNC_WAIT_PENDING, 0) == VK_SUCCESS && polls == 0);
    assert(wait_for(2, 0, 0) == VK_TIMEOUT && polls == 1 && !q.lost);
    finish_at = now + 3 * MS;
    finish_marker = 12;
    assert(wait_for(2, VK_SYNC_WAIT_ANY, now + 20 * MS) == VK_SUCCESS);
    assert(wait_for(2, 0, now + 4 * MS) == VK_TIMEOUT && !q.lost);
    finish_marker = 13;
    assert(wait_for(2, 0, now + MS) == VK_SUCCESS);

    reset(1, 3);
    finish_at = now + 9000 * MS;
    finish_marker = 2;
    assert(wait_for(1, 0, now + 11000 * MS) == VK_TIMEOUT);
    assert(q.completed_seq == 2 && !q.lost); /* Progress resets the 10 s watchdog. */
    reset(10, 10);
    fail_wait = true;
    assert(wait_for(2, 0, UINT64_MAX) == VK_ERROR_UNKNOWN && !q.lost);
    fail_wait = false;
    signal_at = now + 11000 * MS;
    assert(wait_for(2, 0, now + 12000 * MS) == VK_SUCCESS && !q.lost);
    reset(3, 4);
    signal_at = now + 4 * MS;
    assert(wait_for(2, VK_SYNC_WAIT_ANY, now + 20 * MS) == VK_SUCCESS && marker == 3);

    for (unsigned mode = 0; mode < 3; mode++) {
        reset(299696, 299697);
        q.stamps.cpu = (uint8_t *)timestamps;
        timestamps[2 * (299697 % RADV_PS5_MAX_IN_FLIGHT)] = 1;
        q.in_flight_count = 2;
        q.in_flight[0] = (struct radv_ps5_in_flight){ 299696, 1 };
        q.in_flight[1] = (struct radv_ps5_in_flight){ 299697, 1 };
        if (mode == 1)
            syncs[1] = syncs[0];
        assert(wait_for(mode ? 2 : 1, mode ? VK_SYNC_WAIT_ANY : 0, UINT64_MAX) == VK_ERROR_DEVICE_LOST);
        assert(q.lost && device.lost && now >= 10000 * MS && now < 10005 * MS);
        assert(q.completed_seq == 299696 && marker == 299696);
        radv_ps5_queue_retire(&q);
        assert(releases == 1 && q.in_flight_count == 1 && q.in_flight_first == 1);
        const uint64_t lost_at = now;
        assert(wait_for(1, 0, UINT64_MAX) == VK_ERROR_DEVICE_LOST && now == lost_at);
        assert(radv_ps5_sync_wait_many(NULL, 1, waits, VK_SYNC_WAIT_PENDING, UINT64_MAX) == VK_ERROR_DEVICE_LOST);
    }
    puts("RADV PS5 wait model passed marker races, rollover, deadlines, mixed waits, loss and retirement");
}
