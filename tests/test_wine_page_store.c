/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { PAGE_BYTES = 16384, DISK_PAGES = 262144 };
static unsigned char mock[4][PAGE_BYTES], written[DISK_PAGES];
static unsigned writes, reads;
static int fail_write, fail_read, capacity_disk;
static const unsigned char payload[PAGE_BYTES] = {[PAGE_BYTES - 1] = 0x81};

/* Only a few raw records need distinct content. For the capacity test,
 * remember which slots received a page with one nonzero byte. */
static int pc5_disk_write(unsigned slot, const void *page)
{
    assert(slot < DISK_PAGES && !((uintptr_t)page % PAGE_BYTES));
    ++writes;
    if (capacity_disk) {
        assert(!written[slot] && !memcmp(page, payload, PAGE_BYTES));
        written[slot] = 1;
    } else {
        assert(slot < 4);
        memcpy(mock[slot], page, fail_write ? 907 : PAGE_BYTES);
    }
    return fail_write ? -1 : 0;
}

static int pc5_disk_read(unsigned slot, void *page)
{
    assert(slot < DISK_PAGES && !((uintptr_t)page % PAGE_BYTES));
    ++reads;
    if (capacity_disk) {
        assert(written[slot]);
        memcpy(page, payload, PAGE_BYTES);
    } else {
        assert(slot < 4);
        memcpy(page, mock[slot], fail_read ? 97 : PAGE_BYTES);
    }
    return fail_read ? -1 : 0;
}

#include "pw_page_store.h"
#define pc5_store_begin(addr) pc5_store_begin((addr), PC5_KIND_CLOSED)
#define BASE UINT64_C(0x240000000)
_Static_assert(PC5_STORE_DISK * (uint64_t)PAGE_BYTES == UINT64_C(1) << 35, "32 GiB swap address space");
_Static_assert(PC5_STORE_DISK_BASE == (int)DISK_PAGES, "static metadata pool");
_Static_assert(sizeof(pc5_store) <= 12u * 1024 * 1024, "bounded static pool");

static uintptr_t va(unsigned i) { return BASE + (uintptr_t)i * PAGE_BYTES; }

static void capture(unsigned i, const unsigned char *src)
{
    unsigned char *p = pc5_store_begin(va(i));
    assert(p);
    memcpy(p, src, PAGE_BYTES);
    pc5_store_finish(va(i), p);
}
static void check(unsigned i, const unsigned char *src)
{
    const unsigned char *p = pc5_store_load(va(i));
    assert(p && !memcmp(src, p, PAGE_BYTES));
}
static void empty(void)
{
    assert(!pc5_store_active() && !pc5_store.pending && !pc5_store.ram.used && !pc5_store.disk.used);
}
static void transaction(void)
{
    assert(!pc5_store_begin(0) && !pc5_store_begin(1) && !pc5_store_begin(BASE + 1));
    assert(!pc5_store_begin(UINTPTR_MAX - PAGE_BYTES + 1));
    assert(pc5_store_begin(va(0)) && !pc5_store_begin(va(1)));
    assert(!pc5_store_load(va(0)));
    pc5_store_cancel(va(1));
    pc5_store_finish(va(1), pc5_store.capture);
    pc5_store_drop(va(0));
    assert(pc5_store_active() == 1 && !pc5_store_begin(va(1)));
    pc5_store_cancel(va(0));
    empty();
}
static void recovery(void)
{
    unsigned char raw[PAGE_BYTES], mixed[PAGE_BYTES], another[PAGE_BYTES];
    for (unsigned i = 0; i < PAGE_BYTES; ++i) {
        raw[i] = (unsigned char)(i * 11 + i / 97);
        another[i] = (unsigned char)(i * 73 + i / 997);
        mixed[i] = i < 4087 ? raw[i] : 0;
    }
    capture(0, mixed);
    assert(!writes && pc5_store.ram.used > 1 && !pc5_store.disk.used);
    capture(1, mixed);
    capture(2, mixed);
    pc5_store_drop(va(1));
    capture(3, mixed);
    check(0, mixed);
    check(2, mixed);
    check(3, mixed);
    assert(!pc5_store_begin(va(2)) && !pc5_store_load(va(1)));
    struct pc5_page_record *r = &pc5_store.records[*pc5_store_find(va(3)) - 1];
    unsigned char *p = pc5_store.cells[r->first - 1];
    p[0] ^= 1;
    assert(!pc5_store_load(va(3)));
    p[0] ^= 1;
    p[51] ^= 1;
    assert(!pc5_store_load(va(3)));
    p[51] ^= 1;
    check(3, mixed);
    assert(!reads && !writes);
    capture(4, raw);
    assert(writes == 1 && pc5_store.disk.used == 1);
    fail_write = 1;
    capture(5, another);
    assert(writes == 2 && !pc5_store_begin(va(6)));
    pc5_store_cancel(va(5));
    check(5, another);
    check(3, mixed);
    check(4, raw);
    check(5, another);
    assert(!pc5_store_begin(va(6)));
    pc5_store_finish(va(5), pc5_store.capture);
    assert(writes == 3 && !pc5_store_begin(va(6)));
    fail_write = 0;
    pc5_store_finish(va(5), pc5_store.capture);
    assert(writes == 4 && pc5_store_begin(va(6)));
    pc5_store_cancel(va(6));
    check(5, another);
    fail_read = 1;
    assert(!pc5_store_load(va(4)));
    fail_read = 0;
    r = &pc5_store.records[*pc5_store_find(va(4)) - 1];
    mock[r->first - 1][PAGE_BYTES-1] ^= 0x40;
    assert(!pc5_store_load(va(4)));
    mock[r->first - 1][PAGE_BYTES-1] ^= 0x40;
    check(4, raw);
    check(5, another);
    fail_write = 1;
    capture(6, raw);
    check(6, raw);
    pc5_store_drop(va(6));
    fail_write = 0;
    for (unsigned i = 0; i <= 6; ++i) pc5_store_drop(va(i));
    empty();
}

/* A zero page keeps its identity even after the capture buffer and
 * reserved slot are reused. No packed cell or disk I/O is required. */
static void implicit_zero(unsigned i)
{
    static const unsigned char zero[PAGE_BYTES];
    unsigned active = pc5_store.active, closed = pc5_store.closed;
    unsigned ram = pc5_store.ram.used, disk = pc5_store.disk.used;
    unsigned rd = reads, wr = writes;
    for (unsigned kind = PC5_KIND_CLOSED; kind <= PC5_KIND_RW; ++kind) {
        unsigned char *p = (pc5_store_begin)(va(i), kind);
        assert(p && pc5_store.disk.used == disk + 1);
        memset(p, 0, PAGE_BYTES);
        pc5_store_finish(va(i), p);
        memset(p, 0x5a, PAGE_BYTES);
        memset(pc5_store.decoded, 0xcc, PAGE_BYTES);
        assert(!pc5_store.pending && pc5_store.active == active + 1);
        assert(pc5_store.closed == closed + (kind == PC5_KIND_CLOSED));
        assert(pc5_store.disk.used == disk && pc5_store.ram.used == ram);
        struct pc5_page_record *r = &pc5_store.records[*pc5_store_find(va(i)) - 1];
        assert(!r->first && !r->length && r->kind == kind && r->crc == pc5_page_checksum(zero));
        check(i, zero);
        r->crc ^= 1;
        assert(!pc5_store_load(va(i)));
        r->crc ^= 1;
        r->first = 1;
        assert(!pc5_store_load(va(i)));
        r->first = 0;
        check(i, zero);
        pc5_store_drop(va(i));
        assert(pc5_store.active == active && pc5_store.closed == closed);
        assert(pc5_store.disk.used == disk && pc5_store.ram.used == ram && rd == reads && wr == writes);
    }
}

static void zero_edges(void)
{
    unsigned char page[PAGE_BYTES] = {0};
    implicit_zero(0);
    for (unsigned i = 0; i < PAGE_BYTES; ++i) {
        page[i] = 1u << (i & 7);
        assert(!pc5_store_is_zero(page));
        page[i] = 0;
    }
    capture(0, payload);
    assert(pc5_store.ram.used == 1 && !pc5_store.disk.used);
    check(0, payload);
    pc5_store_drop(va(0));
    empty();
}

static void collision(void)
{
    unsigned bucket_ids[PC5_STORE_DEPTH];
    static const unsigned char zero[PAGE_BYTES];
    unsigned n = 0;
    for (unsigned i = 0; i < PC5_STORE_BUCKETS * 64u; ++i) {
        uint64_t key = va(i) / PAGE_BYTES;
        key ^= key >> 17;
        if ((key * UINT64_C(0x9e3779b97f4a7c15)) >> 46) continue;
        if (n == PC5_STORE_DEPTH) {
            assert(!pc5_store_begin(va(i)));
            pc5_store_drop(va(bucket_ids[7]));
            bucket_ids[7] = i;
            capture(i, zero);
            break;
        }
        bucket_ids[n++] = i;
        capture(i, zero);
    }
    assert(n == PC5_STORE_DEPTH);
    for (unsigned i = 0; i < n; ++i) {
        check(bucket_ids[i], zero);
        pc5_store_drop(va(bucket_ids[i]));
    }
    empty();
}
static void capacity(void)
{
    const int count = PC5_STORE_CELLS + DISK_PAGES;
    empty();
    memset(&pc5_store, 0, sizeof(pc5_store));
    capacity_disk = 1;
    /* Populate all metadata, but only transfer payloads at the boundaries.
     * Rechecking CRC on 8 GiB would overwhelm the portable sanitizer run. */
    for (int i = 0; i < count; ++i) {
        if (i == count - 1) {
            assert(pc5_store.ram.used == PC5_STORE_CELLS && pc5_store.disk.used == DISK_PAGES - 1);
            implicit_zero(i);
        }
        if (i < PC5_STORE_CELLS || i == count - 1 || i == PC5_STORE_CELLS + 65535 ||
            i == PC5_STORE_CELLS + 65536 || i == PC5_STORE_CELLS + 131072) {
            capture(i, payload);
        } else {
            assert(pc5_store_begin(va(i)));
            struct pc5_page_record *r = &pc5_store.records[pc5_store.pending - 1];
            assert(r->first == (unsigned)i - PC5_STORE_CELLS + 1);
            r->length = PC5_CODEC_BYTES;
            pc5_store.pending = 0;
        }
    }
    assert(pc5_store_active() == count && !pc5_store_begin(va(count)));
    assert(pc5_store.ram.used == PC5_STORE_CELLS && pc5_store.disk.used == DISK_PAGES);
    for (int i = count; i-- > 0;) {
        if (i < PC5_STORE_CELLS || written[i - PC5_STORE_CELLS]) check(i, payload);
        uint32_t *link = pc5_store_find(va(i));
        assert(link && *link && pc5_store.records[*link - 1].addr == va(i));
        pc5_store_drop(va(i));
    }
    empty();
    capture(0, payload);
    check(0, payload);
    pc5_store_drop(va(0));
    empty();
}
int main(void)
{
    transaction();
    recovery();
    zero_edges();
    collision();
    capacity();
    printf("PC5 page store: %u records, implicit zeros, collisions, full reuse, CRC and failed I/O passed, BSS=%zu\n",
           PC5_STORE_RECORDS, sizeof(pc5_store));
}
