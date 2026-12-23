/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "record.inc"

#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#define align(x, a) (((x) + (a) - 1) & ~((a) - 1))
#define p_atomic_read(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define OS_TIMEOUT_INFINITE UINT64_MAX
#define RADV_PS5_LARGE_BYTES (2u << 20)
#define N RADV_PS5_MAX_IN_FLIGHT
#define WORDS RADV_PS5_RING_WORDS
struct radv_ps5_memory { uint32_t *cpu; };
struct radv_ps5_queue {
    struct radv_ps5_memory ring, dedicated[N];
    struct radv_ps5_in_flight in_flight[N];
    uint32_t in_flight_count, in_flight_first, ring_head, ring_limit;
    uint64_t submitted_seq, completed_seq;
};
static uint32_t ring[WORDS], tokens[N];
static struct radv_ps5_queue q;
static uint64_t retired, visits, scans, waits, wraps, dedicated, released;
static bool no_memory;

/* Exercise the actual release store and both queue lookups. An unsuccessful
 * constructor leaves the singleton null and call_once must never rerun it. */
static pthread_once_t radv_ps5_queue_once = PTHREAD_ONCE_INIT;
static struct radv_ps5_queue *radv_ps5_queue_instance;
static pthread_barrier_t gate;
static unsigned once_calls, creates;
static bool fail_init;
static void radv_ps5_queue_create(void)
{
    struct radv_ps5_queue *queue = &q;
    ++creates;
    if (fail_init) return;
    queue->ring.cpu = ring;
#include "publish.inc"
}
static void call_once(pthread_once_t *once, void (*fn)(void))
{
    __atomic_fetch_add(&once_calls, 1, __ATOMIC_RELAXED);
    assert(!pthread_once(once, fn));
}
struct radv_ps5_queue *radv_ps5_queue_peek(void);
#include "lookup.inc"

static void *reader(void *arg)
{
    (void)arg;
    int rc = pthread_barrier_wait(&gate);
    assert(!rc || rc == PTHREAD_BARRIER_SERIAL_THREAD);
    for (unsigned i = 0; i < 1000; ++i) {
        struct radv_ps5_queue *queue = radv_ps5_queue_get();
        assert(queue == (fail_init ? NULL : &q) && radv_ps5_queue_peek() == queue);
        if (queue) assert(queue->ring.cpu == ring);
    }
    return NULL;
}
static void test_publication(void)
{
    pthread_t readers[8];
    assert(!radv_ps5_queue_peek() && !once_calls);
    assert(!pthread_barrier_init(&gate, NULL, 8));
    for (unsigned i = 0; i < 8; ++i) assert(!pthread_create(&readers[i], NULL, reader, NULL));
    for (unsigned i = 0; i < 8; ++i) assert(!pthread_join(readers[i], NULL));
    assert(!pthread_barrier_destroy(&gate));
    assert(creates == 1 && once_calls && (fail_init || once_calls <= 8));
}

static bool radv_ps5_memory_alloc(uint64_t size, unsigned alignment, bool window, struct radv_ps5_memory *m)
{
    assert(window && alignment == RADV_PS5_LARGE_BYTES && size > WORDS * 2 && !m->cpu);
    if (no_memory) return false;
    m->cpu = &tokens[m - q.dedicated];
    ++dedicated;
    return true;
}
static void radv_ps5_memory_free(struct radv_ps5_memory *m)
{
    assert(m->cpu == &tokens[m - q.dedicated]);
    assert(q.in_flight[m - q.dedicated].seq <= q.completed_seq);
    m->cpu = NULL;
    ++released;
}
static void radv_ps5_stamp_count(struct radv_ps5_queue *queue, uint64_t seq, uint64_t *line)
{
    assert(*line == UINT64_MAX || *line == ((seq - 1) >> 2));
    *line = seq >> 2;
    assert(queue == &q && seq == ++retired && seq <= q.completed_seq);
}
static uint64_t radv_ps5_queue_poll(struct radv_ps5_queue *queue) { return queue->completed_seq; }
static unsigned wait_count, fail_wait;
static uint64_t targets[2];
static bool radv_ps5_queue_wait_seq(struct radv_ps5_queue *queue, uint64_t seq, uint64_t timeout)
{
    assert(queue == &q && timeout == OS_TIMEOUT_INFINITE && wait_count < 2);
    assert(seq > q.completed_seq && seq <= q.submitted_seq);
    targets[wait_count++] = seq;
    ++waits;
    if (fail_wait == wait_count) return false;
    q.completed_seq = seq;
    return true;
}
#include "ring.inc"

/* Independent FIFO, indexed by sequence. Scan every outstanding interval
 * in forward order, even when the driver claims it can skip the scan. */
static struct { uint32_t start, end; } live[N];
static uint32_t head;
static void claim(unsigned words, unsigned advance, unsigned fail_at, bool oom)
{
    const uint64_t last = q.submitted_seq, seq = last + 1;
    q.completed_seq += MIN2(advance, last - q.completed_seq);
    uint64_t done = q.completed_seq, expected[2], overlap = 0;
    uint32_t start = ((head + 15) / 16) * 16;
    unsigned wanted = 0;
    const bool large = words > WORDS / 2 && (!oom || words > WORDS);
    const uint32_t limit = q.ring_limit;
    if (last - done == N) expected[wanted++] = ++done;
    if (!large) {
        if (start > WORDS - words) {
            ++wraps;
            start = 0;
        }
        for (uint64_t s = done + 1; s <= last; ++s) {
            ++scans;
            if (live[s % N].end > start && live[s % N].start < start + words) overlap = s;
        }
        if (overlap) expected[wanted++] = overlap;
    }
    assert(!fail_at || fail_at <= wanted);
    wait_count = 0;
    fail_wait = fail_at;
    no_memory = oom;
    uint32_t *result = radv_ps5_queue_claim(&q, words, seq);
    assert(wait_count == (fail_at ? fail_at : wanted));
    for (unsigned i = 0; i < wait_count; ++i) assert(targets[i] == expected[i]);
    if (fail_at || (large && oom)) {
        assert(!result && q.ring_head == head && q.ring_limit == limit);
    } else {
        unsigned index = (q.in_flight_first + q.in_flight_count - 1) % N;
        assert(result == (large ? &tokens[index] : ring + start));
        assert(q.in_flight[index].seq == seq);
        live[seq % N].start = large ? 0 : start;
        live[seq % N].end = large ? 0 : start + words;
        if (!large) head = start + words;
        q.submitted_seq = seq;
    }
    assert(q.in_flight_count == q.submitted_seq - q.completed_seq && retired == q.completed_seq);
    assert(q.ring_head == head && head <= q.ring_limit && q.ring_limit <= WORDS);
    unsigned owned = 0;
    for (unsigned i = 0; i < q.in_flight_count; ++i) {
        unsigned k = (q.in_flight_first + i) % N;
        const struct radv_ps5_in_flight *r = &q.in_flight[k];
        uint64_t s = retired + i + 1;
        assert(r->seq == s && r->start == live[s % N].start && r->end == live[s % N].end);
        assert(r->end <= head || r->start >= q.ring_limit);
        assert(!!q.dedicated[k].cpu == !r->end);
        owned += !r->end;
    }
    assert(dedicated == released + owned);
}

static uint32_t random_word(void)
{
    static uint32_t x = 0x17bd4571;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

int main(int argc, char **argv)
{
    fail_init = argc > 1 && !strcmp(argv[1], "failed-init");
    test_publication();
    if (fail_init) return 0;
    /* Cross the marker's 32-bit rollover with 4096 simultaneous claims.
     * The very first claim establishes a free run to the end of the ring. */
    q.submitted_seq = q.completed_seq = retired = (UINT64_C(1) << 32) - N / 2;
    for (unsigned i = 0; i < N; ++i) claim(16, 0, 0, false);
    assert(q.in_flight_count == N && !visits && !waits && scans == (uint64_t)N * (N - 1) / 2);
    claim(16, 0, 1, false);
    claim(16, 0, 0, false);
    assert(!visits && waits == 2);
    claim(WORDS + 1, N, 0, true);
    claim(WORDS / 2, 0, 0, false);
    claim(WORDS, 0, 0, false);
    claim(WORDS / 2, 0, 1, false);
    claim(WORDS / 2, 0, 0, false);
    claim(WORDS / 2, 0, 0, false);
    claim(16, 0, 0, false);
    /* Full capacity and wrap overlap can each require a distinct wait. */
    for (unsigned i = 1; i < N; ++i) claim(16, 0, 0, false);
    claim(WORDS / 2, 0, 0, false);
    claim(WORDS / 2, 0, 2, false);
    claim(WORDS / 2, 0, 0, false);
    /* A failed dedicated allocation may consume even the full ring,
     * but only after its existing readers retire. */
    claim(WORDS / 2 + 1, N, 0, true);
    claim(WORDS, 0, 1, true);
    claim(WORDS, 0, 0, true);
    claim(WORDS + 1, 0, 0, true);
    for (unsigned i = 0; i < 100000; ++i) {
        unsigned r = random_word();
        unsigned size = (r & 31) == 0 ? WORDS / 2 + 1 : (r & 7) == 0 ? WORDS / 2 : 1 + (r % 4096);
        claim(size, (r & 3) == 1 ? (r >> 16) % 7 : 0, 0, !(r & 255));
    }
    q.completed_seq = q.submitted_seq;
    radv_ps5_queue_retire(&q);
    assert(visits && visits < scans && wraps && waits && released == dedicated && !q.in_flight_count && retired == q.submitted_seq);
    printf("PS5 ring passed: %" PRIu64 " candidate visits vs %" PRIu64 " exhaustive, %" PRIu64
           " wraps, %" PRIu64 " waits, %" PRIu64 " dedicated releases\n", visits, scans, wraps, waits, released);
}
