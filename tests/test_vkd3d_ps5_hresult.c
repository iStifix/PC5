/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

typedef int32_t HRESULT;
typedef int VkResult, VkPipelineBindPoint;
typedef int D3D12_HEAP_PROPERTIES, D3D12_HEAP_FLAGS, D3D12_RESOURCE_STATES, D3D12_CLEAR_VALUE;
typedef int D3D12_FENCE_FLAGS, ID3D12ProtectedResourceSession, REFIID;
typedef uint64_t UINT64;
typedef struct { uint64_t Width; unsigned int Dimension, Height, DepthOrArraySize, Format, Flags; } D3D12_RESOURCE_DESC1;
typedef struct { uint64_t SizeInBytes; unsigned int Flags; } D3D12_HEAP_DESC;
typedef struct { unsigned int NumDescriptors, Flags, Type; } D3D12_DESCRIPTOR_HEAP_DESC;
typedef struct { uint64_t SizeInBytes; } D3D12_PIPELINE_STATE_STREAM_DESC;
struct vkd3d_vk_device_procs { int dummy; };
struct d3d12_device { struct vkd3d_vk_device_procs vk_procs; int queue_timeline_trace; };
typedef struct d3d12_device d3d12_device_iface;
struct d3d12_heap { int ID3D12Heap_iface; };
struct d3d12_resource { int ID3D12Resource_iface; };
struct d3d12_descriptor_heap { int ID3D12DescriptorHeap_iface; };
struct d3d12_pipeline_state { int ID3D12PipelineState_iface; };
struct d3d12_pipeline_state_desc { int dummy; };
struct d3d12_fence { int ID3D12Fence_iface; };
struct d3d12_shared_fence { int ID3D12Fence_iface; };
struct d3d12_command_list {
    struct d3d12_device *device;
    bool is_recording, is_valid;
    int type, render_pass_flags, timeline_cookie;
    void *submit_allocator, *allocator;
    struct { int state_flags; } rendering_info;
    struct { int vk_cleanup_commands, iteration_count, estimated_cost; struct { int estimated_cost; } iterations[1]; } cmd;
};
typedef struct d3d12_command_list d3d12_command_list_iface;
#define STDMETHODCALLTYPE
#define D3D12_FENCE_FLAG_SHARED 1
#define S_OK 0
#define S_FALSE 1
#define E_FAIL ((HRESULT)0x80004005)
#define E_OUTOFMEMORY ((HRESULT)0x8007000e)
#define E_POINTER ((HRESULT)0x80004003)
#define E_NOTIMPL ((HRESULT)0x80004001)
#define E_INVALIDARG ((HRESULT)0x80070057)
#define E_NOINTERFACE ((HRESULT)0x80004002)
#define DXGI_ERROR_DEVICE_REMOVED ((HRESULT)0x887a0005)
#define FAILED(hr) ((hr) < 0)
#define SUCCEEDED(hr) ((hr) >= 0)
#define VK_SUCCESS 0
#define VK_ERROR_OUT_OF_HOST_MEMORY -1
#define VK_ERROR_OUT_OF_DEVICE_MEMORY -2
#define VK_ERROR_DEVICE_LOST -4
#define VK_ERROR_EXTENSION_NOT_PRESENT -7
#define VK_ERROR_VALIDATION_FAILED_EXT -1000011001
#define vkd3d_atomic_uint32_load_explicit(p, order) __atomic_load_n(p, __ATOMIC_RELAXED)
#define vkd3d_atomic_uint32_increment(p, order) __atomic_add_fetch(p, 1, __ATOMIC_RELAXED)
#define TRACE(...) ((void)0)
#define FIXME(...) ((void)0)
#define WARN(...) ((void)0)
#define ERR(...) ((void)0)

static unsigned int api_reports, vk_reports, queries, regular, metadata;
static char last[512];
static HRESULT create_status, shared_status, query_status, parse_status;
static VkResult end_result;
#define INFO(...) do { \
    int n = snprintf(last, sizeof(last), __VA_ARGS__); \
    assert(n > 0 && n < (int)sizeof(last) && last[n - 1] == '\n'); \
    assert(!strstr(last, "0xdeadbeef")); \
    if (strstr(last, "PC5 api_failure")) ++api_reports; \
    else { assert(strstr(last, "PC5 vk_failure")); ++vk_reports; } \
} while (0)
#define impl_from_ID3D12Device(iface) (iface)
#define impl_from_ID3D12GraphicsCommandList(iface) (iface)
#define return_interface(object, iid, riid, dest) ((void)(object), ++queries, query_status)
#define MOCK_CREATE(type) ((void)device, object = &(struct type){0}, create_status)
#define d3d12_heap_create(...) MOCK_CREATE(d3d12_heap)
#define d3d12_descriptor_heap_create(...) MOCK_CREATE(d3d12_descriptor_heap)
#define d3d12_resource_create_committed(...) MOCK_CREATE(d3d12_resource)
#define d3d12_fence_create(...) (++regular, MOCK_CREATE(d3d12_fence))
#define d3d12_shared_fence_create(...) (shared_object = &(struct d3d12_shared_fence){0}, shared_status)
#define vkd3d_pipeline_state_desc_from_d3d12_stream_desc(...) ((void)&pipeline_desc, (void)&pipeline_type, parse_status)
#define d3d12_pipeline_state_create(...) MOCK_CREATE(d3d12_pipeline_state)
#define VK_CALL(expr) ((void)vk_procs, end_result)
#define VKD3D_RENDERING_END_OF_COMMAND_LIST 1
#define D3D12_RENDER_PASS_FLAG_SUSPENDING_PASS 1
#define d3d12_command_list_flush_dgc_batch(...) ((void)0)
#define d3d12_command_list_update_conditional_rendering_state(...) ((void)0)
#define vkd3d_debug_control_is_test_suite() true
#define d3d12_command_list_debug_mark_end_region(...) ((void)0)
#define d3d12_device_use_embedded_mutable_descriptors(...) false
#define vkd3d_memcpy_non_temporal_barrier() ((void)0)
#define d3d12_command_list_decay_tracked_state(...) ((void)0)
#define d3d12_command_list_gather_pending_queries(...) true
#define d3d12_command_list_mark_as_invalid(...) ((void)0)
#define d3d12_command_list_check_render_pass_validation(...) ((void)0)
#define d3d12_command_list_build_init_commands(...) create_status
#define d3d12_command_allocator_free_command_buffer(...) ((void)0)
#define vkd3d_queue_timeline_trace_close_command_list(...) ((void)0)
struct d3d12_command_allocator { int type; };
struct d3d12_command_queue { int ID3D12CommandQueue_iface; };
typedef struct d3d12_command_allocator ID3D12CommandAllocator;
typedef struct d3d12_fence d3d12_fence_iface;
typedef void *HANDLE;
typedef int ID3D12PipelineState, D3D12_COMMAND_QUEUE_DESC;
static unsigned resets, allocations, events;
static VkResult refusal_status;
#define d3d12_command_allocator_from_iface(a) (a)
#define d3d12_command_allocator_allocate_command_buffer(a,l,out) (++allocations, *(out) = refusal_status, create_status)
#define d3d12_command_list_reset_state(l,s) (++resets)
#define impl_from_ID3D12Fence1(f) (f)
#define d3d12_fence_set_event_on_completion(f,v,e) ((void)(f), ++events, create_status)
#define d3d12_command_queue_create(...) MOCK_CREATE(d3d12_command_queue)
#include "pc5_api.h"
#include "api.inc"

static HRESULT result_once(HRESULT value)
{
    PC5_API_RETURN((++queries, value), test, .flags = ++metadata);
}

static uint32_t tickets, winners;
static void *race(void *unused)
{
    for (int i = 0; i < 1000; ++i)
        if (pc5_api_reserve(&tickets))
            __atomic_add_fetch(&winners, 1, __ATOMIC_RELAXED);
    return NULL;
}

int main(void)
{
    struct d3d12_device device = {0};
    D3D12_RESOURCE_DESC1 desc = {UINT64_C(8589934593), 1, 5, 6, 28, 12};
    D3D12_HEAP_DESC heap = {UINT64_C(4294967297), 18};
    D3D12_DESCRIPTOR_HEAP_DESC descriptors = {16384, 1, 2};
    D3D12_PIPELINE_STATE_STREAM_DESC stream = {260};
    struct d3d12_command_list list = {.device = &device, .type = 3, .is_recording = true,
            .is_valid = true, .cmd.iteration_count = 1};
    void *out = &device;
    pthread_t threads[8];

    HRESULT ignored[] = {S_OK, S_FALSE, E_INVALIDARG, E_NOINTERFACE, E_NOTIMPL};
    for (unsigned int i = 0; i < sizeof(ignored) / sizeof(*ignored); ++i)
        assert(result_once(ignored[i]) == ignored[i]);
    assert(!api_reports && !metadata && queries == 5);
    queries = 0;

    shared_status = E_NOTIMPL;
    assert(d3d12_device_CreateFence(&device, 0, 1, 0, &out) == S_OK);
    assert(regular == 1 && queries == 1 && !api_reports);
    shared_status = DXGI_ERROR_DEVICE_REMOVED;
    assert(d3d12_device_CreateFence(&device, 0, 1, 0, &out) == shared_status);
    assert(regular == 1 && queries == 1 && api_reports == 1 && strstr(last, "stage=shared_create"));
    query_status = E_OUTOFMEMORY;
    assert(d3d12_device_CreateFence(&device, 0, 0, 0, &out) == query_status);
    assert(regular == 2 && queries == 2 && api_reports == 2 && strstr(last, "stage=query"));
    query_status = S_FALSE;
    assert(d3d12_device_CreateFence(&device, 0, 0, 0, NULL) == S_FALSE);
    assert(queries == 3 && api_reports == 2);

    create_status = E_OUTOFMEMORY;
    assert(d3d12_device_CreateCommittedResource2(&device, NULL, 3, &desc, 0, NULL, NULL, 0, &out) == create_status);
    assert(!out && queries == 3 && api_reports == 3 && !vk_reports);
    assert(strstr(last, "CreateCommittedResource2 stage=create hr=0x8007000e") && strstr(last, "width=8589934593"));
    assert(strstr(last, "format=28 flags=0xc heap_flags=0x3"));
    out = &device;
    assert(d3d12_device_CreateHeap1(&device, &heap, NULL, 0, &out) == create_status);
    assert(!out && api_reports == 4 && strstr(last, "size=4294967297 flags=0x12"));
    assert(d3d12_device_CreateDescriptorHeap(&device, &descriptors, 0, &out) == create_status);
    assert(api_reports == 5 && strstr(last, "flags=0x1 type=2 count=16384"));
    parse_status = E_OUTOFMEMORY;
    assert(d3d12_device_CreatePipelineState(&device, &stream, 0, &out) == parse_status);
    assert(api_reports == 6 && strstr(last, "stage=parse") && strstr(last, "size=260"));
    assert(d3d12_command_list_Close(&list) == create_status);
    assert(api_reports == 7 && strstr(last, "stage=init") && list.is_recording);
    create_status = S_OK;
    end_result = VK_ERROR_DEVICE_LOST;
    assert(d3d12_command_list_Close(&list) == E_FAIL);
    assert(api_reports == 8 && vk_reports == 1 && strstr(last, "stage=end") && strstr(last, "vr=-4"));
    end_result = VK_SUCCESS;
    assert(d3d12_command_list_Close(&list) == S_OK && !list.is_recording);
    assert(d3d12_command_list_Close(&list) == E_FAIL && api_reports == 8);

    assert(hresult_from_vk_result(VK_ERROR_VALIDATION_FAILED_EXT) == E_INVALIDARG && vk_reports == 1);
    assert(hresult_from_vk_result(VK_ERROR_OUT_OF_HOST_MEMORY) == E_OUTOFMEMORY && strstr(last, "vr=-1"));
    assert(hresult_from_vk_result(VK_ERROR_OUT_OF_DEVICE_MEMORY) == E_OUTOFMEMORY && strstr(last, "vr=-2"));
    for (int i = 0; i < 1000; ++i)
    {
        assert(result_once(E_OUTOFMEMORY) == E_OUTOFMEMORY);
        assert(result_once(DXGI_ERROR_DEVICE_REMOVED) == DXGI_ERROR_DEVICE_REMOVED);
        assert(result_once(E_FAIL) == E_FAIL);
        assert(hresult_from_vk_result(-1) == E_OUTOFMEMORY);
        assert(hresult_from_vk_result(-2) == E_OUTOFMEMORY);
        assert(hresult_from_vk_result(-4) == E_FAIL);
    }
    assert(api_reports == 24 && vk_reports == 24 && metadata == 16 && queries == 3003);
    for (unsigned int i = 0; i < 8; ++i) assert(!pthread_create(&threads[i], NULL, race, NULL));
    for (unsigned int i = 0; i < 8; ++i) assert(!pthread_join(threads[i], NULL));
    assert(winners == 8);
    /* Independent terminal OOM quota still works when speculative
     * HRESULT and conversion reports have both been exhausted. */
    ID3D12CommandAllocator allocator = {.type = 3};
    d3d12_fence_iface fence = {0};
    create_status = E_OUTOFMEMORY;
    assert(d3d12_command_list_Reset(&list, NULL, NULL) == E_INVALIDARG && !allocations);
    for (refusal_status = -1; refusal_status >= -4; refusal_status *= 2) {
        assert(d3d12_command_list_Reset(&list, &allocator, NULL) == E_OUTOFMEMORY);
        assert(!resets && !list.allocator && strstr(last, "d3d12_command_list_Reset stage=reset hr=0x8007000e"));
        assert(strstr(last, refusal_status == -1 ? "vr=-1" : refusal_status == -2 ? "vr=-2" : "vr=-4"));
    }
    refusal_status = 0;
    assert(d3d12_command_list_Reset(&list, &allocator, NULL) == E_OUTOFMEMORY && strstr(last, "vr=0"));
    assert(allocations == 4 && api_reports == 28);
    assert(d3d12_command_list_Reset(&list, &allocator, NULL) == E_OUTOFMEMORY);
    assert(d3d12_fence_SetEventOnCompletion(&fence, 123, NULL) == E_OUTOFMEMORY);
    assert(events == 1 && api_reports == 30 && strstr(last, "stage=event"));
    assert(d3d12_device_CreateCommandQueue(&device, NULL, 0, &out) == E_OUTOFMEMORY);
    assert(api_reports == 31 && queries == 3003 && strstr(last, "stage=create"));
    create_status = S_OK;
    query_status = E_OUTOFMEMORY;
    assert(d3d12_device_CreateCommandQueue(&device, NULL, 0, &out) == E_OUTOFMEMORY);
    assert(api_reports == 32 && queries == 3004 && strstr(last, "stage=query"));
    assert(d3d12_command_list_Reset(&list, &allocator, NULL) == S_OK && resets == 1 && list.allocator == &allocator);
    create_status = E_OUTOFMEMORY;
    for (unsigned int i = 0; i < 100; ++i)
        assert(d3d12_fence_SetEventOnCompletion(&fence, 123, NULL) == E_OUTOFMEMORY);
    assert(api_reports == 32 && events == 101 && vk_reports == 24);
    puts("VKD3D API failures: create/query/close, fallback, HRESULT, VkResult and concurrent caps OK");
    puts("VKD3D terminal OOM: command reset, fence event, queue, raw failures and independent cap passed");
    return 0;
}
