/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host fixture for test_wine_counters.py. The game supplies a byte count
 * and an uninitialized output buffer. Only the query is simulated here. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int BOOL;
typedef uint32_t ULONG, DWORD;
typedef void *HANDLE;
#if WORD_BITS == 32
typedef uint32_t SIZE_T;
#else
typedef uint64_t SIZE_T;
#endif
#define WINAPI
#define DECLSPEC_HOTPATCH
#define TRUE 1
#define FALSE 0
#define ProcessVmCounters 3
#define ERROR_INSUFFICIENT_BUFFER 122
#include "types.inc"
static int failed, calls, last_error;
static void SetLastError(int code) { last_error = code; }
static BOOL set_ntstatus(int status) { return !status; }

static const VM_COUNTERS_EX counters = {
    .WorkingSetSize = 10, .PeakWorkingSetSize = 11, .PagefileUsage = 12, .PeakPagefileUsage = 13,
    .PageFaultCount = 14, .QuotaPeakPagedPoolUsage = 15, .QuotaPagedPoolUsage = 16,
    .QuotaPeakNonPagedPoolUsage = 17, .QuotaNonPagedPoolUsage = 18,
    .PrivateUsage = (SIZE_T)UINT64_C(0x123456789)
};
static int NtQueryInformationProcess(HANDLE process, int kind, void *out, size_t n, void *returned)
{
    assert(process && kind == ProcessVmCounters && !returned);
    assert(n == sizeof(VM_COUNTERS) || n == sizeof(counters));
    calls++;
    if (failed) return -1;
    memcpy(out, &counters, n);
    return 0;
}
#include "query.inc"

int main(void)
{
    struct { PROCESS_MEMORY_COUNTERS prefix; SIZE_T private_usage; } data;
    const size_t base = sizeof(data.prefix), full = sizeof(data);
    assert(base == (WORD_BITS == 64 ? 72 : 40) && full == base + sizeof(SIZE_T));
    for (DWORD length = 0; length <= full; length++) {
        calls = last_error = 0;
        memset(&data, 0xcc, full);
        if (length < base) {
            assert(!GetProcessMemoryInfo(&calls, &data.prefix, length));
            assert(!calls && last_error == ERROR_INSUFFICIENT_BUFFER);
            for (size_t i = 0; i < full; i++) assert(((unsigned char *)&data)[i] == 0xcc);
            continue;
        }
        assert(GetProcessMemoryInfo(&calls, &data.prefix, length));
        assert(calls == 1 && data.prefix.cb == (length == full ? full : base));
        assert(data.prefix.PageFaultCount == 14 && data.prefix.WorkingSetSize == 10);
        assert(data.prefix.PagefileUsage == 12 && data.prefix.PeakPagefileUsage == 13);
        if (length == full) assert(data.private_usage == counters.PrivateUsage);
        else for (size_t i = base; i < full; i++) assert(((unsigned char *)&data)[i] == 0xcc);
    }
    failed = 1;
    memset(&data, 0xcc, full);
    assert(!GetProcessMemoryInfo(&calls, &data.prefix, full));
    for (size_t i = 0; i < full; i++) assert(((unsigned char *)&data)[i] == 0xcc);
    printf("Wine %d-bit GetProcessMemoryInfo sizes and failure boundaries passed\n", WORD_BITS);
}
