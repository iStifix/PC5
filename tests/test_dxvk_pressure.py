#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run DXVK's OOM branch and both pool sweeps against a two-heap UMA fixture."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    dxvk = Path(sys.argv[1]) / "src/dxvk"
    source = (dxvk / "dxvk_memory.cpp").read_text()
    header = (dxvk / "dxvk_memory.h").read_text()
    assert "bool freeEmptyChunksInHeap(" in header
    for name in ("allocateMemory", "allocateDedicatedMemory"):
        start = source.index("DxvkMemoryAllocator::" + name + "(")
        body = source[start:source.index("\n  }", start)]
        assert body.index("lock(m_mutex)") < body.index("allocateDeviceMemory(")

    begin = source.index("    DxvkDeviceMemory result = { };", source.index("::allocateDeviceMemory("))
    allocation = source[begin:source.index("    // Technically redundant", begin)]
    begin = source.index("  bool DxvkMemoryAllocator::freeEmptyChunksInHeap(")
    sweep = source[begin:source.index("  int32_t DxvkMemoryAllocator::findEmptyChunkInPool(", begin)]

    with tempfile.TemporaryDirectory(prefix="pc5-dxvk-pressure-") as folder:
        exe = Path(folder) / "pressure"
        flags = shlex.split(os.getenv("CXXFLAGS", "-O2"))
        program = FIXTURE.replace("@ALLOCATE@", allocation).replace("@SWEEP@", sweep)
        subprocess.run([os.getenv("CXX", "c++"), "-std=c++17", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-x", "c++", "-", "-o", exe],
                       input=program, text=True, check=True)
        subprocess.run([exe], check=True, timeout=10)


FIXTURE = r"""
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <vector>
using std::chrono::high_resolution_clock;
using VkDeviceSize = uint64_t;
enum VkResult { VK_SUCCESS, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_DEVICE_LOST };
namespace bit {
std::vector<unsigned> BitMask(unsigned mask) {
  std::vector<unsigned> indices;
  for (; mask; mask &= mask - 1) indices.push_back(__builtin_ctz(mask));
  return indices;
}
}
struct DxvkDeviceMemory { unsigned memory; VkDeviceSize size; };
struct DxvkMemoryChunk { DxvkDeviceMemory memory; high_resolution_clock::time_point unusedTime; };
struct Pages {
  unsigned used = 0, removed = 0;
  unsigned pagesUsed(unsigned i) { assert(!i); return used; }
  void removeChunk(unsigned i) { assert(!i && !used && !removed); ++removed; }
};
struct DxvkMemoryPool {
  Pages pageAllocator;
  std::vector<DxvkMemoryChunk> chunks;
  VkDeviceSize maxChunkSize = 64, nextChunkSize = 64;
};
struct DxvkMemoryHeap { unsigned index, memoryTypes; VkDeviceSize memoryBudget; };
struct DxvkMemoryType {
  DxvkMemoryHeap* heap = nullptr;
  DxvkMemoryPool devicePool, mappedPool;
};
struct DxvkMemoryAllocator {
  unsigned m_memHeapCount = 2, released = 0, calls = 0;
  unsigned updated[2] = {};
  struct Stats { VkDeviceSize memoryAllocated; } stats[2] = {{128}, {128}};
  Stats getMemoryStats(unsigned i) const { return stats[i]; }
  DxvkMemoryHeap m_memHeaps[2] = {{0, 1, 512}, {1, 2, 512}};
  DxvkMemoryType m_memTypes[2];
  VkResult status = VK_ERROR_OUT_OF_DEVICE_MEMORY, retry = VK_SUCCESS;
  DxvkMemoryAllocator() {
    for (unsigned i = 0; i < 2; ++i) {
      auto& type = m_memTypes[i];
      type.heap = &m_memHeaps[i];
      type.devicePool.chunks.push_back({{1u << (2*i), 64}, {}});
      type.mappedPool.chunks.push_back({{2u << (2*i), 64}, {}});
      type.devicePool.pageAllocator.used = 1;
      type.mappedPool.pageAllocator.used = 1;
    }
  }
  int device() { return 0; }
  VkResult vkAllocateMemory(int, int* info, void*, unsigned* memory) {
    assert(*info == 42 && calls < 2);
    VkResult result = calls++ ? retry : status;
    if (result == VK_SUCCESS) *memory = 99;
    return result;
  }
  void updateMemoryHeapStats(unsigned i) { updated[i]++; }
  void freeDeviceMemory(DxvkMemoryType& type, DxvkDeviceMemory memory) {
    assert(!(released & memory.memory) && memory.size == 64);
    released |= memory.memory;
    stats[type.heap->index].memoryAllocated -= memory.size;
  }
  bool freeEmptyChunksInHeap(const DxvkMemoryHeap&, VkDeviceSize, high_resolution_clock::time_point);
  bool freeEmptyChunksInPool(DxvkMemoryType&, DxvkMemoryPool&, VkDeviceSize, high_resolution_clock::time_point);
  DxvkDeviceMemory allocate() {
    int memoryInfo = 42;
    const VkDeviceSize size = 64;
    auto vk = this;
@ALLOCATE@
    return result;
  }
};
@SWEEP@
int main() {
  DxvkMemoryAllocator a;
  assert(!a.allocate().memory && a.calls == 1 && !a.released);
  a.calls = 0;
  a.m_memTypes[1].mappedPool.pageAllocator.used = 0;
  a.status = VK_ERROR_DEVICE_LOST;
  assert(!a.allocate().memory && a.calls == 1 && !a.released);
  a.calls = 0;
  a.status = VK_SUCCESS;
  assert(a.allocate().memory == 99 && a.calls == 1 && !a.released);
  a.calls = 0;
  a.status = VK_ERROR_OUT_OF_DEVICE_MEMORY;
  assert(a.allocate().memory == 99 && a.calls == 2 && a.released == 8);
  assert(!a.updated[0] && a.updated[1] == 1 && a.stats[1].memoryAllocated == 64);
  a.calls = 0;
  a.status = VK_ERROR_OUT_OF_HOST_MEMORY;
  a.retry = VK_ERROR_OUT_OF_DEVICE_MEMORY;
  a.m_memTypes[0].devicePool.pageAllocator.used = 0;
  a.m_memTypes[0].mappedPool.pageAllocator.used = 0;
  a.m_memTypes[1].devicePool.pageAllocator.used = 0;
  assert(!a.allocate().memory && a.calls == 2 && a.released == 15);
  assert(a.updated[0] == 1 && a.updated[1] == 2);
  assert(!a.stats[0].memoryAllocated && !a.stats[1].memoryAllocated);
  a.calls = 0;
  assert(!a.allocate().memory && a.calls == 1);
  puts("DXVK UMA: both heaps, live pages, accounting, bounded retries and loss passed");
}
"""


if __name__ == "__main__":
    main()
