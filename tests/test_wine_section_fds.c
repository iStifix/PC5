/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>

/* Compile the server's admission policy with the same mapping flags. */
#define FILE_MAPPING_ACCESS 0x20000000u
#define FILE_MAPPING_WRITE  0x40000000u
#define FILE_MAPPING_IMAGE  0x80000000u

struct fd {
    unsigned int access, ps5_file, ps5_dir, ps5_pinned, cacheable, ps5_live, writable;
};
static int ps5_file_writable(struct fd *fd) { return !fd->ps5_dir && fd->writable; }
static unsigned int ps5_pinned_count;
static unsigned int ps5_cached_files_limit(void) { return 48; }
static void ps5_remove_live_file(struct fd *fd)
{
    assert(fd->ps5_live);
    fd->ps5_live = 0;
}

#include "ps5_section_policy.inc"

int main(void)
{
    struct fd file = {.ps5_file = 1, .cacheable = 1, .ps5_live = 1};
    for (unsigned i = 0; i < 700; ++i) {
        struct fd section = file;
        section.access = FILE_MAPPING_ACCESS;
        ps5_set_file_cacheable(&section);
        assert(section.ps5_live && !section.ps5_pinned && !section.cacheable && !ps5_pinned_count);
        struct fd reader = file;
        ps5_set_file_cacheable(&reader);
        assert(reader.ps5_live && !reader.ps5_pinned && !reader.cacheable && !ps5_pinned_count);
    }
    struct fd image = {.access = FILE_MAPPING_ACCESS | FILE_MAPPING_IMAGE, .cacheable = 1};
    ps5_set_file_cacheable(&image);
    assert(image.cacheable && !image.ps5_pinned);
    struct fd writable = file;
    writable.writable = 1;
    writable.access = FILE_MAPPING_ACCESS | FILE_MAPPING_WRITE;
    ps5_set_file_cacheable(&writable);
    assert(writable.cacheable && writable.ps5_pinned && !writable.ps5_live);
    ps5_set_file_cacheable(&writable);
    assert(ps5_pinned_count == 1);
    for (unsigned i = 1; i <= ps5_cached_files_limit(); ++i) {
        struct fd ordinary = file;
        ordinary.writable = 1;
        ps5_set_file_cacheable(&ordinary);
        assert(ordinary.ps5_pinned == (i < ps5_cached_files_limit()));
        assert(ordinary.ps5_live == !ordinary.ps5_pinned);
    }
    assert(ps5_pinned_count == ps5_cached_files_limit());
    puts("Wine PS5 data sections remain parkable across 700 requests, ordinary file budget preserved");
    return 0;
}
