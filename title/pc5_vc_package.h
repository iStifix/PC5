/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PC5_VC_PACKAGE_H
#define PC5_VC_PACKAGE_H
#include "pc5.h"

/* Minimum runtime DLLs and their exact sizes in the verified bundles. */
typedef struct Pc5VcDll {
    const char *name;
    uint32_t x86, x64;
} Pc5VcDll;
extern const Pc5VcDll pc5_vc_dlls[];

/* A cheap size check for discovery only. bits is 32 or 64. */
int pc5_vc_package_matches(int bits, uint64_t bytes);

/* Check the whole redistributable and unpack its CRT into a new, empty staging
 * directory. 0 on success, -1 for an unknown or damaged package, -2 for I/O
 * or memory failure. The caller owns the staging directory on all paths. */
int pc5_vc_extract(const char *package, int bits, const char *output_dir);

#endif
