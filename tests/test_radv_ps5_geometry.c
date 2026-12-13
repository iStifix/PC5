/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <strings.h>
#include "amdgfxregs.h"

#define MIN2(a,b) ((a) < (b) ? (a) : (b))
#define BITFIELD_MASK(n) ((1u << (n)) - 1)
#define BITFIELD_RANGE(i,n) (BITFIELD_MASK(n) << (i))
enum { GFX9, GFX10, GFX10_3, GFX11, GFX12, CHIP_NAVI14 };
struct radeon_info {
    unsigned gfx_level, family, min_good_cu_per_sa, max_good_cu_per_sa, spi_cu_en;
    bool has_gfx10_geometry_scheduler;
};
#include "geometry.inc"

int main(void)
{
    struct radeon_info gpu = {.gfx_level = GFX10_3, .min_good_cu_per_sa = 8, .max_good_cu_per_sa = 10,
                              .has_gfx10_geometry_scheduler = true, .spi_cu_en = UINT32_MAX};
    unsigned late, mask;
    for (unsigned cu = 4; cu <= 16; cu += 2) {
        gpu.min_good_cu_per_sa = cu;
        ac_compute_late_alloc(&gpu, true, true, false, &late, &mask);
        uint32_t gs = ac_apply_cu_en(S_00B21C_CU_EN(mask) | S_00B21C_WAVE_LIMIT(0x3f), C_00B21C_CU_EN, 0, &gpu);
        uint32_t gs4 = ac_apply_cu_en(S_00B204_SPI_SHADER_LATE_ALLOC_GS_GFX10(late), C_00B204_CU_EN_GFX10, 16, &gpu);
        uint32_t ps = ac_apply_cu_en(S_00B01C_CU_EN(ac_gfx103_get_cu_mask_ps(&gpu)), C_00B01C_CU_EN, 0, &gpu);
        assert(G_00B21C_CU_EN(gs) == 0xfff3 && G_00B21C_WAVE_LIMIT(gs) == 0x3f);
        assert(G_00B204_SPI_SHADER_LATE_ALLOC_GS_GFX10(gs4) == MIN2(10 * cu, 64u));
        assert(G_00B01C_CU_EN(ps) == 0xffff && (ps & ~gs & 0xc) == 0xc);
        ac_compute_late_alloc(&gpu, true, true, true, &late, &mask);
        assert(!late && mask == 0xffff);
    }
    gpu.min_good_cu_per_sa = 8;
    gpu.has_gfx10_geometry_scheduler = false;
    ac_compute_late_alloc(&gpu, true, true, false, &late, &mask);
    assert(late == 80 && mask == 0xfffd && ac_gfx103_get_cu_mask_ps(&gpu) == 0xff);
    gpu.gfx_level = GFX10;
    ac_compute_late_alloc(&gpu, true, true, false, &late, &mask);
    assert(late == 64 && mask == 0xfff3);
    gpu.min_good_cu_per_sa = 2;
    ac_compute_late_alloc(&gpu, true, true, false, &late, &mask);
    assert(!late && mask == 0xffff);
    puts("RADV PS5 geometry and pixel scheduling register checks passed");
}
