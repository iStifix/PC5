/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise the console encoder against PS5_Vulkan's independent models
 * of driver packets, including an incompatible native contract. */
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define PC5_AGC_PACKET_IMPL
#include "radv_ps5_packets.h"

static int inject;
extern uint32_t *__real_sceAgcDcbSetIndexBuffer(void *, void *);
uint32_t *__wrap_sceAgcDcbSetIndexBuffer(void *w, void *p)
{
   uint32_t *packet = __real_sceAgcDcbSetIndexBuffer(w, p);
   assert(packet);
   switch (inject) {
   case 1: return NULL;
   case 2: ++packet[1]; break;
   case 3: ++packet[0]; break;
   case 4: ++((pc5_agc_writer *)w)->up; break;
   case 5: ((pc5_agc_writer *)w)->down--; break;
   case 6: ++((pc5_agc_writer *)w)->reserved_dwords; break;
   case 7: return packet + 1;
   }
   return packet;
}
int main(void)
{
   for (inject = 0; inject < 8; ++inject) {
      memset(&pc5_agc_packets, 0xcc, sizeof(pc5_agc_packets));
      pc5_agc_build_packets();
      assert(!memcmp(&pc5_agc_packets, &pc5_expected_packets, sizeof(pc5_agc_packets)));
      assert(pc5_agc_packets.instance == 0xc0002f00);
      assert(pc5_agc_packets.index_count == 0xc0001300);
      assert(pc5_agc_packets.index_base == 0xc0012600);
      assert(pc5_agc_packets.index_type == 0xc0017a00);
      assert(pc5_agc_packets.type_reg == 0x20000243);
      for (unsigned n = 1; n <= 3; ++n)
         assert(pc5_agc_packets.sh[n] == PKT3(PKT3_SET_SH_REG, n, 0));
      for (unsigned p = 0; p < 2; ++p) {
         assert((pc5_agc_packets.automatic | p) == PKT3(PKT3_DRAW_INDEX_AUTO, 1, p));
         assert((pc5_agc_packets.draw | p) == PKT3(PKT3_DRAW_INDEX_2, 4, p));
      }
   }
   puts("PS5 AGC: seven native encoder contracts, mismatched headers, writer bounds and cursor failures passed");
}
