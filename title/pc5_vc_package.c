/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Read Microsoft's Visual C++ Minimum Runtime from its Burn bundle. No setup
 * program is run, and no path from a cabinet is used as a destination. */
#include "pc5_vc_package.h"
#include "pc5_cab.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

const Pc5VcDll pc5_vc_dlls[] = {
    { "concrt140",            314816, 374200 },
    { "msvcp140",             618944, 643512 },
    { "msvcp140_1",            33728,  35768 },
    { "msvcp140_2",           261056, 274872 },
    { "msvcp140_atomic_wait",  57272,  57792 },
    { "msvcp140_codecvt_ids",  30648,  31160 },
    { "vcamp140",             379320, 417728 },
    { "vccorlib140",          287160, 350648 },
    { "vcomp140",             186304, 212920 },
    { "vcruntime140",         123328, 178616 },
    { "vcruntime140_threads",  36280,  38840 },
    { "vcruntime140_1",            0,  50112 },
    { NULL,                        0,      0 }
};

/* Microsoft-signed VC_redist 14.51.36247.0. Each SHA-256 covers the entire
 * installer, including its signature. Bundle offsets, cabinet IDs and sizes
 * belong to that exact build. The x64 bundle also carries an ARM64 package. */
typedef struct VcPackage {
    int bits;
    uint32_t bytes, offset, minimum_bytes;
    const char *minimum, *suffix;
    uint8_t sha256[32];
} VcPackage;

static const VcPackage packages[] = {
    { 64, 18731856, 630000, 1065893, "a4", ".dll_amd64",
      { 0x84, 0x30, 0x68, 0x99, 0x1d, 0xaa, 0xa1, 0xf7, 0x3a, 0xd9, 0xf6, 0x23, 0x9b, 0xce, 0x4d, 0x0f,
        0x6a, 0x07, 0xa5, 0x1f, 0x18, 0xc3, 0x7e, 0xa2, 0xa8, 0x67, 0xe9, 0xbe, 0xca, 0x71, 0x29, 0x5c } },
    { 32, 6941536, 629352, 925229, "a2", ".dll_x86",
      { 0xf0, 0xba, 0xb3, 0x3a, 0x30, 0x2b, 0x3c, 0xdb, 0x2e, 0x11, 0x11, 0x37, 0x60, 0xd0, 0x16, 0xf5,
        0x4f, 0xd3, 0xd2, 0x63, 0x2c, 0x65, 0xba, 0x78, 0x34, 0xfa, 0xc4, 0xf0, 0xab, 0xd7, 0xf1, 0xa3 } },
};

static const VcPackage *package_for(int bits, uint64_t bytes)
{
    for (size_t i = 0; i < sizeof(packages) / sizeof(packages[0]); i++)
        if (bits == packages[i].bits && bytes == packages[i].bytes) return &packages[i];
    return NULL;
}

int pc5_vc_package_matches(int bits, uint64_t bytes)
{
    return package_for(bits, bytes) != NULL;
}

/* Use the same snapshot for verification and both extraction passes, even
 * when the game is on removable media. */
static int snapshot(int fd, const VcPackage *pkg, uint8_t *data)
{
    Pc5Sha256 sha;
    uint8_t digest[32];
    pc5_sha256_init(&sha);
    for (size_t at = 0; at < pkg->bytes;) {
        ssize_t n = read(fd, data + at, pkg->bytes - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n ? -2 : -1;
        pc5_sha256_update(&sha, data + at, (size_t)n);
        at += (size_t)n;
    }
    pc5_sha256_final(&sha, digest);
    return memcmp(digest, pkg->sha256, sizeof(digest)) ? -1 : 0;
}

typedef struct VcCab {
    const VcPackage *pkg;
    const uint8_t *input;
    size_t length;
    uint8_t *output;
    size_t used, size;
    const char *dir;    /* NULL when collecting the inner cabinet */
    unsigned int count, index, seen;
    int invalid;
} VcCab;

static int cab_read(void *context, uint64_t offset, void *out, size_t size)
{
    VcCab *cab = context;
    if (offset > cab->length || size > cab->length - offset) return -1;
    memcpy(out, cab->input + offset, size);
    return 0;
}

static int cab_begin(void *context, const char *name, uint32_t size)
{
    VcCab *cab = context;
    cab->used = 0;
    cab->size = size;
    if (!cab->dir) {
        if (strcmp(name, cab->pkg->minimum)) return 0;
        if (size == cab->pkg->minimum_bytes) return 1;
    } else if (size && size <= cab->pkg->bytes) {
        for (unsigned int i = 0; pc5_vc_dlls[i].name; i++) {
            const Pc5VcDll *dll = &pc5_vc_dlls[i];
            if (size != (cab->pkg->bits == 64 ? dll->x64 : dll->x86)) continue;
            size_t n = strlen(dll->name);
            if (strncmp(name, dll->name, n) || strcmp(name + n, cab->pkg->suffix)) continue;
            if (cab->seen & (1u << i)) break;
            cab->index = i;
            return 1;
        }
    }
    cab->invalid = 1;
    return -1;
}

static int cab_write(void *context, const void *data, size_t size)
{
    VcCab *cab = context;
    if (size > cab->size - cab->used) {
        cab->invalid = 1;
        return -1;
    }
    memcpy(cab->output + cab->used, data, size);
    cab->used += size;
    return 0;
}

static int cab_end(void *context)
{
    VcCab *cab = context;
    char path[PC5_PATH];
    if (cab->used != cab->size) {
        cab->invalid = 1;
        return -1;
    }
    if (!cab->dir) return 0;
    if (pc5_format(path, sizeof(path), "%s/%s.dll", cab->dir, pc5_vc_dlls[cab->index].name) ||
        pc5_write_file(path, cab->output, cab->size))
        return -1;
    cab->seen |= 1u << cab->index;
    return 0;
}

static int unpack(VcCab *cab)
{
    Pc5CabIn in = { cab, cab->length, cab_read };
    Pc5CabOut out = { cab, cab_begin, cab_write, cab_end };
    int n = pc5_cab_extract(&in, &out, NULL, 0);
    /* Only byte-for-byte known cabinets reach the decoder. */
    if (n < 0) return cab->invalid ? -1 : -2;
    return (unsigned int)n == cab->count ? 0 : -1;
}

int pc5_vc_extract(const char *package, int bits, const char *output_dir)
{
    struct stat st;
    const VcPackage *pkg;
    if (!package || !output_dir || !*output_dir) return -1;
    int fd = open(package, O_RDONLY);
    if (fd < 0) return errno == ENOENT ? -1 : -2;
    if (fstat(fd, &st)) {
        close(fd);
        return -2;
    }
    if (!S_ISREG(st.st_mode) || !(pkg = package_for(bits, (uint64_t)st.st_size))) {
        close(fd);
        return -1;
    }
    uint8_t *data = pc5_alloc(pkg->bytes);
    int status = data ? snapshot(fd, pkg, data) : -2;
    close(fd);
    if (!status) {
        uint8_t *minimum = pc5_alloc(pkg->minimum_bytes);
        VcCab bundle = { .pkg = pkg, .input = data + pkg->offset, .length = pkg->bytes - pkg->offset,
                         .output = minimum, .count = 1 };
        status = minimum ? unpack(&bundle) : -2;
        if (!status) {
            /* Reuse the consumed bundle's pages for each DLL in turn. */
            VcCab crt = { .pkg = pkg, .input = minimum, .length = pkg->minimum_bytes, .output = data,
                          .dir = output_dir };
            for (const Pc5VcDll *dll = pc5_vc_dlls; dll->name; dll++)
                if (bits == 64 ? dll->x64 : dll->x86) crt.count++;
            status = unpack(&crt);
        }
        pc5_free(minimum);
    }
    pc5_free(data);
    return status;
}
