/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* No storage device exists in this test. Even an attempted disk access
 * from the resident path must be detected. */
static unsigned disk_reads, disk_writes;
static int pc5_disk_read(unsigned slot, void *dst)
{
    (void)slot; (void)dst;
    ++disk_reads;
    return -1;
}
static int pc5_disk_write(unsigned slot, const void *src)
{
    (void)slot; (void)src;
    ++disk_writes;
    return -1;
}
#define PC5_TELEMETRY 1
#define PC5_RESIDENT_BANKS
#define PC5_RESIDENT_BATCH
static struct { unsigned active; } pc5_batch;
static int fault_recycling;
#include "pw_page_store.h"

enum { PAGE_SIZE_PC5 = PC5_CODEC_BYTES, LOGICAL_PAGES = 17 * 4096 };
_Static_assert((uint64_t)LOGICAL_PAGES * PAGE_SIZE_PC5 > (UINT64_C(1) << 30), "more than 1 GiB live");
_Static_assert(sizeof(struct pc5_ram_block) == PC5_RAM_BYTES, "bank accounting includes headers");
_Static_assert(PC5_RAM_PAGE * PC5_STORE_CELL == PAGE_SIZE_PC5, "raw page reservation");
_Static_assert(offsetof(struct pc5_ram_block, data) % 64 == 0, "aligned cell payload");
_Static_assert(PC5_RAM_CELLS < 1024 && PC5_RAM_CELLS >= PC5_RAM_PAGE, "one-based cell index");
_Static_assert(PC5_RAM_BANKS % 64 == 0 && PC5_RAM_BANKS <= 4096, "two-level bank map");

/* Match the one retired-bank ticket included in resident_ram telemetry.
 * This fixture owns the attached blocks directly, with no retired bank. */
struct retirement_charge {
    struct pc5_ram_block *alias;
    int64_t offset;
    unsigned pending;
    uint64_t retry;
};

static uintptr_t address(unsigned n)
{
    return UINT64_C(0x240000000) + (uintptr_t)n * PAGE_SIZE_PC5;
}

static struct pc5_page_record *record(unsigned n)
{
    uint32_t *link = pc5_store_find(address(n));
    assert(link && *link);
    struct pc5_page_record *r = pc5_record(*link);
    assert(r && r->addr == address(n) && r->kind == PC5_KIND_RW);
    return r;
}

static unsigned index_of(const struct pc5_page_record *r)
{
    assert(r->first & PC5_RAM_TAG);
    return (r->first & ~(PC5_RAM_TAG | PC5_RAM_RAW)) >> 10;
}

static void no_disk(void)
{
    assert(!disk_reads && !disk_writes && !pc5_store.disk.used && !pc5_store.ram.used);
}

static unsigned attach_bank(void)
{
    unsigned i = pc5_ram_vacant();
    assert(i < PC5_RAM_BANKS && !pc5_ram.slots[i].block);
    struct pc5_ram_block *block = aligned_alloc(PAGE_SIZE_PC5, PC5_RAM_BYTES);
    assert(block);
    /* The production mapping need not contain zeros. */
    memset(block, 0xa5, sizeof(*block));
    pc5_ram_attach(i, block, (int64_t)i * PC5_RAM_BYTES);
    return i;
}

static void detach_bank(unsigned i)
{
    struct pc5_ram_slot *s = &pc5_ram.slots[i];
    assert(!s->used && s->block && !pc5_ram.selected);
    struct pc5_ram_block *block = s->block;
    pc5_ram_detach(i);
    assert(!s->block);
    free(block);
}

static unsigned bit(const uint64_t *map, unsigned i)
{
    return (map[i / 64] >> (i & 63)) & 1;
}

static void audit(void)
{
    unsigned banks = 0, total = 0;
    assert(pc5_ram.high <= PC5_RAM_BANKS && !pc5_ram.selected && !pc5_store.pending);
    for (unsigned group = 0; group < PC5_RAM_BANKS / 64; ++group) {
        assert(!!pc5_ram.ready[group] == ((pc5_ram.groups >> group) & 1));
        assert(!!pc5_ram.empty[group] == ((pc5_ram.idle >> group) & 1));
        assert(!!pc5_ram.unused[group] == ((pc5_ram.holes >> group) & 1));
    }
    for (unsigned i = 0; i < PC5_RAM_BANKS; ++i) {
        const struct pc5_ram_slot *s = &pc5_ram.slots[i];
        const struct pc5_ram_block *b = s->block;
        assert(bit(pc5_ram.unused, i) == (i < pc5_ram.high && !b));
        assert(bit(pc5_ram.ready, i) == (b && s->used <= PC5_RAM_CELLS - PC5_RAM_PAGE));
        assert(bit(pc5_ram.empty, i) == (b && !s->used));
        if (!b) continue;
        assert(i < pc5_ram.high && s->used <= s->high && s->high <= PC5_RAM_CELLS);
        unsigned free_count = 0, owned = 0;
        unsigned char seen[PC5_RAM_CELLS] = {0};
        for (unsigned j = s->head; j; j = b->next[j - 1]) {
            assert(j <= s->high && !seen[j - 1] && !b->owner[j - 1]);
            seen[j - 1] = 1;
            ++free_count;
        }
        for (unsigned j = 0; j < s->high; ++j) {
            if (b->owner[j]) ++owned;
            else assert(seen[j]);
        }
        assert(owned == s->used && owned + free_count == s->high);
        total += owned;
        ++banks;
    }
    assert(banks == pc5_ram.count && total == pc5_ram.cells);
    no_disk();
}

static void empty_banks(void)
{
    audit();
    assert(!pc5_store_active() && !pc5_ram.pages && !pc5_ram.cells && !pc5_ram.raw);
    while (pc5_ram.idle) detach_bank(pc5_ram_first(pc5_ram.empty, pc5_ram.idle));
    assert(!pc5_ram.count && !pc5_ram.groups && !pc5_ram.idle);
    audit();
}

/* Vary literal prefix length, payload and the boundary between literal
 * and zero runs. Regenerate a page by number instead of retaining a GiB
 * of reference data alongside the real live store. */
static void pattern(unsigned char *page, unsigned n, size_t bytes)
{
    uint32_t x = UINT32_C(0x65202713) + n * UINT32_C(0x9e3779b9);
    if (!x) x = 1;
    assert(bytes <= PAGE_SIZE_PC5 && !(bytes % 4));
    for (size_t i = 0; i < bytes; i += 4) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        memcpy(page + i, &x, sizeof(x));
    }
    memset(page + bytes, 0, PAGE_SIZE_PC5 - bytes);
}

static void example(unsigned char *page, unsigned n)
{
    static const unsigned widths[] = {8, 88, 224, 244, 256, 332, 656, 888,
                                      1092, 1628, 2048, 2456, 3160, 4000, 4544, 5596};
    pattern(page, n, widths[n & 15]);
}

/* Mirror the resident portion of the VM transaction. The mock caller
 * owns the alias until the writer is quiesced at the freeze boundary. */
static int preview(unsigned n, const unsigned char *page)
{
    if (!pc5_ram.groups) attach_bank();
    unsigned i = pc5_ram_first(pc5_ram.ready, pc5_ram.groups);
    assert(pc5_ram.slots[i].used <= PC5_RAM_CELLS - PC5_RAM_PAGE);
    assert(pc5_store_reserve(address(n), PC5_KIND_RW, 1) == pc5_store.capture);
    pc5_ram.selected = i + 1;
    pc5_ram.frozen = 0;
    if (pc5_ram_try(page)) return 1;
    pc5_ram.selected = 0;
    pc5_store_cancel(address(n));
    return 0;
}

static void publish(unsigned n, const unsigned char *page)
{
    struct pc5_page_record *r = record(n);
    assert(pc5_store.pending && pc5_ram.selected && r->length == PC5_STORE_BUSY && r->first == UINT32_MAX);
    unsigned i = pc5_ram.selected - 1;
    pc5_ram_freeze(page);
    assert(pc5_ram.frozen && !memcmp(pc5_store.capture, page, PAGE_SIZE_PC5));
    pc5_ram.selected = 0;
    if (pc5_store_is_zero(pc5_store.capture)) {
        r->first = r->length = 0;
        r->crc = pc5_page_checksum(pc5_store.capture);
        ++pc5_ram.zeros;
    } else {
        unsigned length = pc5_ram.preview;
        pc5_ram_publish(r, i, length ? pc5_store.encoded : pc5_store.capture, length);
        assert(index_of(r) == i);
    }
    pc5_store.pending = 0;
}

static void save(unsigned n, const unsigned char *page)
{
    assert(preview(n, page));
    publish(n, page);
}

static void check(unsigned n, const unsigned char *page)
{
    const unsigned char *p = pc5_store_load(address(n));
    assert(p && !memcmp(p, page, PAGE_SIZE_PC5));
}

static void maps(void)
{
    /* Exercise the highest bit in every bitmap word without allocating
     * the full 768 MiB bank capacity. */
    for (unsigned i = 0; i < PC5_RAM_BANKS; ++i) pc5_ram_mark(pc5_ram.ready, &pc5_ram.groups, i, 1);
    for (unsigned i = 0; i < PC5_RAM_BANKS; ++i) {
        assert(pc5_ram.groups && pc5_ram_first(pc5_ram.ready, pc5_ram.groups) == i);
        pc5_ram_mark(pc5_ram.ready, &pc5_ram.groups, i, 0);
    }
    assert(!pc5_ram.groups && pc5_ram_vacant() == 0);
    for (unsigned i = 0; i < 66; ++i) assert(attach_bank() == i);
    detach_bank(64);
    detach_bank(0);
    detach_bank(63);
    audit();
    assert(attach_bank() == 0);
    assert(attach_bank() == 63);
    assert(attach_bank() == 64);
    empty_banks();
}

static void transaction(void)
{
    unsigned char page[PAGE_SIZE_PC5];
    /* The legacy implicit-zero record can coexist with a reserved RAM
     * record. Dropping it must never touch resident cells. */
    unsigned char *dst = pc5_store_begin(address(3), PC5_KIND_CLOSED);
    assert(dst);
    memset(dst, 0, PAGE_SIZE_PC5);
    pc5_store_finish(address(3), dst);
    assert(pc5_store.closed == 1);
    pattern(page, 1, PAGE_SIZE_PC5);
    assert(!preview(1, page) && pc5_ram.refused == 1 && !pc5_store.pending);
    assert(!pc5_store_load(address(1)) && pc5_store_active() == 1);
    pattern(page, 1, 512);
    assert(preview(1, page));
    assert(!pc5_store_load(address(1)) && !pc5_store_reserve(address(2), PC5_KIND_RW, 1));
    pc5_ram.selected = 0;
    pc5_store_cancel(address(1));
    assert(pc5_store_active() == 1);
    save(1, page);
    assert(!pc5_store_reserve(address(1), PC5_KIND_RW, 1));
    memset(page, 0, sizeof(page));
    save(2, page);
    assert(!record(2)->first && pc5_ram.pages == 1);
    check(2, page);
    check(3, page);
    for (unsigned i = 1; i <= 3; ++i) pc5_store_drop(address(i));
    empty_banks();
}

static void reject_chain(unsigned n, struct pc5_ram_slot *slot)
{
    uint64_t failures = pc5_ram.failures;
    unsigned cells = pc5_ram.cells, pages = pc5_ram.pages, used = slot->used;
    uint16_t head = slot->head;
    struct pc5_page_record *r = record(n);
    assert(!pc5_store_load(address(n)));
    pc5_store_drop(address(n));
    assert(record(n) == r && slot->head == head && slot->used == used);
    assert(pc5_ram.cells == cells && pc5_ram.pages == pages && pc5_ram.failures == failures + 2);
}

static void damage(void)
{
    unsigned char page[2][PAGE_SIZE_PC5];
    for (unsigned n = 0; n < 2; ++n) {
        pattern(page[n], n, 3000);
        save(n, page[n]);
    }
    struct pc5_page_record *r = record(0), *other = record(1);
    assert(index_of(r) == index_of(other));
    struct pc5_ram_slot *slot = &pc5_ram.slots[index_of(r)];
    struct pc5_ram_block *b = slot->block;
    unsigned head = r->first & 1023, tail = head;
    uint16_t next = b->next[head - 1];
    assert(next);
    while (b->next[tail - 1]) tail = b->next[tail - 1];
    r->crc ^= 1;
    assert(!pc5_store_load(address(0)));
    r->crc ^= 1;
    b->data[next - 1][0] ^= 1;
    assert(!pc5_store_load(address(0)));
    b->data[next - 1][0] ^= 1;
    b->next[head - 1] = 0;
    reject_chain(0, slot);
    b->next[head - 1] = head;
    reject_chain(0, slot);
    b->next[head - 1] = PC5_RAM_CELLS + 1;
    reject_chain(0, slot);
    b->next[head - 1] = other->first & 1023;
    reject_chain(0, slot);
    b->next[head - 1] = next;
    b->next[tail - 1] = head;
    reject_chain(0, slot);
    b->next[tail - 1] = 0;
    __typeof__(b->owner[0]) original_owner = b->owner[next - 1];
    b->owner[next - 1] = b->owner[(other->first & 1023) - 1];
    reject_chain(0, slot);
    b->owner[next - 1] = original_owner;
    uint32_t first = r->first;
    uint16_t len = r->length;
    r->first = other->first;
    r->length = other->length;
    reject_chain(0, slot);
    r->first = first;
    r->length = len;
    uint16_t high = slot->high;
    slot->high = PC5_RAM_CELLS + 1;
    reject_chain(0, slot);
    slot->high = high;
    for (unsigned n = 0; n < 2; ++n) {
        check(n, page[n]);
        pc5_store_drop(address(n));
    }
    empty_banks();
}

static void *rewrite(void *arg)
{
    pattern(arg, 1234, PAGE_SIZE_PC5);
    return NULL;
}

static void writer_between_snapshots(void)
{
    unsigned char page[PAGE_SIZE_PC5];
    /* Fill a bank to the last slot where a raw page is still admissible. */
    const unsigned fill = PC5_RAM_CELLS - PC5_RAM_PAGE;
    memset(page, 7, sizeof(page));
    for (unsigned n = 0; n < fill; ++n) save(n, page);
    assert(pc5_ram.cells == fill && pc5_ram.count == 1);
    assert(preview(fill, page) && pc5_ram.preview == 14);
    pthread_t writer;
    uint64_t changed = pc5_ram.changed;
    /* Deterministically model a guest write while the capture is pending.
     * Join before freeze, just as remapping quiesces all old writers.
     * The test itself has no unsynchronized read/write of C storage. */
    assert(!pthread_create(&writer, NULL, rewrite, page));
    assert(!pthread_join(writer, NULL));
    publish(fill, page);
    assert(!pc5_ram.preview && pc5_ram.changed == changed + 1);
    assert(!pc5_ram.groups && pc5_ram.cells == PC5_RAM_CELLS && pc5_ram.raw == 1);
    struct pc5_page_record *raw = record(fill);
    assert((raw->first & PC5_RAM_RAW) && raw->length == PC5_RAM_UNPACKED);
    check(fill, page);
    struct pc5_ram_block *b = pc5_ram.slots[index_of(raw)].block;
    unsigned tail = raw->first & 1023;
    while (b->next[tail - 1]) tail = b->next[tail - 1];
    b->data[tail - 1][PC5_STORE_CELL - 1] ^= 1;
    assert(!pc5_store_load(address(fill)));
    b->data[tail - 1][PC5_STORE_CELL - 1] ^= 1;
    check(fill, page);
    pc5_store_drop(address(fill));
    assert(pc5_ram.groups && !pc5_ram.raw);
    /* Only the final byte changed. Re-encode the new compressible image. */
    memset(page, 7, sizeof(page));
    assert(preview(fill, page));
    page[PAGE_SIZE_PC5 - 1] ^= 1;
    publish(fill, page);
    assert(pc5_ram.changed == changed + 2 && pc5_ram.preview && !pc5_ram.raw);
    check(fill, page);
    for (unsigned n = 0; n <= fill; ++n) pc5_store_drop(address(n));
    empty_banks();
}

static void inline_batch(void)
{
    unsigned char page[PAGE_SIZE_PC5];
    pattern(page, 91, 2688);
    attach_bank();
    pc5_ram.inline_credit = 1;
    pc5_batch.active = 1;
    uint64_t direct = pc5_ram.direct;
    for (unsigned i = 0; i < 3; ++i) {
        fault_recycling = !i;
        unsigned char *dst = pc5_store_begin(address(i), PC5_KIND_RW);
        assert(dst);
        memcpy(dst, page, sizeof(page));
        pc5_store_finish(address(i), dst);
        assert(!!(record(i)->first & PC5_RAM_TAG) == (i == 1));
        assert(pc5_ram.inline_credit == (i == 0));
        check(i, page);
        pc5_store_drop(address(i));
    }
    assert(pc5_ram.direct == direct + 1);
    pc5_batch.active = 0;
    empty_banks();
}

static void corpus(void)
{
    unsigned char page[PAGE_SIZE_PC5];
    uint64_t before[4], encoded = pc5_ram.encoded;
    memcpy(before, pc5_ram.sizes, sizeof(before));
    for (unsigned n = 0; n < LOGICAL_PAGES; ++n) {
        example(page, n);
        save(n, page);
    }
    assert(pc5_store_active() == LOGICAL_PAGES && pc5_ram.pages == LOGICAL_PAGES && !pc5_ram.raw);
    for (unsigned i = 0; i < 4; ++i) assert(pc5_ram.sizes[i] > before[i]);
    audit();
    const uint64_t gross = (uint64_t)pc5_ram.pages * PAGE_SIZE_PC5;
    const uint64_t charge = (uint64_t)pc5_ram.count * PC5_RAM_BYTES + sizeof(pc5_ram) +
                            sizeof(struct retirement_charge) + (uint64_t)pc5_ram.pages * sizeof(struct pc5_page_record);
    assert(gross > charge && pc5_ram.count > 64);
    printf("PC5 resident synthetic pages=%u banks=%u gross=%" PRIu64 " charge=%" PRIu64
           " net=%" PRIu64 " encoded=%" PRIu64 " bytes bins=%" PRIu64 "/%" PRIu64 "/%" PRIu64 "/%" PRIu64 "\n",
           pc5_ram.pages, pc5_ram.count, gross, charge, gross - charge, pc5_ram.encoded - encoded,
           pc5_ram.sizes[0] - before[0], pc5_ram.sizes[1] - before[1],
           pc5_ram.sizes[2] - before[2], pc5_ram.sizes[3] - before[3]);
    const unsigned peak_records = pc5_store.records_high, peak_banks = pc5_ram.count;
    /* Exercise mixed holes without touching pages retained by other slots. */
    for (unsigned pass = 1; pass <= 3; ++pass) {
        for (unsigned n = 0; n < LOGICAL_PAGES; n += 4) {
            example(page, n + (pass - 1) * LOGICAL_PAGES);
            check(n, page);
            pc5_store_drop(address(n));
        }
        audit();
        for (unsigned n = 0; n < LOGICAL_PAGES; n += 4) {
            example(page, n + pass * LOGICAL_PAGES);
            save(n, page);
        }
        assert(pc5_store.records_high == peak_records);
        /* First-fit leaves up to one raw-page reserve per bank. */
        assert(pc5_ram.count <= peak_banks + 2);
        audit();
    }
    /* 4099 is coprime to 17 * 4096. Visit every live record exactly once. */
    for (unsigned k = 0; k < LOGICAL_PAGES; ++k) {
        unsigned n = (k * 4099u) % LOGICAL_PAGES;
        example(page, n + (n % 4 ? 0 : 3 * LOGICAL_PAGES));
        check(n, page);
        pc5_store_drop(address(n));
    }
    empty_banks();
}

int main(void)
{
    maps();
    transaction();
    damage();
    writer_between_snapshots();
    inline_batch();
    corpus();
    puts("PC5 resident banks passed bounds, ownership, CRC, capture races, fragmented reuse and zero disk I/O");
    return 0;
}
