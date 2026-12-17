/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Called by test_radv_ps5_wait.py. Only this host fixture supplies the marker.
 * The extracted driver code decides which sequence has really completed. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <pthread.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <time.h>

#define RADV_PS5_MAX_IN_FLIGHT 4096
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#define p_atomic_set(p,v) __atomic_store_n((p),(v),__ATOMIC_RELEASE)
#define p_atomic_read_relaxed(p) __atomic_load_n((p),__ATOMIC_RELAXED)
#define p_atomic_read(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define p_atomic_cmpxchg(p, a, b) __sync_val_compare_and_swap((p), (a), (b))
#define MS UINT64_C(1000000)

typedef enum { VK_SUCCESS, VK_TIMEOUT, VK_ERROR_DEVICE_LOST, VK_ERROR_UNKNOWN } VkResult;
enum { thrd_success, thrd_error };
enum vk_sync_wait_flags { VK_SYNC_WAIT_ANY = 1, VK_SYNC_WAIT_PENDING = 2 };
struct vk_device { bool lost; };
struct radv_ps5_sync { bool pending; uint64_t seq; };
struct vk_sync_wait { struct radv_ps5_sync *sync; };
#define RADV_PS5_RING_WORDS 128u
#define RADV_PS5_LARGE_BYTES 65536u
#define OS_TIMEOUT_INFINITE UINT64_MAX
#define align(x, a) (((x) + (a) - 1) & ~((a) - 1))
struct radv_ps5_memory { void *cpu; int physical; };
struct radv_ps5_in_flight {
    uint64_t seq;
    uint32_t start, end;
    struct radv_ps5_memory dedicated;
};
struct radv_ps5_feed {
   uint64_t before_ready, same_thread, other_thread, cpu_min, cpu_max;
};
struct radv_ps5_queue {
    volatile uint32_t *marker;
    uint64_t completed_seq, submitted_seq;
    uint64_t busy_ticks, stamp_last_end;
    uint32_t lost, in_flight_count, in_flight_first;
    struct {
        uint64_t seq, observed_ns, before_submit_ns;
        uint64_t poll_seq, poll_cpu, poll_thread;
        uint64_t begin_ns, recorder, finalizer, submitter, observer;
        uint64_t observed_cpu, begin_cpu;
        struct radv_ps5_feed feed;
        struct radv_ps5_feed recording;
        uint64_t earlier_ns, prefix_min_ns, prefix_max_ns;
        uint32_t words, parts, streams, waits;
        bool idle_at_claim;
    } trace[RADV_PS5_MAX_IN_FLIGHT];
    struct radv_ps5_in_flight in_flight[RADV_PS5_MAX_IN_FLIGHT];
    struct radv_ps5_memory ring;
    uint32_t ring_head;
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
static unsigned sync_locks;
static bool replace_after_unlock;
static unsigned longest_nap;
static uint64_t sleep_deadline;
static uint32_t marker, finish_marker;
static bool race, fail_wait;
static bool complete_during_sleep;
static unsigned polls_at_completion;
static struct radv_ps5_queue *radv_ps5_sync_queue(void) { return &q; }
static struct radv_ps5_sync *radv_ps5_sync(struct radv_ps5_sync *sync) { return sync; }
static void mtx_lock(int *lock)
{
    assert(!*lock);
    *lock = 1;
    if (lock == &q.sync_lock) ++sync_locks;
}

static void mtx_unlock(int *lock)
{
    assert(*lock);
    *lock = 0;
    if (lock == &q.sync_lock && replace_after_unlock) {
        replace_after_unlock = false;
        syncs[0].seq = 1;
        syncs[1].seq = 2;
    }
}
static uint64_t os_time_get_nano(void) { return now += 50000; }
static void radv_ps5_sleep_us(unsigned us)
{
    assert(us && us <= 1000);
    if (!naps++) first_nap = us;
    if (us > longest_nap) longest_nap = us;
    now += us * UINT64_C(1000);
    assert(now <= sleep_deadline);
    if (complete_during_sleep) {
        complete_during_sleep = false;
        polls_at_completion = polls;
        p_atomic_set(&q.completed_seq, q.submitted_seq);
    }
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
static uint32_t ring_words[RADV_PS5_RING_WORDS];
static bool radv_ps5_memory_alloc(uint64_t size, unsigned alignment, bool gpu, struct radv_ps5_memory *memory)
{
    assert(size > sizeof(ring_words) / 2 && alignment == RADV_PS5_LARGE_BYTES && gpu);
    memory->cpu = ring_words;
    return true;
}
static void radv_ps5_memory_free(struct radv_ps5_memory *memory)
{
    if (memory->cpu) releases++;
}

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define p_atomic_add(p,v) __atomic_fetch_add((p), (v), __ATOMIC_RELAXED)
struct radv_ps5_cs { uint64_t begin_ns, ready_ns; };
struct radv_winsys_submit_info { struct radv_ps5_cs **cs_array; unsigned cs_count; };
static struct radv_ps5_cs *radv_ps5_cs(struct radv_ps5_cs *cs) { return cs; }

#include "queue.inc"

static void reset(uint64_t completed, uint64_t submitted)
{
    now = MS;
    finish_at = signal_at = polls = releases = 0;
    sleep_deadline = UINT64_MAX;
    naps = first_nap = longest_nap = 0;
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

static void stamp(uint64_t seq, unsigned words, uint64_t start, uint64_t end)
{
    const unsigned index = seq % RADV_PS5_MAX_IN_FLIGHT;
    q.trace[index].seq = seq;
    q.trace[index].words = words;
    timestamps[2 * index] = start;
    timestamps[2 * index + 1] = end;
    radv_ps5_stamp_count(&q, seq);
}

static void test_feed_window(void)
{
    struct radv_ps5_feed f = radv_ps5_feed_window(1000, 1800, 1300, true, 10, 210);
    assert(f.before_ready == 300 && f.same_thread == 500 && !f.other_thread);
    assert(f.cpu_min == 200 && f.cpu_max == 200);
    f = radv_ps5_feed_window(1000, 1800, 700, true, 10, 710);
    assert(!f.before_ready && f.same_thread == 800 && f.cpu_min == 400 && f.cpu_max == 700);
    f = radv_ps5_feed_window(1000, 1800, 700, false, 10, 710);
    assert(f.other_thread == 800 && !f.same_thread && !f.cpu_min && !f.cpu_max);
    f = radv_ps5_feed_window(1000, 1800, 1300, true, 900, 10);
    assert(f.same_thread == 500 && !f.cpu_min && f.cpu_max == 500);
    f = radv_ps5_feed_window(1000, 1800, 1300, true, UINT64_MAX, UINT64_MAX);
    assert(!f.cpu_min && f.cpu_max == 500);
    f = radv_ps5_feed_window(1800, 1000, 0, true, 10, 710);
    assert(!f.before_ready && !f.same_thread && !f.other_thread);
}

static void test_earlier_recording(void)
{
    struct radv_ps5_cs last = { 2000, 2200 }, left = { 800, 1100 }, right = { 1800, 2100 };
    struct radv_ps5_cs middle = { 1500, 1900 }, nested = { 1600, 1650 }, old = { 0, 950 };
    struct radv_ps5_cs *streams[] = { &last, &right, &left, &nested, &middle, &middle, &old };
    struct radv_winsys_submit_info submit = { streams, 1 };
    assert(!radv_ps5_earlier_recording(&submit, 1000, 2000));
    submit.cs_count = ARRAY_SIZE(streams);
    assert(radv_ps5_earlier_recording(&submit, 1000, 2000) == 600);
    old.ready_ns = 1200;
    assert(radv_ps5_earlier_recording(&submit, 1000, 2000) == UINT64_MAX);
    old.begin_ns = 1300;
    assert(radv_ps5_earlier_recording(&submit, 1000, 2000) == UINT64_MAX);
    submit.cs_count = 17;
    assert(radv_ps5_earlier_recording(&submit, 1000, 2000) == UINT64_MAX);
}

static void test_gpu_spans(void)
{
    reset(4100, 4100);
    q.stamps.cpu = (uint8_t *)timestamps;
    stamp(4094, 4095, 1000, 1600);
    stamp(4095, 4096, 1500, 1800);
    q.trace[0].idle_at_claim = true;
    q.trace[0].before_submit_ns = 1599;
    q.trace[0].feed = radv_ps5_feed_window(1000, 2599, 1400, true, 100, 500);
    q.trace[0].recording = radv_ps5_feed_window(1000, 1400, 1100, true, 10, 260);
    q.trace[0].earlier_ns = 70;
    q.trace[0].prefix_min_ns = 15;
    q.trace[0].prefix_max_ns = 95;
    q.trace[0].begin_ns = 1100;
    q.trace[0].observer = 77;
    q.trace[0].recorder = 18;
    q.trace[0].finalizer = 18;
    q.trace[0].submitter = 27;
    stamp(4096, 65536, 2000, 2500);
    stamp(4097, 65535, 2050, 2350);
    stamp(4098, 10, 2600, 0);
    stamp(4099, 100000, 2900, 3000);
    stamp(4100, 1, 2900, 2800);
    assert(q.busy_ticks == 1400 && q.stamp_last_end == 3000);
    assert(gpu_spans[0].busy_ticks == 600 && gpu_spans[0].submissions == 1);
    assert(gpu_spans[1].busy_ticks == 200 && gpu_spans[1].submissions == 2);
    assert(gpu_spans[2].busy_ticks == 600 && gpu_spans[2].submissions == 2);
    assert(!gpu_spans[0].gap_ticks && !gpu_spans[1].gap_ticks && gpu_spans[2].gap_ticks == 200);
    assert(gpu_spans[1].words == 4096 + 65535);
    assert(gpu_spans[2].idle_gap_ticks == 200 && gpu_spans[2].before_submit_ticks == 159);
    assert(gpu_spans[2].feed.before_ready == 400 && gpu_spans[2].feed.same_thread == 1199);
    assert(gpu_spans[2].feed.cpu_min == 400 && gpu_spans[2].feed.cpu_max == 400);
    assert(gpu_spans[2].recording.before_ready == 100 && gpu_spans[2].recording.same_thread == 300);
    assert(gpu_spans[2].recording.cpu_min == 250 && gpu_spans[2].recording.cpu_max == 250);
    assert(!gpu_spans[2].unmarked_ns);
    assert(gpu_spans[2].earlier_ns == 70 && !gpu_spans[2].incomplete_ns);
    assert(gpu_spans[2].prefix_min_ns == 15 && gpu_spans[2].prefix_max_ns == 95);
    assert(gpu_spans[2].prefix_count == 1 && path_write == 1);
    assert(path_samples[0].observed == 1000 && path_samples[0].begin == 1100);
    assert(path_samples[0].ready == 1400 && path_samples[0].entry == 2599);
    assert(path_samples[0].observer == 77 && path_samples[0].recorder == 18);
    assert(path_samples[0].finalizer == 18 && path_samples[0].submitter == 27);
    radv_ps5_report_paths();
    assert(path_read == path_write);
    q.trace[5].idle_at_claim = true;
    q.trace[5].before_submit_ns = 50000;
    stamp(4101, 4096, 3100, 3200);
    stamp(4102, 4096, 3300, 3400);
    assert(gpu_spans[1].gap_ticks == 100 && !gpu_spans[1].idle_gap_ticks);
    q.trace[7].idle_at_claim = true;
    q.trace[7].before_submit_ns = 50000;
    q.trace[7].feed = radv_ps5_feed_window(1000, 51000, 1200, false, 0, 0);
    stamp(4103, 4096, 3500, 3600);
    assert(gpu_spans[1].idle_gap_ticks == 100 && gpu_spans[1].before_submit_ticks == 100);
    assert(gpu_spans[1].unknown_ns == 1000 && !gpu_spans[1].feed.other_thread);
    /* An unmarked internal stream and a cross-thread recording must
     * not be counted as execution on the submitting thread. */
    q.trace[8].idle_at_claim = true;
    q.trace[8].before_submit_ns = 800;
    q.trace[8].feed = radv_ps5_feed_window(1000, 1800, 1600, true, 10, 50);
    stamp(4104, 4096, 3700, 3800);
    assert(gpu_spans[1].unmarked_ns == 600 && !gpu_spans[1].recording.same_thread);
    q.trace[9].idle_at_claim = true;
    q.trace[9].before_submit_ns = 800;
    q.trace[9].feed = q.trace[8].feed;
    q.trace[9].recording = radv_ps5_feed_window(1000, 1600, 800, false, 100, 120);
    stamp(4105, 4096, 3900, 4000);
    assert(gpu_spans[1].recording.other_thread == 600 && !gpu_spans[1].recording.cpu_max);
    assert(gpu_spans[1].feed.before_ready == gpu_spans[1].recording.other_thread + gpu_spans[1].unmarked_ns);
    radv_ps5_report_spans();
}

static void test_ring_claims(void)
{
    reset(5, 6);
    q.ring.cpu = ring_words;
    q.ring_head = 16;
    q.in_flight_count = 1;
    q.in_flight[0] = (struct radv_ps5_in_flight){.seq = 6, .start = 0, .end = 16};
    assert(radv_ps5_queue_claim(&q, 16, 7) == ring_words + 16);
    assert(q.in_flight_count == 2 && q.in_flight[1].seq == 7);
    assert(polls == 1 && !naps);

    /* Wrap the ring and the record array. The newest overlapping stream
     * completes after the first. A disjoint newer stream stays live. */
    reset(8, 11);
    q.ring.cpu = ring_words;
    q.ring_head = RADV_PS5_RING_WORDS - 8;
    q.in_flight_first = RADV_PS5_MAX_IN_FLIGHT - 1;
    q.in_flight_count = 3;
    q.in_flight[q.in_flight_first] = (struct radv_ps5_in_flight){.seq = 9, .start = 0, .end = 16};
    q.in_flight[0] = (struct radv_ps5_in_flight){.seq = 10, .start = 16, .end = 32};
    q.in_flight[1] = (struct radv_ps5_in_flight){.seq = 11, .start = 48, .end = 64};
    finish_marker = 10;
    finish_at = now + MS;
    assert(radv_ps5_queue_claim(&q, 48, 12) == ring_words);
    assert(q.completed_seq == 10 && q.in_flight_first == 1 && q.in_flight_count == 2);
    assert(q.in_flight[1].seq == 11 && q.in_flight[2].seq == 12);
    assert(q.in_flight[2].start == 0 && q.in_flight[2].end == 48 && q.ring_head == 48);

    reset(1, 2);
    q.ring.cpu = ring_words;
    q.in_flight_count = 1;
    q.in_flight[0] = (struct radv_ps5_in_flight){.seq = 2, .start = 0, .end = 16};
    q.lost = 1;
    assert(!radv_ps5_queue_claim(&q, 16, 3));
    assert(q.in_flight_count == 1 && q.ring_head == 0 && q.in_flight[0].seq == 2);
}

static void test_poll_generation(void)
{
    const uint64_t next = 1 + RADV_PS5_MAX_IN_FLIGHT;
    reset(0, 1);
    marker = q.trace[1].seq = 1;
    assert(radv_ps5_queue_poll(&q) == 1);
    assert(q.trace[1].poll_seq == 1 && q.trace[1].observed_ns == now);
    assert(q.trace[1].poll_thread == (uintptr_t)pthread_self());

    /* A previous poller was preempted after reserving the slot. The GPU
     * can complete a full rotation while the old sample is still busy. */
    const uint64_t old_stamp = q.trace[1].observed_ns;
    q.trace[1].poll_seq = UINT64_MAX;
    marker = q.submitted_seq = q.trace[1].seq = next;
    assert(radv_ps5_queue_poll(&q) == next);
    assert(q.trace[1].poll_seq == UINT64_MAX && q.trace[1].observed_ns == old_stamp);

    /* The stale writer finishes. Its generation is ineligible for next.
     * A later rotation can publish without inheriting its CPU identity. */
    q.trace[1].poll_seq = 1;
    assert(q.trace[1].poll_seq != q.trace[1].seq);
    now = 500 * MS;
    marker = q.submitted_seq = q.trace[1].seq = next + RADV_PS5_MAX_IN_FLIGHT;
    assert(radv_ps5_queue_poll(&q) == q.submitted_seq);
    assert(q.trace[1].poll_seq == q.submitted_seq && q.trace[1].observed_ns == now);
    assert(!q.trace[1].poll_thread && q.trace[1].poll_cpu == UINT64_MAX);
}

static void test_pending_snapshot(void)
{
    const uint64_t beyond_wrap = (UINT64_C(1) << 32) + 5;
    uint64_t seq = 77;
    reset(beyond_wrap - 2, beyond_wrap);
    sync_locks = 0;
    assert(radv_ps5_sync_wait_submitted(0, NULL, &seq) == VK_SUCCESS);
    assert(!seq && !sync_locks);
    syncs[1] = (struct radv_ps5_sync){true, beyond_wrap - 1};
    replace_after_unlock = true;
    assert(radv_ps5_sync_wait_submitted(2, waits, &seq) == VK_SUCCESS);
    assert(seq == beyond_wrap && !replace_after_unlock && sync_locks == 1 && !polls);
    assert(radv_ps5_sync_wait_submitted(2, waits, &seq) == VK_SUCCESS);
    assert(seq == 2 && sync_locks == 2 && !polls);
    assert(radv_ps5_sync_wait_submitted(2, waits, NULL) == VK_SUCCESS);
    assert(sync_locks == 3 && !polls);

    reset(10, 12);
    signal_at = now + 2 * MS;
    assert(radv_ps5_sync_wait_submitted(2, waits, &seq) == VK_SUCCESS);
    assert(seq == 12 && !polls && !q.sync_lock);
    reset(10, 12);
    fail_wait = true;
    assert(radv_ps5_sync_wait_submitted(2, waits, &seq) == VK_ERROR_UNKNOWN);
    assert(!seq && !q.sync_lock);
    fail_wait = false;
    q.lost = true;
    assert(radv_ps5_sync_wait_submitted(2, waits, &seq) == VK_ERROR_DEVICE_LOST);
    assert(!seq && !q.sync_lock);
    puts("Pending waits: single lock, payload replacement, wrap and host signal passed");
}

static void test_published_completion(void)
{
    reset(6, 7);
    assert(!radv_ps5_queue_wait_seq(&q, 7, 0));
    assert(polls == 1 && !naps && !q.lost);
    marker = 7;
    assert(radv_ps5_queue_wait_seq(&q, 7, 0));
    assert(polls == 2 && q.completed_seq == 7);
    q.lost = 1;
    assert(!radv_ps5_queue_wait_seq(&q, 7, UINT64_MAX));
    assert(polls == 2);

    reset(6, 7);
    complete_during_sleep = true;
    assert(radv_ps5_queue_wait_seq(&q, 7, now + 10 * MS));
    assert(!complete_during_sleep && naps == 1 && polls_at_completion > 0);
    assert(polls == polls_at_completion && q.completed_seq == 7);
    puts("One expired marker probe, deadline completion, lost priority and peer publication passed");
}

int main(void)
{
    test_published_completion();
    test_pending_snapshot();
    test_poll_generation();
    test_ring_claims();
    test_feed_window();
    test_earlier_recording();
    test_gpu_spans();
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

    /* A normal frame should wake promptly. A long wait should back off. */
    reset(6, 7);
    finish_at = now + 16 * MS;
    finish_marker = 7;
    assert(radv_ps5_queue_wait_seq(&q, 7, now + 25 * MS));
    assert(longest_nap == 250 && now - finish_at < 400000);
    reset(6, 7);
    finish_at = now + 40 * MS;
    finish_marker = 7;
    assert(radv_ps5_queue_wait_seq(&q, 7, now + 50 * MS));
    assert(longest_nap == 1000);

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
        q.in_flight[0] = (struct radv_ps5_in_flight){ .seq = 299696, .dedicated.cpu = ring_words };
        q.in_flight[1] = (struct radv_ps5_in_flight){ .seq = 299697, .dedicated.cpu = ring_words };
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
