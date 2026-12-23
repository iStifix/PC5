/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Differential tests for the real slot map with the production bank layout. */
#define PC5_TEST_PARALLEL_READ 1
#define PC5_TEST_SWAP_AIO 1
#define PC5_TEST_WIDE_AIO 1
#define PC5_TEST_AIO_PAIRS 1
#define PC5_TEST_AIO_WAIT 1
#define PC5_TEST_DEFERRED_WRITE 1
#define PC5_TEST_NEIGHBOR_MASK 1
static unsigned pc5_test_neighbor_maps;
#define main private_store_suite
#include "test_wine_private_store.c"
#undef main

/* Prediction may neither poll the kernel nor change ownership. */
int sceKernelAioSubmitWriteCommands(struct pc5_aio_request *q, int n, int p, int *id)
{
    (void)q; (void)n; (void)p; (void)id; abort();
}
int sceKernelAioPollRequest(int id, int *s) { (void)id; (void)s; abort(); }
int sceKernelAioDeleteRequest(int id, int *s) { (void)id; (void)s; abort(); }
int sceKernelAioPollRequests(int *id, int n, int *s) { (void)id; (void)n; (void)s; abort(); }
int sceKernelAioDeleteRequests(int *id, int n, int *s) { (void)id; (void)n; (void)s; abort(); }
int sceKernelAioWaitRequests(int *id, int n, int *s, uint32_t flags, uint32_t *us)
{
    (void)id; (void)n; (void)s; (void)flags; (void)us; abort();
}

_Static_assert(PC5_STAGE_BANKS == 13 && PC5_NEIGHBORS == 15, "production layout");
static const uintptr_t origin = UINT64_C(0x612000000);

static unsigned scalar_busy(unsigned slot)
{
    if (pc5_slot_busy(slot)) return 1;
    if (pc5_lane_active)
        for (unsigned i = 0; i < PC5_READ_LANES; ++i)
            if (pc5_lane[i].refs && pc5_lane[i].first == slot + 1) return 1;
    return 0;
}

static void compare_map(unsigned slot)
{
    unsigned expected = 0;
    for (int i = -7; i <= 7; ++i) {
        int at = (int)slot + i;
        if (at >= 0 && scalar_busy((unsigned)at)) expected |= 1u << (7 + i);
    }
    assert(pc5_neighbor_mask(slot) == expected);
}

static unsigned scalar_span(unsigned slot, int dir)
{
    if (pc5_lane[0].refs || slot >= pc5_window.high) return 1;
    unsigned n = 1;
    for (; n < PC5_READ_PAGES; ++n) {
        unsigned next = dir < 0 ? slot - n : slot + n;
        if (next >= pc5_window.high || next >= pc5_store.disk.high ||
            pc5_disk_is_free(&pc5_store.disk, next) || scalar_busy(next) ||
            pc5_read_bit(next, pc5_window.base, pc5_window.valid) ||
            pc5_read_bit(next, pc5_second.base, pc5_second.valid)) break;
    }
    return n;
}

static unsigned trained_span(unsigned slot, int dir)
{
    pc5_window.direction = dir;
    pc5_window.streak = 2;
    pc5_window.last = dir < 0 ? slot + 1 : slot - 1;
    return pc5_read_span(slot);
}

static void boundaries(void)
{
    /* Exercise every bank, including ordinary capture banks with live
     * suffix reservations. Sweep both shift edges, including 63 and 64. */
    for (unsigned i = 0; i < PC5_STAGE_BANKS; ++i) {
        struct pc5_stage_bank *b = pc5_banks + i;
        b->base = 96;
        b->mask = UINT64_C(0x8000000000000011);
        b->writing = UINT64_C(0x4000400000010002);
        b->reserve_first = 160;
        b->reserve_end = 215;
        for (unsigned slot = 0; slot < 230; ++slot) compare_map(slot);
        b->mask = b->writing = 0;
        b->reserve_first = b->reserve_end = 0;
    }
    pc5_window.high = pc5_store.disk.high = PC5_STORE_DISK;
    for (unsigned i = 0; i < 9; ++i) {
        compare_map(i);
        compare_map(PC5_STORE_DISK - 1 - i);
        for (int dir = -1; dir <= 1; dir += 2) {
            assert(trained_span(i, dir) == scalar_span(i, dir));
            unsigned tail = PC5_STORE_DISK - 1 - i;
            assert(trained_span(tail, dir) == scalar_span(tail, dir));
        }
    }
}

static void lazy_and_stream(void)
{
    /* Matching records, then a missing neighbor, wrong slot and wrong
     * page type. No single-neighbor case may build the wide map. */
    for (unsigned i = 0; i < 15; ++i) {
        uintptr_t at = origin + i * LEN;
        uint32_t *link = pc5_store_find(at);
        assert(link && !*link);
        struct pc5_page_record *r = pc5_record(i + 1);
        r->addr = at;
        r->kind = PC5_KIND_RW;
        r->length = LEN;
        r->first = 100 + i + 1;
        *link = i + 1;
    }
    uintptr_t center = origin + 7 * LEN;
    for (int dir = -1; dir <= 1; dir += 2) {
        unsigned one = 107 + dir, two = 107 + 2 * dir;
        pc5_test_neighbor_maps = 0;
        assert(pc5_stream_span(center, 107, 2 * dir) == 2);
        assert(pc5_stream_span(center, 107, 0) == 1);
        assert(pc5_stream_span(0, 107, -8) == 1);
        assert(pc5_stream_span(UINTPTR_MAX, 107, 8) == 1);
        pc5_window.base = two;
        pc5_window.valid = 1;
        assert(trained_span(107, dir) == 2);
        pc5_window.valid = 0;
        pc5_second.base = one;
        pc5_second.valid = 1;
        assert(trained_span(107, dir) == 1);
        pc5_second.valid = 0;
        pc5_store.disk.free[two >> 5] = 1u << (two & 31);
        assert(trained_span(107, dir) == 2);
        pc5_store.disk.free[two >> 5] = 0;
        struct pc5_page_record *r = pc5_record(two - 99);
        r->kind = PC5_KIND_CLOSED;
        assert(pc5_stream_span(center, 107, 8 * dir) == 2);
        r->kind = PC5_KIND_RW;
        ++r->first;
        assert(pc5_stream_span(center, 107, 8 * dir) == 2);
        --r->first;
        assert(!pc5_test_neighbor_maps);
        assert(pc5_stream_span(center, 107, 8 * dir) == 8 && pc5_test_neighbor_maps == 1);
        assert(trained_span(107, dir) == 8 && pc5_test_neighbor_maps == 2);
        for (unsigned n = 1; n <= 7; ++n) {
            struct pc5_stage_bank *b = pc5_banks + n;
            b->base = 107 + dir * (int)n;
            b->writing = 1;
            assert(pc5_stream_span(center, 107, dir * 8) == n);
            assert(trained_span(107, dir) == n);
            b->writing = 0;
            b->reserve_first = b->base;
            b->reserve_end = b->base + 1;
            assert(trained_span(107, dir) == n);
            b->reserve_first = b->reserve_end = 0;
            assert(trained_span(107, dir) == 8);
        }
    }
}

static uint32_t next_random(void)
{
    static uint32_t seed = 0x164ff001u;
    seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
    return seed;
}

static void differential(void)
{
    for (unsigned k = 0; k < 20000; ++k) {
        unsigned offset = (k & 1) ? PC5_STORE_DISK - 256 : 0;
        unsigned slot = offset + (next_random() & 255);
        for (unsigned i = 0; i < PC5_STAGE_BANKS; ++i) {
            struct pc5_stage_bank *b = &pc5_banks[i];
            b->base = offset + next_random() % 193;
            b->mask = (uint64_t)next_random() << 32 | next_random();
            b->writing = UINT64_C(1) << (next_random() % 64);
            b->reserve_first = offset + next_random() % 225;
            b->reserve_end = b->reserve_first + next_random() % 32;
        }
        pc5_lane_active = 0;
        for (unsigned i = 0; i < PC5_READ_LANES; ++i) {
            pc5_lane[i].first = 1 + offset + (next_random() & 255);
            pc5_lane[i].refs = next_random() & 1;
            pc5_lane_active += pc5_lane[i].refs;
        }
        compare_map(slot);
        for (int dir = -1; dir <= 1; dir += 2)
            assert(trained_span(slot, dir) == scalar_span(slot, dir));
    }
}

int main(void)
{
    boundaries();
    lazy_and_stream();
    differential();
    puts("Read spans: 13 banks, all reservations, pinning, lazy scalar checks and 20000 random snapshots passed");
    return 0;
}
