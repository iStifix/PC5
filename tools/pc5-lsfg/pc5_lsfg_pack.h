/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The PC5 private data file contains Vulkan SPIR-V. It is not a PM4
 * command stream and is never passed to the GPU as a command buffer. */
#ifndef PC5_LSFG_PACK_H
#define PC5_LSFG_PACK_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdbool.h>
#include "pc5_sha_block.h"

struct pc5_ls_image { uint32_t width, height, format, role; };
struct pc5_ls_bind { uint32_t binding, kind, zero, nearest, image; };
struct pc5_ls_pass { uint32_t shader, gx, gy, count; struct pc5_ls_bind binds[17]; };
struct pc5_ls_list { uint32_t count; const struct pc5_ls_pass *passes; };
struct pc5_ls_shader { uint32_t bytes; const uint32_t *code; };
struct pc5_ls_graph {
    uint32_t count;
    const struct pc5_ls_image *images;
    struct pc5_ls_shader shaders[32];
    struct pc5_ls_list real[2], added[2];
    uint8_t block[32];
    uint32_t phase;
};

/* Use the same portable block transform as the title. This digest is
 * specific to our pinned builder and all three checked 50% graphs. */
static inline bool pc5_ls_verified(const void *data, size_t bytes)
{
    static const uint32_t expected[] = {
        0x0d8341ea, 0x6857976b, 0x2abaf688, 0xf0465b15, 0x9ee604e9, 0x548046d0, 0x1bcb9af3, 0x754e0d65
    };
    uint32_t hash[] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
    };
    if (!data || ((uintptr_t)data & 3) || bytes != 1792180 || memcmp(data, "PC5LSV01", 8)) return false;
    const uint8_t *p = (const uint8_t *)data;
    uint64_t bits = bytes * 8;
    for (; bytes >= 64; bytes -= 64, p += 64) pc5_sha_block(hash, p);
    uint8_t tail[128] = {0};
    size_t finish = bytes < 56 ? 64 : 128;
    memcpy(tail, p, bytes);
    tail[bytes] = 128;
    for (unsigned i = 0; i < 8; ++i) tail[finish-1-i] = (uint8_t)(bits >> (8*i));
    pc5_sha_block(hash, tail);
    if (finish > 64) pc5_sha_block(hash, tail+64);
    return !memcmp(hash, expected, sizeof(hash));
}

static inline bool pc5_ls_open(struct pc5_ls_graph *g, const void *data, size_t bytes, unsigned width, unsigned height)
{
    if (!g || !pc5_ls_verified(data, bytes) || sizeof(struct pc5_ls_pass) != 356 ||
        sizeof(struct pc5_ls_image) != 16) return false;
    const uint32_t *p = (const uint32_t *)data, *end = p + bytes/4;
    if (p[2] != 32 || p[3] != 3) return false;
    p += 4;
    struct pc5_ls_graph out;
    memset(&out, 0, sizeof(out));
    for (unsigned i = 0; i < 32; ++i) {
        if (p == end) return false;
        uint32_t n = *p++;
        if ((n & 3) || n < 20 || n/4 > (size_t)(end-p) || *p != 0x07230203) return false;
        out.shaders[i].bytes = n;
        out.shaders[i].code = p;
        p += n/4;
    }
    bool found = false;
    for (unsigned i = 0; i < 3; ++i) {
        if (end-p < 12) return false;
        bool match = p[0] == width && p[1] == height;
        unsigned count = p[2];
        if (count < 4 || count > 256 || p[3] != 20 || (size_t)(end-p) < 12 + 4*count) return false;
        if (match) {
            found = true;
            out.count = count;
            out.phase = p[3];
            memcpy(out.block, p+4, 32);
            out.images = (const struct pc5_ls_image *)(p+12);
        }
        p += 12 + 4*count;
        for (unsigned j = 0; j < 4; ++j) {
            if (p == end) return false;
            unsigned n = *p++;
            if (!n || n > 332 || ((j & 1) && n != 1) || n*89 > (size_t)(end-p)) return false;
            if (match) {
                struct pc5_ls_list *list = (j & 1 ? out.added : out.real) + j/2;
                list->count = n;
                list->passes = (const struct pc5_ls_pass *)p;
                for (unsigned k = 0; k < n; ++k) {
                    const struct pc5_ls_pass *pass = list->passes + k;
                    if (pass->shader >= 32 || !pass->gx || !pass->gy || !pass->count || pass->count > 17) return false;
                    for (unsigned b = 0; b < pass->count; ++b) {
                        const struct pc5_ls_bind *bind = pass->binds+b;
                        if (bind->binding >= 17 || bind->kind > 2 || bind->zero > 1 ||
                            bind->nearest > 1 || bind->image >= count) return false;
                    }
                }
            }
            p += n*89;
        }
    }
    if (!found || p != end) return false;
    *g = out;
    return true;
}
#endif
