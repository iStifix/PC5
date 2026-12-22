/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Use an actual reserved mapping to check the linked helper on a host.
 * A partial result deliberately maps the last entries, not the prefix. */
#define _GNU_SOURCE
#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define RADV_PS5_PROTECTION 0x33
#define RADV_PS5_DIRECT_TYPE 12
#define RADV_PS5_PAGE_BYTES 16384u
#define PS5_KERNEL_DIRECT_ALIGNMENT 65536u
#define PS5_KERNEL_PROT_CPU_EXEC 4
#define PC5_TEST_BATCH_PROBE 1
enum { UNIT = 65536, COUNT = 16, SPAN = UNIT * COUNT };
enum fault { OK, RESERVE, MISPLACED, PARTIAL, DENIED, WRONG, STALL, BAD_RIGHTS,
             UNMAP, ALLOC, SCALAR, CORRUPT, BAD_COUNT, EXEC, FAILURE };
static enum fault fault;
static int fd;
static unsigned owners, calls, scalar, releases, reserved, nomap, queries;
static uint64_t ticks;
static void *area;
static size_t span;
static unsigned char *hint;
static uint64_t radv_ps5_now_ns(void) { return ++ticks; }
static int64_t sceKernelGetDirectMemorySize(void) { return SPAN; }
static int sceKernelReserveVirtualRange(void **p, size_t length, int flags, size_t alignment)
{
   assert(!flags && !reserved && length && length <= SPAN);
   assert(alignment == UNIT || alignment == RADV_PS5_PAGE_BYTES);
   if (fault == RESERVE) return -1;
   if (*p && fault != MISPLACED) {
      assert(*p == hint);
      area = hint;
   } else {
      void *wide = mmap(NULL, length + UNIT, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
      assert(wide != MAP_FAILED);
      uintptr_t d = (-(uintptr_t)wide) & (UNIT - 1);
      if (d) assert(!munmap(wide, d));
      assert(!munmap((char *)wide + d + length, UNIT - d));
      area = (char *)wide + d;
   }
   *p = area;
   span = length;
   reserved = 1;
   return 0;
}
static int sceKernelAllocateDirectMemory(int64_t lo, int64_t hi, size_t bytes,
                                         size_t align, int type, int64_t *pa)
{
   assert(!lo && hi == SPAN && bytes <= UNIT && !(bytes % RADV_PS5_PAGE_BYTES));
   assert(align == UNIT || align == RADV_PS5_PAGE_BYTES);
   assert(type == RADV_PS5_DIRECT_TYPE);
   if (fault == ALLOC && __builtin_popcount(owners) == 5) return -1;
   unsigned i = __builtin_ctz(~owners);
   assert(i < COUNT);
   owners |= 1u << i;
   *pa = (int64_t)i * UNIT;
   return 0;
}
static int sceKernelReleaseDirectMemory(int64_t pa, size_t n)
{
   assert(pa >= 0 && pa < SPAN && !(pa % UNIT) && n <= UNIT);
   assert(!reserved && (owners & (1u << (pa / UNIT))));
   owners ^= 1u << (pa / UNIT);
   ++releases;
   return 0;
}
static int sceKernelMunmap(void *addr, size_t bytes)
{
   if (reserved) {
      assert(addr == area && bytes == span);
      if (fault == UNMAP) return -1;
      if (addr != hint) assert(!munmap(addr, bytes));
      reserved = 0;
   } else {
      assert(addr >= (void *)hint && addr < (void *)(hint + SPAN));
      ++nomap;
   }
   return 0;
}
static int sceKernelMapDirectMemory(void **at, size_t size, int prot, int flags, int64_t pa, size_t align)
{
   assert(!reserved && !flags && align == UNIT && prot == RADV_PS5_PROTECTION);
   assert(*at == hint + scalar * size && pa == (int64_t)scalar * UNIT);
   ++scalar;
   return fault == SCALAR && scalar == 5 ? -1 : 0;
}
static int32_t sceKernelQueryMemoryProtection(void *at, void **lo, void **hi, uint32_t *p)
{
   assert(reserved && (uintptr_t)at - (uintptr_t)area < span);
   ++queries;
   *lo = at;
   *hi = fault == STALL ? at : (char *)at + RADV_PS5_PAGE_BYTES;
   *p = fault == EXEC ? 0x37 : fault == BAD_RIGHTS ? 3 : RADV_PS5_PROTECTION;
   return 0;
}
struct radv_ps5_block { int64_t physical; uint64_t end; };
#include "radv_ps5_batch.h"

int sceKernelBatchMap(void *arg, int n, int *processed)
{
   struct radv_ps5_map_item *items = arg;
   assert(n >= 2 && n <= COUNT && reserved && items[0].length * n == span);
   ++calls;
   *processed = 0;
   if (fault == DENIED) return -12;
   if (fault == WRONG) { items[n - 1].address = NULL; return -1; }
   for (int j = n - 1; j >= 0; --j) {
      struct radv_ps5_map_item e = items[j];
      assert(e.address == (char *)area + j * e.length && !e.operation && !e.reserved);
      assert(e.protection == RADV_PS5_PROTECTION && e.type == RADV_PS5_DIRECT_TYPE);
      assert((owners >> (e.physical / UNIT)) & 1u);
      assert(mmap(e.address, e.length, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED,
                  fd, e.physical) == e.address);
      ++*processed;
      if ((fault == PARTIAL || fault == SCALAR || fault == UNMAP) && *processed == 2) return -1;
   }
   if (fault == CORRUPT) ((unsigned char *)area)[span - 1] ^= 1;
   if (fault == BAD_COUNT) --*processed;
   return fault == FAILURE ? -1 : 0;
}

static void setup(enum fault kind)
{
   fault = kind;
   radv_ps5_batch_units = owners = calls = scalar = releases = reserved = nomap = queries = 0;
   area = NULL;
}
static void test_probe(enum fault kind)
{
   setup(kind);
   radv_ps5_batch_probe();
   assert(radv_ps5_batch_units == (kind == OK ? 7u : 0u));
   if (kind == OK) assert(calls == 6 && releases == 48 && queries == 2 * COUNT * 7);
   if (kind == WRONG || kind == UNMAP) {
      assert(!releases && __builtin_popcount(owners) == COUNT);
      if (reserved) assert(!munmap(area, span));
   } else assert(!owners && !reserved);
}
static void test_group(enum fault kind)
{
   setup(kind);
   radv_ps5_batch_units = 7;
   int32_t rc = 0;
   struct radv_ps5_batch_stats stats = {0};
   struct radv_ps5_block desc[COUNT] = {0};
   owners = 1; /* first physical claim came from the caller */
   unsigned n = radv_ps5_batch_tail(hint, SPAN, UNIT, UNIT, 0, COUNT, desc, 0, &stats, &rc);
   if (kind == WRONG || kind == UNMAP) {
      assert(!n && rc && !scalar && !releases && stats.held == COUNT);
      assert(!(radv_ps5_batch_units & 4));
   } else if (kind == SCALAR) {
      assert(!n && rc && !owners && !reserved && releases == COUNT && nomap == 4);
   } else {
      assert(n == (kind == ALLOC ? 5u : COUNT) && !rc && !releases);
      for (unsigned j = 0; j < n; ++j) {
         assert(desc[j].physical == (int64_t)(j * UNIT) && desc[j].end == (j + 1u) * UNIT);
      }
      if (kind == OK || kind == ALLOC) {
         assert(stats.mapped == n && !scalar && reserved);
         assert(!sceKernelMunmap(hint, span));
      } else assert(stats.fallback == 1 && scalar == n && !reserved);
      for (unsigned j = 0; j < n; ++j) assert(!sceKernelReleaseDirectMemory(desc[j].physical, UNIT));
   }
}
int main(void)
{
   fd = memfd_create("test-radv-map", 0);
   assert(fd >= 0 && !ftruncate(fd, SPAN));
   for (enum fault f = OK; f <= FAILURE; ++f)
      if (f != MISPLACED && f != SCALAR) test_probe(f);
   void *address = NULL;
   setup(OK);
   assert(!sceKernelReserveVirtualRange(&address, SPAN, 0, UNIT));
   hint = address;
   for (enum fault f = OK; f <= FAILURE; ++f)
      if (f != STALL && f != BAD_RIGHTS && f != CORRUPT && f != EXEC) test_group(f);
   assert(!munmap(address, SPAN));
   assert(!close(fd));
   puts("RADV BatchMap: 16/32/64 KiB round trips, reversed order, fallback and quarantine passed");
}
