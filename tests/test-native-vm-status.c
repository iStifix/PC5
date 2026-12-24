/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define __PROSPERO__ 1
#define _WIN64 1
typedef int BOOL;
typedef int32_t NTSTATUS;
typedef uint32_t ULONG;
typedef uintptr_t ULONG_PTR;
typedef size_t SIZE_T;
enum { FALSE, TRUE, PAGE_NOACCESS = 1 };
#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_NO_MEMORY ((NTSTATUS)0xc0000017)
#define STATUS_COMMITMENT_LIMIT ((NTSTATUS)0xc000012d)
#define STATUS_ACCESS_DENIED ((NTSTATUS)0xc0000022)
#define EXCEPTION_IN_PAGE_ERROR ((NTSTATUS)0xc0000006)

typedef struct { NTSTATUS ExceptionCode; ULONG NumberParameters; ULONG_PTR ExceptionInformation[3]; } EXCEPTION_RECORD;
typedef struct { ULONG LastErrorValue, LastStatusValue; } TEB;
static _Thread_local TEB teb;
static _Thread_local int virtual_mutex;
static TEB *NtCurrentTeb(void) { return &teb; }
#define is_wow64() 0
#define ps5_log_wow_views(...) ((void)0)
static void server_leave_uninterrupted_section(int *lock, int *mask)
{
    assert(lock == &virtual_mutex && *lock == 1 && !*mask);
    *lock = 0;
    errno = EINTR; /* must not hide a captured protection error */
}
static unsigned emitted;
static char lines[72][128];
static void save_line(const char *line, size_t n)
{
    assert(!virtual_mutex && n < sizeof(lines[0]) && n && line[n - 1] == '\n');
    unsigned i = __atomic_fetch_add(&emitted, 1, __ATOMIC_RELAXED);
    assert(i < sizeof(lines) / sizeof(lines[0]));
    memcpy(lines[i], line, n);
}
static void vm_write(FILE *file, const char *fmt, const char *op, unsigned code,
                     unsigned long long bytes, unsigned flag)
{
    char text[128];
    assert(file == stderr && flag <= 1);
    int n = snprintf(text, sizeof(text), fmt, op, code, bytes, flag);
    assert(n > 0 && (size_t)n < sizeof(text));
    save_line(text, n);
    errno = ENOSPC;
}
static int __wine_dbg_write(const char *text, unsigned int count)
{
    save_line(text, count);
    teb.LastErrorValue = teb.LastStatusValue = 99;
    return -1;
}
#define fprintf vm_write
#include "status.inc"
#undef fprintf

static void *race(void *argument)
{
    (void)argument;
    EXCEPTION_RECORD rec = {STATUS_NO_MEMORY, 0, {0}};
    for (unsigned i = 0; i < 128; ++i) {
        ps5_vm_status(FALSE, STATUS_NO_MEMORY, 65536, FALSE);
        assert(pc5_vm_exception(&rec));
    }
    return NULL;
}

int main(void)
{
    void *out = NULL;
    SIZE_T len = 0;
    ULONG old = 0;
    virtual_mutex = 1;
    assert(!allocation(STATUS_SUCCESS, 32768, &out, &len));
    assert(out == &virtual_mutex && len == 32768 && !emitted && !virtual_mutex);
    virtual_mutex = 1;
    assert(!protection(STATUS_SUCCESS, 16384, &out, &len, &old));
    assert(out == &virtual_mutex && len == 16384 && old == 4 && !emitted && !virtual_mutex);
    out = NULL;
    len = 0;
    virtual_mutex = 1;
    errno = EACCES;
    assert(protection(STATUS_ACCESS_DENIED, 16384, &out, &len, &old) == STATUS_ACCESS_DENIED);
    assert(!emitted && !out && !len && old == PAGE_NOACCESS);
    virtual_mutex = 1;
    errno = ENOMEM;
    assert(protection(STATUS_ACCESS_DENIED, 4096, &out, &len, &old) == STATUS_ACCESS_DENIED);
    assert(!out && !len && old == PAGE_NOACCESS && errno == EINTR);
    virtual_mutex = 1;
    assert(allocation(STATUS_NO_MEMORY, UINT64_C(1) << 33, &out, &len) == STATUS_NO_MEMORY);
    assert(!out && !len && errno == EINTR);
    virtual_mutex = 1;
    assert(allocation(STATUS_COMMITMENT_LIMIT, 65536, &out, &len) == STATUS_COMMITMENT_LIMIT);
    virtual_mutex = 1;
    assert(protection(STATUS_NO_MEMORY, 8192, &out, &len, &old) == STATUS_NO_MEMORY);
    virtual_mutex = 1;
    assert(protection(STATUS_COMMITMENT_LIMIT, 4096, &out, &len, &old) == STATUS_COMMITMENT_LIMIT);
    if (!PC5_TELEMETRY) {
        assert(!emitted && !virtual_mutex && !out && !len && errno == EINTR);
        puts("Wine Release VM: exact NTSTATUS, unlock and errno without diagnostics passed");
        return 0;
    }
    assert(emitted == 5);
    assert(!strcmp(lines[0], "wine-ps5: vm_status op=protect status=0xc0000022 bytes=4096 enomem=1\n"));
    assert(!strcmp(lines[1], "wine-ps5: vm_status op=allocate status=0xc0000017 bytes=8589934592 enomem=0\n"));
    assert(!strcmp(lines[2], "wine-ps5: vm_status op=allocate status=0xc000012d bytes=65536 enomem=0\n"));
    assert(!strcmp(lines[3], "wine-ps5: vm_status op=protect status=0xc0000017 bytes=8192 enomem=0\n"));
    assert(!strcmp(lines[4], "wine-ps5: vm_status op=protect status=0xc000012d bytes=4096 enomem=0\n"));
    EXCEPTION_RECORD rec = {EXCEPTION_IN_PAGE_ERROR, 2, {0, UINTPTR_MAX, 0xc0000017}};
    teb = (TEB){17, 21};
    assert(!pc5_vm_exception(&rec));
    rec.NumberParameters = 3;
    rec.ExceptionInformation[2] = UINT64_C(0x100c0000017);
    assert(!pc5_vm_exception(&rec));
    rec.ExceptionInformation[2] = 0xc0000185;
    assert(!pc5_vm_exception(&rec) && emitted == 5);
    rec.ExceptionInformation[2] = 0xc0000017;
    assert(pc5_vm_exception(&rec));
    rec.ExceptionInformation[2] = (ULONG_PTR)STATUS_COMMITMENT_LIMIT;
    assert(pc5_vm_exception(&rec));
    rec.NumberParameters = 0;
    rec.ExceptionCode = STATUS_COMMITMENT_LIMIT;
    assert(pc5_vm_exception(&rec));
    assert(teb.LastErrorValue == 17 && teb.LastStatusValue == 21 && emitted == 8);
    assert(!strcmp(lines[5], "wine-ps5: vm_status op=inpage status=0xc0000017 bytes=0 enomem=0\n"));
    assert(!strcmp(lines[6], "wine-ps5: vm_status op=inpage status=0xc000012d bytes=0 enomem=0\n"));
    assert(!strcmp(lines[7], "wine-ps5: vm_status op=dispatch status=0xc000012d bytes=0 enomem=0\n"));
    pthread_t threads[8];
    for (unsigned i = 0; i < 8; ++i) assert(!pthread_create(&threads[i], NULL, race, NULL));
    for (unsigned i = 0; i < 8; ++i) assert(!pthread_join(threads[i], NULL));
    assert(emitted == 8 + 7 + 8);
    for (unsigned i = 8; i < emitted; ++i)
        assert(!strcmp(lines[i], "wine-ps5: vm_status op=allocate status=0xc0000017 bytes=65536 enomem=0\n") ||
               !strcmp(lines[i], "wine-ps5: vm_status op=dispatch status=0xc0000017 bytes=0 enomem=0\n"));
    puts("Wine VM status: unlock, errno, exact NTSTATUS, PE dispatch, in-page cause and caps passed");
    return 0;
}
