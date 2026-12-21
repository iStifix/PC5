/* SPDX-License-Identifier: GPL-3.0-or-later
 * Sparse files exercise 64-bit view offsets with the ordinary 40 MiB mock pool. */
#define main run_existing_cache_test
#include "test_wine_file_cache.c"
#undef main

int main(void)
{
    const size_t gib = (size_t)1 << 30, bytes = 16 * gib;
    const off_t off = (off_t)21 * gib + PAGE;
    const size_t total = bytes + 2 * FILE_BLOCK + PAGE;
    const unsigned indices[] = {0, 4095, 4096, 16384, 32768, 65535};
    const unsigned touched = sizeof(indices) / sizeof(indices[0]);
    char path[64];
    int fd = memfd_create("pc5-sparse-file", 0);
    assert(fd >= 0 && !ftruncate(fd, off + (off_t)bytes - 13));
    assert(snprintf(path, sizeof(path), "/proc/self/fd/%d", fd) > 0);
    for (unsigned i = 0; i < touched; i++) {
        unsigned char mark = 0xa0 + i;
        assert(pwrite(fd, &mark, 1, off + (off_t)indices[i] * FILE_BLOCK) == 1);
    }
    assert(pwrite(fd, "z", 1, off + (off_t)bytes - 14) == 1);
    phys = memfd_create("pc5-pool", 0);
    assert(phys >= 0 && !ftruncate(phys, POOL * PAGE));
    available = 2u << 30;
    void *raw = mmap(NULL, total, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    assert(raw != MAP_FAILED);
    unsigned char *base = (void *)(((uintptr_t)raw + PAGE - 1) & ~(uintptr_t)(PAGE - 1));

    /* Reject oversized allocation, signed pread overflow, host-page rounding
     * overflow and requests extending beyond the last padded page. */
    assert(!__wine_ps5_file_begin(base, bytes + 1, 0, fd, path));
    assert(!__wine_ps5_file_begin(base, SIZE_MAX, 0, fd, path));
    assert(!__wine_ps5_file_begin(base, bytes, -1, fd, path));
    assert(!__wine_ps5_file_begin(base, bytes, INT64_MAX - (off_t)bytes + 2, fd, path));
    assert(!__wine_ps5_file_begin((void *)(UINTPTR_MAX - bytes + 1), bytes - 1, 0, fd, path));
    assert(!__wine_ps5_file_begin(base, bytes, off + PAGE, fd, path));
    assert(!file_views && !count && !cache_bytes && !io.calls);

    struct file_cache_view *v = __wine_ps5_file_begin(base, 3 * gib, off, fd, path);
    assert(v && v->path - (char *)v->slots == 48 * 1024);
    assert(io.calls == 1 && count == FILE_BLOCK / PAGE && cache_bytes == FILE_BLOCK);
    __wine_ps5_file_end(v);
    assert(!count && !cache_bytes);

    v = __wine_ps5_file_begin(base, bytes, off, fd, path);
    assert(v && v->path - (char *)v->slots == 256 * 1024);
    assert(v->length == off + (off_t)bytes - 13 && v->payload == bytes - 13);
    assert(io.calls == 2 && count == FILE_BLOCK / PAGE);
    for (unsigned i = 0; i < touched; i++) {
        unsigned char *at = base + (size_t)indices[i] * FILE_BLOCK;
        assert(!__wine_ps5_file_fault(v, at) && *at == 0xa0 + i);
        uint16_t id = file_slot_id(v, indices[i]);
        assert(id && file_slots[id - 1].index == indices[i]);
    }
    assert(io.calls == touched + 1 && cache_bytes == touched * FILE_BLOCK);
    assert(base[bytes - 14] == 'z');
    for (size_t i = bytes - 13; i < bytes; ++i) assert(base[i] == 0);
    assert(__wine_ps5_file_fault(v, base + bytes) == -1);

    /* The final block has the largest representable resident index. */
    uint16_t zero = file_slot_id(v, 0);
    assert(!file_drop(&file_slots[file_slot_id(v, 65535) - 1], 1, 0, NULL));
    assert(file_slot_id(v, 0) == zero && !file_slot_id(v, 65535));
    assert(cache_bytes == (touched - 1) * FILE_BLOCK && base[0] == 0xa0);
    assert(!__wine_ps5_file_fault(v, base + bytes - 1) && base[bytes - FILE_BLOCK] == 0xa5);
    assert(base[bytes - 14] == 'z' && !base[bytes - 1]);
    assert(io.calls == touched + 2 && cache_bytes == touched * FILE_BLOCK);
    struct file_cache_view *other = __wine_ps5_file_begin(base + bytes, 2 * FILE_BLOCK, off, fd, path);
    assert(other && file_views == 2);
    __wine_ps5_file_end(v);
    check_clock();
    assert(file_views == 1 && file_used == 1 && base[bytes] == 0xa0);
    assert(cache_bytes == (size_t)count * PAGE);
    __wine_ps5_file_end(other);
    assert(!count && !cache_bytes && !file_used && !file_views);

    /* Reopening a changed backing must fail even for an offset past 4 GiB. */
    v = __wine_ps5_file_begin(base, bytes, off, fd, path);
    assert(v && !ftruncate(fd, off + (off_t)bytes - PAGE));
    assert(__wine_ps5_file_fault(v, base + bytes - 1) < 0 && !file_slot_id(v, 65535));
    __wine_ps5_file_end(v);
    check_clock();
    assert(!count && !cache_bytes && !file_used && !file_views);
    assert(!munmap(raw, total) && !close(phys) && !close(fd));
    puts("large read-only views: 3 GiB and 16 GiB, 256 KiB initial backing, 64-bit refault and unmap OK");
    return 0;
}
