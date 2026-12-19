/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pw_page_codec.h"

enum { PAGE_BYTES = 16384 };
static unsigned char in[PAGE_BYTES + 8], record[PAGE_BYTES + 8], out[PAGE_BYTES + 8];
static uint32_t seed = 1;

static uint32_t sample(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static size_t roundtrip(unsigned offset)
{
    unsigned char *src = in + offset, *packed = record + 1, *dst = out + 3;
    memset(record, 0x97, sizeof(record));
    memset(out, 0xa5, sizeof(out));
    size_t n = pc5_pack_page(src, packed, PAGE_BYTES);
    assert(n && n < PAGE_BYTES && record[0] == 0x97 && packed[PAGE_BYTES] == 0x97);
    assert(!pc5_unpack_page(packed, n, dst));
    assert(!memcmp(src, dst, PAGE_BYTES));
    assert(out[2] == 0xa5 && dst[PAGE_BYTES] == 0xa5);
    assert(pc5_pack_page(src, packed, n) == n);
    packed[n-1] = 0x42;
    assert(!pc5_pack_page(src, packed, n - 1) && packed[n-1] == 0x42);
    assert(pc5_pack_page(src, packed, SIZE_MAX) == n);
    assert(pc5_unpack_page(packed, n - 1, dst));
    assert(pc5_unpack_page(packed, n + 1, dst));
    return n;
}

static void corruption(void)
{
    memset(in, 0, sizeof(in));
    memset(in + 16, 0x7e, 128);
    for (unsigned i = 0; i < 24; ++i) in[4096 + i] = (unsigned char)i;
    memset(in + PAGE_BYTES - 8, 0x12, 8);
    size_t n = roundtrip(0);
    for (size_t i = 0; i < n; ++i) {
        for (unsigned bit = 1; bit < 256; bit <<= 1) {
            record[1 + i] ^= bit;
            assert(pc5_unpack_page(record + 1, n, out + 3));
            record[1 + i] ^= bit;
        }
    }
    for (size_t i = 0; i < n; ++i) assert(pc5_unpack_page(record + 1, i, out + 3));
    assert(pc5_unpack_page(record + 1, SIZE_MAX, out + 3));
    assert(pc5_unpack_page(record + 1, PAGE_BYTES, out + 3));
    assert(!pc5_pack_page(in, record, 0));
    for (unsigned i = 0; i < 4096; ++i) {
        size_t len = sample() % 128;
        for (size_t j = 0; j < len; ++j) record[j] = (unsigned char)sample();
        assert(pc5_unpack_page(record, len, out + 3));
        assert(out[2] == 0xa5 && out[PAGE_BYTES + 3] == 0xa5);
    }
}

int main(void)
{
    assert(pc5_page_checksum(in) == UINT32_C(0x94640b85));
    assert(roundtrip(0) == 6);
    memset(in, 0xe7, sizeof(in));
    assert(roundtrip(7) == 14);
    for (unsigned i = 0; i < sizeof(in); ++i) in[i] = (unsigned char)sample();
    assert(!pc5_pack_page(in, record, SIZE_MAX));
    corruption();
    for (unsigned trial = 0; trial < 256; ++trial) {
        const unsigned offset = trial % 8;
        for (unsigned i = 0; i < PAGE_BYTES;) {
            unsigned n = (sample() % 32 + 1) * 8;
            if (n > PAGE_BYTES - i) n = PAGE_BYTES - i;
            unsigned char *p = in + offset + i;
            if (sample() & 1) {
                for (unsigned j = 0; j < n; ++j) p[j] = (unsigned char)sample();
            } else memset(p, sample() & 1 ? 0 : 0x23, n);
            i += n;
        }
        roundtrip(offset);
    }
    puts("PC5 page codec: 16 KiB CRC32C, 256 unaligned round trips, capacity, corruption and truncation passed");
}
