/* SPDX-License-Identifier: LGPL-2.1-or-later */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "pw_page_codec.h"

_Static_assert(PC5_FAST_SCRATCH_WORDS <= 4096, "caller scratch limit");
enum { P = PC5_CODEC_BYTES, PAD = 16 };
static unsigned char input[P + PAD], encoded[P + PAD], decoded[P + PAD];
static uint32_t scratch[PC5_FAST_SCRATCH_WORDS + 2];
static uint32_t state = 780221;
static uint32_t random_word(void)
{
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

enum pattern { ZERO, CONSTANT, STEP32, STEP64, WORDS32, WORDS64, POINTERS, NULLS, SMALL, STRIPES, RANDOM, PATTERNS };
static const char *const names[] = {
    "zero", "constant", "step32", "step64", "period32", "period64", "pointers", "nulls", "small32", "stripes", "random"
};

static void generate(unsigned char *p, enum pattern pattern)
{
    for (unsigned i = 0; i < P/4; ++i) {
        uint32_t a = random_word(), v;
        switch (pattern) {
        case ZERO: v = 0; break;
        case CONSTANT: v = UINT32_C(0xfdad33dd); break;
        case STEP32: v = 10u - 1837u*i; break;
        case WORDS32: v = (i % 39) * 4758421u; break;
        case SMALL: v = a & 4095u; break;
        case STRIPES: v = (i%41 < 35) ? 0 : a; break;
        default: v = a; break;
        }
        pc5_fast_s32(p + i*4, v);
    }
    for (unsigned i = 0; i < P/8; ++i) {
        uint64_t v = (UINT64_C(0x76fdffff0000) + (random_word() & 0xfffff)) << 4;
        switch (pattern) {
        case POINTERS: break;
        case NULLS: if (!(i % 3)) v = 0; break;
        case WORDS64: v = (i % 53) * UINT64_C(0x7712345678997713); break;
        case STEP64: v = UINT64_MAX - 55 + i * UINT64_C(0x7fc0000); break;
        default: continue;
        }
        pc5_codec_store(p + i*8, v);
    }
}

static size_t check(unsigned off, size_t cap, int expected)
{
    unsigned char *src = input + off, *dst = decoded + 3, *rec = encoded + 1;
    scratch[0] = 41568;
    scratch[PC5_FAST_SCRATCH_WORDS + 1] = 143344;
    memset(encoded, 0xd4, sizeof(encoded));
    memset(decoded, 0x45, sizeof(decoded));
    memset(scratch + 1, 0xcf, PC5_FAST_SCRATCH_WORDS * sizeof(*scratch));
    size_t n = pc5_pack_fast(src, rec, cap, scratch + 1);
    if (expected >= 0) assert(!!n == expected);
    assert(!n || (n >= 6 && n <= cap && n < P));
    assert(scratch[0] == 41568 && scratch[PC5_FAST_SCRATCH_WORDS + 1] == 143344);
    assert(encoded[0] == 0xd4 && rec[cap < P ? cap : P] == 0xd4);
    if (!n) return 0;
    assert(pc5_fast_l32(rec) == pc5_page_checksum(src));
    assert(!pc5_unpack_page(rec, n, dst) && !memcmp(src, dst, P));
    assert(decoded[2] == 0x45 && dst[P] == 0x45);
    assert(pc5_unpack_page(rec, n + 1, dst) && pc5_unpack_page(rec, n - 1, dst));
    rec[0] ^= 8;
    assert(pc5_unpack_page(rec, n, dst));
    rec[0] ^= 8;
    assert(pc5_pack_fast(src, rec, n, scratch+1) == n);
    rec[n-1] = 0xcd;
    /* A smaller cap can select a different encoding. */
    size_t smaller = pc5_pack_fast(src, rec, n-1, scratch+1);
    assert(smaller < n && rec[n-1] == 0xcd);
    if (smaller) assert(!pc5_unpack_page(rec, smaller, dst) && !memcmp(src, dst, P));
    return n;
}

static void malformed(void)
{
    memset(input,0,sizeof(input));
    for (unsigned i = 0; i < 18000; ++i) {
        size_t n = 6 + random_word() % 384;
        for (unsigned j=0; j<n; ++j) encoded[j] = (unsigned char)random_word();
        pc5_fast_s16(encoded+4,PC5_FAST_MATCH + random_word()%8);
        assert(pc5_unpack_page(encoded,n,decoded));
    }
    memset(encoded,0,sizeof(encoded));
    pc5_fast_s32(encoded,pc5_page_checksum(input));
    pc5_fast_s16(encoded+4,PC5_FAST_MATCH);
    pc5_fast_s16(encoded+6,0x8000);
    assert(pc5_unpack_page(encoded,8,decoded));
    pc5_fast_s16(encoded+6,0x8001);
    assert(pc5_unpack_page(encoded,8,decoded));
    pc5_fast_s16(encoded+6,1);
    pc5_fast_s16(encoded+12,0xf001);
    pc5_fast_s16(encoded+14,4095);
    assert(!pc5_unpack_page(encoded,16,decoded));
    pc5_fast_s16(encoded+14,4096);
    assert(pc5_unpack_page(encoded,16,decoded));
    pc5_fast_s16(encoded+4,PC5_FAST_BASE32);
    pc5_fast_s16(encoded+6,32 + (1 << 6));
    assert(pc5_unpack_page(encoded,8192,decoded));
    pc5_fast_s16(encoded+4,PC5_FAST_BASE64);
    pc5_fast_s16(encoded+6,0x1000);
    assert(pc5_unpack_page(encoded,16,decoded));
}

#ifdef PC5_CODEC_BENCH
static uint64_t now(void)
{
    struct timespec t;
    assert(!clock_gettime(CLOCK_MONOTONIC,&t));
    return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}
static double bench(unsigned mode, size_t n)
{
    uint64_t delta[9];
    for (unsigned r=0; r<9; ++r) {
        uint64_t start = now();
        for (unsigned pass=0; pass<400; ++pass) {
            if (mode == 2) {
                assert(n && !pc5_unpack_page(encoded,n,decoded));
            } else if (mode == 1) {
                assert(pc5_pack_fast(input,encoded,8192,scratch+1) == n);
            } else {
                (void)pc5_pack_page(input,encoded,8192);
            }
        }
        delta[r] = now()-start;
        for (unsigned j=r; j && delta[j-1]>delta[j]; --j) {
            uint64_t swap=delta[j]; delta[j]=delta[j-1]; delta[j-1]=swap;
        }
    }
    return delta[4] / 400.0;
}
#endif

int main(void)
{
    for (unsigned i = 0; i < PATTERNS; ++i) {
        for (unsigned off = 0; off < 8; ++off) {
            generate(input+off, i);
            size_t n = check(off,8192,i != RANDOM);
            if (i == ZERO) assert(n == 6);
            if (i == CONSTANT) assert(n == 14);
            for (size_t cap = 0; cap < 14; ++cap) check(off,cap,-1);
            for (size_t cap = 256; cap <= 4096; cap *= 2) check(off,cap,-1);
            if (i <= WORDS32) check(off,256,1);
            if (i == WORDS64) check(off,512,1);
            size_t old = pc5_pack_page(input+off,encoded,SIZE_MAX);
            if (old) assert(!pc5_unpack_page(encoded,old,decoded) && !memcmp(input+off,decoded,P));
        }
        generate(input, i);
        size_t legacy = pc5_pack_page(input,encoded,8192);
        size_t fast = pc5_pack_fast(input,encoded,8192,scratch+1);
        printf("%-10s legacy=%5zu fast=%5zu", names[i],legacy,fast);
#ifdef PC5_CODEC_BENCH
        double rle=bench(0,legacy), pack=bench(1,fast);
        printf(" old=%.0f ns pack=%.0f ns unpack=%.0f ns",rle,pack,fast ? bench(2,fast) : 0.0);
#endif
        putchar('\n');
    }
    for (unsigned period = 16; period <= 4096; period *= 2) {
        generate(input, RANDOM);
        for (unsigned i = period; i < P; i += period) memcpy(input + i, input, period);
        check(0,8192,1);
    }
    for (unsigned i=0; i<1024; ++i) {
        unsigned shift = random_word() % 64, width = random_word() % 32;
        uint64_t mask = (UINT64_C(1)<<width)-1;
        for (unsigned j=0; j<P; j+=8) {
            uint64_t v = (random_word() & mask) << shift;
            if (!(i&1)) v += (uint64_t)j << 28;
            if (i%7==0 && (j&8)) v = 0;
            pc5_codec_store(input+j,v);
        }
        check(0,(i&4)? SIZE_MAX : random_word()%P,-1);
    }
    malformed();
    puts("PC5 fast page codec passed 32/64-bit records, cap guards, legacy CRC32C, corruption and truncation");
}
