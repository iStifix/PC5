/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PC5_FSR4_PRESET_H
#define PC5_FSR4_PRESET_H

#include "pc5_fsr4.h"

/* Select from the active render rectangle, excluding any padding in the
 * allocated images. Explicit models, including DRS, persist across resizes. */
static inline unsigned pc5_fsr4_select_model(unsigned requested, uint32_t w, uint32_t h,
                                             uint32_t rw, uint32_t rh)
{
    if (requested != PC5_FSR4_AUTO) return requested;
    if (!w || !h || !rw || !rh) return PC5_FSR4_NATIVE;

    const uint64_t x = UINT64_C(100) * w;
    if (x >= UINT64_C(299) * rw) return PC5_FSR4_ULTRA_PERFORMANCE;
    if (x >= UINT64_C(199) * rw) return PC5_FSR4_PERFORMANCE;
    if (x >= UINT64_C(169) * rw) return PC5_FSR4_BALANCED;
    if (x >= UINT64_C(150) * rw) return PC5_FSR4_QUALITY;

    /* FFX v07 uses 1.49 at creation and 1.50 at dispatch. A rounded-up
     * Quality width can fall between these thresholds. Extend the dispatch
     * rule only when the vertical scale corroborates the same preset. */
    const uint64_t y = UINT64_C(100) * h;
    if (x >= UINT64_C(149) * rw && y >= UINT64_C(149) * rh && y <= UINT64_C(150) * rh)
        return PC5_FSR4_QUALITY;
    return PC5_FSR4_NATIVE;
}

#endif
