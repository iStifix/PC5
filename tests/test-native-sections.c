/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Compile actual Wine section helpers for a Linux file descriptor loan.
 * Keep a separate import shim to count transfers and inject edge cases. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

typedef unsigned int NTSTATUS, DWORD;
typedef int BOOL;
typedef struct { uint16_t e_magic; uint8_t rest[58]; int32_t e_lfanew; } IMAGE_DOS_HEADER;
_Static_assert(sizeof(IMAGE_DOS_HEADER) == 64, "DOS header");
enum { FALSE, TRUE, IMAGE_DOS_SIGNATURE = 0x5a4d, IMAGE_NT_SIGNATURE = 0x4550 };
enum { STATUS_SUCCESS, STATUS_INVALID_IMAGE_FORMAT, STATUS_IN_PAGE_ERROR, STATUS_NO_MEMORY };
enum { READ_OK, READ_RETRY, READ_ERR, READ_SHORT };
enum { host_page_mask = 16383 };
static int mode;
static unsigned calls;
static ssize_t section_read(int fd, void *ptr, size_t bytes, off_t pos)
{
    ++calls;
    if (mode == READ_RETRY && calls == 1) { errno = EINTR; return -1; }
    if (mode == READ_ERR) { errno = EIO; return -1; }
    if (mode == READ_SHORT || mode == READ_RETRY) bytes = bytes > 83 ? 83 : bytes;
    return pread(fd, ptr, bytes, pos);
}
#define __PROSPERO__ 1
#define __real_pread section_read
#define WARN(...) ((void)0)
#define ERR(...) ((void)0)
#include "sections.inc"
#undef __real_pread

static int testfd(void)
{
    char path[] = "/tmp/pc5-section-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0 && !unlink(path));
    return fd;
}

static void test_image(int fd, size_t length)
{
    unsigned char *data = malloc(length);
    assert(data);
    BOOL removable = TRUE;
    calls = 0;
    mode = READ_RETRY;
    assert(map_pe_header(data, length, 0, fd, &removable) == STATUS_SUCCESS);
    assert(calls == 1 + (length + 82) / 83);
    int image = ps5_image_source_fd(fd, data, length);
    assert(image == fd);
    calls = 0;
    mode = READ_OK;
    for (unsigned i = 0; i < 64; ++i) assert(!ps5_section_is_dmem(fd, image));
    assert(!calls);
    assert(!ps5_section_is_dmem(fd, -1) && calls == 1);
    assert(!lseek(fd, 0, SEEK_CUR));
    int other = testfd();
    uint64_t magic = UINT64_C(0x505335444D454D31);
    assert(pwrite(other, &magic, sizeof(magic), 0) == sizeof(magic));
    assert(ps5_section_is_dmem(other, image) && calls == 2);
    assert(ps5_section_is_dmem(other, -1) && calls == 3);
    assert(!ftruncate(other, 7) && !ps5_section_is_dmem(other, image) && calls == 4);
    assert(!close(other));
    IMAGE_DOS_HEADER *h = (void *)data;
    assert(ps5_image_source_fd(-1, data, length) == -1);
    assert(ps5_image_source_fd(fd, data, 63) == -1);
    assert(ps5_image_source_fd(fd, data, (size_t)h->e_lfanew + 3) == -1);
    h->e_magic ^= 1;
    assert(ps5_image_source_fd(fd, data, length) == -1);
    h->e_magic ^= 1;
    data[h->e_lfanew] ^= 1;
    assert(ps5_image_source_fd(fd, data, length) == -1);
    h->e_lfanew = -1;
    assert(ps5_image_source_fd(fd, data, length) == -1);
    h->e_lfanew = INT32_MAX;
    assert(ps5_image_source_fd(fd, data, length) == -1);
    free(data);
}

int main(int argc, char **argv)
{
    int fd = testfd();
    enum { N = 2 * (host_page_mask + 1) };
    unsigned char source[N] __attribute__((aligned(8)));
    for (size_t i = 0; i < N; ++i) source[i] = (unsigned char)(i ^ (i >> 9));
    IMAGE_DOS_HEADER header = {.e_magic = IMAGE_DOS_SIGNATURE, .e_lfanew = 131};
    DWORD signature = IMAGE_NT_SIGNATURE;
    memcpy(source, &header, sizeof(header));
    memcpy(source + header.e_lfanew, &signature, sizeof(signature));
    assert(pwrite(fd, source, N, 0) == N);
    test_image(fd, N);
    BOOL removable = FALSE;
    void *dst = mmap(NULL, N, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(dst != MAP_FAILED);
    mode = READ_SHORT;
    calls = 0;
    assert(map_pe_header(dst, N, N / 2, fd, &removable) == STATUS_SUCCESS);
    assert(calls == (N / 2 + 82) / 83 && !memcmp(dst, source, N));
    assert(!munmap(dst, N));
    removable = TRUE;
    mode = READ_ERR;
    assert(map_pe_header(source, N, 0, fd, &removable) == STATUS_IN_PAGE_ERROR);
    mode = READ_OK;
    assert(!ftruncate(fd, N - 1));
    assert(map_pe_header(source, N, 0, fd, &removable) == STATUS_INVALID_IMAGE_FORMAT);
    assert(!close(fd));
    for (int i = 1; i < argc; ++i) {
        int pe = open(argv[i], O_RDONLY);
        assert(pe >= 0);
        test_image(pe, 4096);
        assert(!close(pe));
    }
    printf("Section reads: 64 redundant probes skipped per image, separate FD, short reads, EOF, errors, %d PE files passed\n", argc - 1);
    return 0;
}
