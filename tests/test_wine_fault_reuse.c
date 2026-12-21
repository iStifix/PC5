/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "pw_page_codec.h"

enum { LEN = PC5_CODEC_BYTES };
static unsigned char data[3][LEN];
static unsigned commits, unpacks;
static int result, fault_recycling;
static char path[64];
static void *va(unsigned i) { return (void *)(UINT64_C(0x240000000) + i * LEN); }

int __real_open(const char *name, int flags, ...)
{
    (void)name;
    assert(flags & O_EXCL);
    strcpy(path, "/tmp/pc5-fault-reuse-XXXXXX");
    return mkstemp(path);
}
int __real_close(int fd) { return close(fd); }
int __real_unlink(const char *name) { (void)name; return unlink(path); }
int __wine_ps5_spill_commit(void *addr, void *dst)
{
    unsigned i = ((uintptr_t)addr - (uintptr_t)va(0)) / LEN;
    assert(i < 3);
    memcpy(dst, data[i], LEN);
    return 0;
}
int __wine_ps5_restore_commit(void *addr, const void *buf, size_t n)
{
    unsigned i = ((uintptr_t)addr - (uintptr_t)va(0)) / LEN;
    assert(i < 3 && n == LEN && !memcmp(buf, data[i], LEN));
    ++commits;
    return result;
}
int __wine_ps5_closed_spill(void *addr, void *dst) { return __wine_ps5_spill_commit(addr, dst); }
int __wine_ps5_closed_restore(void *addr, const void *buf) { return __wine_ps5_restore_commit(addr, buf, LEN); }
static int counted_unpack(const unsigned char *src, size_t size, unsigned char *dst)
{
    ++unpacks;
    return pc5_unpack_page(src, size, dst);
}
#define pc5_unpack_page counted_unpack
#include "pw_wine_private_store.h"
#undef pc5_unpack_page

static int load(unsigned i, int rc)
{
    result = rc;
    errno = EDOM;
    int status = __wine_ps5_load_rw(va(i));
    assert(errno == EDOM);
    return status;
}

static void retry_chain(unsigned i)
{
    unsigned reads = private_read_calls, decodes = unpacks, calls = commits;
    assert(!__wine_ps5_save_rw(va(i)));
    __wine_ps5_fault_scope(va(i));
    assert(load(i, -ENOMEM) == -ENOMEM);
    /* A clean page was reclaimed but lost to a competing allocator. */
    assert(load(i, -ENOMEM) == -ENOMEM);
    fault_recycling = 1;
    __wine_ps5_batch_begin();
    assert(!__wine_ps5_save_rw(va(2)));
    assert(!__wine_ps5_batch_end());
    fault_recycling = 0;
    assert(!load(i, 0));
    __wine_ps5_fault_scope(NULL);
    assert(!__wine_ps5_drop_rw(va(2)));
    assert(commits == calls + 3);
    assert(private_read_calls == reads + (i == 0) && unpacks == decodes + (i == 1));
    assert(!pc5_store_active() && pc5_swap_fd < 0);
}

static void invalidation(void)
{
    assert(!__wine_ps5_save_rw(va(0)));
    unsigned reads = private_read_calls;
    /* Host preparation and a second fault must fetch their own bytes. */
    assert(load(0, -ENOMEM) == -ENOMEM);
    __wine_ps5_fault_scope(va(0));
    assert(load(0, -ENOMEM) == -ENOMEM);
    __wine_ps5_fault_scope(NULL);
    __wine_ps5_fault_scope(va(0));
    assert(load(0, -ENOMEM) == -ENOMEM && private_read_calls == reads + 3);
    /* A failed native publication other than ENOMEM consumes the ticket. */
    assert(load(0, -EIO) == -1 && private_read_calls == reads + 3);
    assert(load(0, -ENOMEM) == -ENOMEM && private_read_calls == reads + 4);
    /* Never publish corrupted scratch bytes. A fresh load can recover. */
    unsigned calls = commits;
    pc5_store.decoded[LEN - 1] ^= 1;
    assert(load(0, 0) == -1 && commits == calls);
    assert(load(0, -ENOMEM) == -ENOMEM && private_read_calls == reads + 5);
    /* A failing load of a different page also overwrites decoded[]. */
    assert(!__wine_ps5_save_rw(va(1)));
    assert(load(1, -ENOMEM) == -ENOMEM);
    assert(!load(0, 0) && private_read_calls == reads + 6);
    assert(!load(1, 0));
    __wine_ps5_fault_scope(NULL);
    assert(!pc5_store_active() && pc5_swap_fd < 0);
}

static void replaced_record(void)
{
    for (unsigned i = 0; i < 2; ++i) {
        assert(!__wine_ps5_save_rw(va(i)));
        __wine_ps5_fault_scope(va(i));
        assert(load(i, -ENOMEM) == -ENOMEM);
        uint32_t id = *pc5_store_find((uintptr_t)va(i));
        uint32_t slot = pc5_store.records[id - 1].first;
        assert(!__wine_ps5_drop_rw(va(i)));
        data[i][LEN / 2] ^= 0xc3;
        assert(!__wine_ps5_save_rw(va(i)));
        assert(*pc5_store_find((uintptr_t)va(i)) == id && pc5_store.records[id - 1].first == slot);
        assert(!load(i, 0));
        __wine_ps5_fault_scope(NULL);
    }
    assert(!pc5_store_active() && !pc5_store.ram.used && !pc5_store.disk.used && pc5_swap_fd < 0);
}

int main(void)
{
    (void)pc5_swap_report;
    for (unsigned i = 0; i < LEN; ++i) {
        data[0][i] = (unsigned char)(i * 17 + i / 101);
        data[1][i] = i < 64 ? data[0][i] : 0;
        data[2][i] = (unsigned char)(i * 11 + i / 97);
    }
    retry_chain(0);
    retry_chain(1);
    invalidation();
    replaced_record();
    puts("Wine fault retry passed one read/decode for three publications, CRC, scope, drop and reuse");
}
