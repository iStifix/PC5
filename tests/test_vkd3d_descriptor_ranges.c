/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static unsigned int generic, rtv;
#ifdef __SSE2__
#include <emmintrin.h>
static size_t streaming, cached;

static inline void store_nt(__m128i *dst, __m128i value)
{
    streaming += 16;
    _mm_stream_si128(dst, value);
}

static inline void store_cached(__m128i *dst, __m128i value)
{
    cached += 16;
    _mm_store_si128(dst, value);
}

#define _mm_stream_si128 store_nt
#define _mm_store_si128 store_cached
#endif
#include "copy_utils.h"

typedef unsigned int UINT;
typedef uintptr_t vkd3d_cpu_descriptor_va_t;
typedef struct { uintptr_t ptr; } D3D12_CPU_DESCRIPTOR_HANDLE;
typedef struct d3d12_device { UINT stride; } d3d12_device_iface;
typedef enum {
    D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
    D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER,
    D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
    D3D12_DESCRIPTOR_HEAP_TYPE_DSV
} D3D12_DESCRIPTOR_HEAP_TYPE;

#define STDMETHODCALLTYPE
#define TRACE(...) ((void)0)
#define ERR(...) assert(0)
#define min(a, b) ((a) < (b) ? (a) : (b))
#define impl_from_ID3D12Device(x) (x)
#define unsafe_impl_from_ID3D12Device(x) (x)
#define VKD3D_EXPECT_TRUE(x) (x)
#define d3d12_device_get_descriptor_handle_increment_size(device, type) ((device)->stride)
#define d3d12_rtv_desc_from_cpu_handle(handle) ((void *)(handle).ptr)

static void d3d12_desc_copy(uintptr_t dst, uintptr_t src, UINT count,
        D3D12_DESCRIPTOR_HEAP_TYPE type, d3d12_device_iface *device)
{
    uintptr_t tag = type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    ++generic;
    if (count)
        memcpy((void *)(dst & ~tag), (const void *)(src & ~tag), device->stride * count);
}

static void d3d12_rtv_desc_copy(void *dst, const void *src, UINT count)
{
    ++rtv;
    if (count)
        memcpy(dst, src, 32 * count);
}

#include "ranges.inc"

enum { N = 1024, CAPACITY = N * 2 + 8 };
static _Alignas(64) unsigned char source[2][CAPACITY * 64];
static _Alignas(64) unsigned char actual[2][CAPACITY * 64];
static _Alignas(64) unsigned char expected[2][CAPACITY * 64];
static D3D12_CPU_DESCRIPTOR_HANDLE from[N], to[N], reference[N];
static UINT src_sizes[N], dst_sizes[N];

static void compare_simple(D3D12_DESCRIPTOR_HEAP_TYPE type, UINT n, bool cpu)
{
    bool resource = type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    d3d12_device_iface device = { resource ? 64 : 16 };
    /* Legal packed addresses need not start at a cache line boundary. */
    size_t off = resource ? 32 : 16;
    uintptr_t tag = resource && cpu;
    D3D12_CPU_DESCRIPTOR_HANDLE src = { (uintptr_t)&source[0][off] | resource };
    D3D12_CPU_DESCRIPTOR_HANDLE dst = { (uintptr_t)&actual[0][off] | tag };
    D3D12_CPU_DESCRIPTOR_HANDLE ref = { (uintptr_t)&expected[0][off] | tag };

    memset(actual, 0xa5, sizeof(actual));
    memset(expected, 0xa5, sizeof(expected));
    d3d12_device_CopyDescriptorsSimple_embedded_64_16_packed(&device, n, ref, src, type);
    d3d12_device_CopyDescriptors_embedded_64_16_packed(&device, 1, &dst, &n, 1, &src, &n, type);
    vkd3d_memcpy_non_temporal_barrier();
    assert(memcmp(actual, expected, sizeof(actual)) == 0);
    d3d12_device_CopyDescriptors_embedded_64_16_packed(&device, 0, NULL, NULL, 1, &src, &n, type);
    d3d12_device_CopyDescriptors_embedded_64_16_packed(&device, 1, &dst, &n, 0, NULL, NULL, type);
}

static void compare(D3D12_DESCRIPTOR_HEAP_TYPE type, UINT dn, const UINT *ds,
        UINT sn, const UINT *ss)
{
    bool resource = type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    bool image = type == D3D12_DESCRIPTOR_HEAP_TYPE_RTV || type == D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    d3d12_device_iface device = { resource ? 64 : image ? 32 : 16 };
    UINT i, offset = 1, old_calls, old_rtv;
    size_t nt_bytes = 0, cached_bytes = 0;

    memset(actual, 0xa5, sizeof(actual));
    memset(expected, 0xa5, sizeof(expected));
    for (i = 0; i < dn; ++i)
    {
        UINT bank = i & 1, n = ds ? ds[i] : 1;
        uintptr_t tag = resource && bank;
        assert(offset + n < CAPACITY);
        to[i].ptr = n ? (uintptr_t)&actual[bank][offset * device.stride] | tag : 0;
        reference[i].ptr = n ? (uintptr_t)&expected[bank][offset * device.stride] | tag : 0;
        if (resource && !tag)
            nt_bytes += n * device.stride;
        else
            cached_bytes += n * device.stride;
        offset += n + 1;
    }
    for (i = 0; i < sn; ++i)
    {
        UINT n = ss ? ss[i] : 1;
        /* Deliberately repeated, unordered addresses across both heaps. */
        offset = (i * 191u + 165u) % (N - 3);
        assert(offset + n < CAPACITY);
        from[i].ptr = n ? (uintptr_t)&source[i & 1][offset * device.stride] | resource : 0;
    }

    generic = rtv = 0;
    d3d12_device_CopyDescriptors(&device, dn, reference, ds, sn, from, ss, type);
    old_calls = generic;
    old_rtv = rtv;
    generic = rtv = 0;
#ifdef __SSE2__
    streaming = cached = 0;
#endif
    d3d12_device_CopyDescriptors_embedded_64_16_packed(&device, dn, to, ds, sn, from, ss, type);
    vkd3d_memcpy_non_temporal_barrier();
    assert(memcmp(actual, expected, sizeof(actual)) == 0);
    assert(!generic && rtv == old_rtv);
#ifdef __SSE2__
    assert(streaming == (image ? 0 : nt_bytes));
    assert(cached == (image ? 0 : cached_bytes));
#else
    (void)nt_bytes;
    (void)cached_bytes;
#endif
    if (sn == N && !ss && dn == 1 && !image)
    {
        assert(old_calls == N);
        printf("packed %u B, %u sources, d3d12_desc_copy calls %u -> %u\n",
                device.stride, sn, old_calls, generic);
    }
}

static UINT partition(UINT *sizes, UINT length, unsigned int seed)
{
    UINT i = 0;
    sizes[i++] = 0;
    while (length)
    {
        UINT n;
        seed = seed * 1664525u + 1013904223u;
        n = min(length, 1 + ((seed >> 19) % 31));
        sizes[i++] = n;
        if (!(seed & 3))
            sizes[i++] = 0;
        length -= n;
    }
    sizes[i++] = 0;
    return i;
}

int main(void)
{
    UINT type, i, n;
    for (i = 0; i < sizeof(source[0]); ++i)
    {
        source[0][i] = (unsigned char)((i * 73u + (i >> 7)) ^ (i >> 13));
        source[1][i] = (unsigned char)~source[0][i];
    }
    for (type = 0; type <= D3D12_DESCRIPTOR_HEAP_TYPE_DSV; ++type)
    {
        if (type <= D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER)
        {
            for (n = 0; n <= 16; ++n)
            {
                compare_simple(type, n, false);
                compare_simple(type, n, true);
            }
        }
        n = N;
        compare(type, 0, NULL, 0, NULL);
        compare(type, 1, &n, N, NULL);
        compare(type, N, NULL, 1, &n);
        compare(type, N, NULL, N, NULL);
        for (i = 1; i <= 256; ++i)
        {
            UINT sn = partition(src_sizes, i, i * 7919u);
            UINT dn = partition(dst_sizes, i, i * 101u);
            compare(type, dn, dst_sizes, sn, src_sizes);
            compare(type, dn, dst_sizes, i, NULL);
            compare(type, i, NULL, sn, src_sizes);
        }
    }
    return 0;
}
