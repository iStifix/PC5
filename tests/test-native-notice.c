/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

typedef unsigned int DWORD, UINT;
typedef int BOOL;
typedef __WCHAR_TYPE__ WCHAR;
_Static_assert(sizeof(WCHAR) == 2, "UTF-16");
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define IS_INTRESOURCE(p) ((uintptr_t)(p) < 65536)
enum { FALSE, TRUE, IDOK = 1, IDNO = 7, IDTRYAGAIN = 10, IDCONTINUE = 11,
       MB_TYPEMASK = 15, MB_CANCELTRYCONTINUE = 6 };
static _Thread_local DWORD last_error;
static DWORD GetLastError(void) { return last_error; }
static void SetLastError(DWORD e) { last_error = e; }
static unsigned records;
static char lines[32][96];

static int __wine_dbg_write(const char *s, unsigned len)
{
    unsigned index = __atomic_fetch_add(&records, 1, __ATOMIC_RELAXED);
    assert(index < ARRAY_SIZE(lines) && len && len < sizeof(lines[index]));
    assert(s[len - 1] == '\n' && !memchr(s, '\0', len));
    memcpy(lines[index], s, len);
    assert(!strstr(lines[index], "PrivateMarker") && !strstr(lines[index], "0x"));
    SetLastError(99);
    return -1;
}

#include "notice.inc"

static void *parallel(void *arg)
{
    (void)arg;
    for (int i = 0; i < 100; ++i) {
        SetLastError(63);
        pc5_notice_open(PC5_UNKNOWN, L"PrivateMarker", 0xf000000f);
        pc5_notice_return(INT_MIN);
        assert(GetLastError() == 63);
    }
    return NULL;
}

int main(void)
{
    int ps = getpagesize();
    WCHAR *p = mmap(NULL, 2 * ps, PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    assert(p != MAP_FAILED && !mprotect((char *)p + ps, ps, PROT_NONE));
    WCHAR *last = (WCHAR *)((char *)p + ps) - PC5_NOTICE_CAPTION;
    for (unsigned i = 0; i < PC5_NOTICE_CAPTION; ++i) last[i] = 'a';
    last[PC5_NOTICE_CAPTION - 1] = 'F';
    assert(pc5_notice_classify(last, PC5_NOTICE_CAPTION) == PC5_UNKNOWN);
    last[PC5_NOTICE_CAPTION - 1] = 0;
    assert(pc5_notice_classify(last, PC5_NOTICE_TEXT) == PC5_UNKNOWN);
    assert(!munmap(p, 2 * ps));
    assert(pc5_notice_classify(NULL, 10) == PC5_UNKNOWN);
    assert(pc5_notice_classify((const WCHAR *)(uintptr_t)41, 10) == PC5_UNKNOWN);
    assert(pc5_notice_classify(L"Fatal Error", 10) == PC5_UNKNOWN);
    assert(pc5_notice_classify(L"Fatal Error", 11) == PC5_FATAL);
    assert(pc5_notice_classify(L"НЕХВАТКА ВИДЕОПАМЯТИ", 100) == PC5_MEMORY);
    assert(pc5_notice_classify(L"Критическая ошибка", 100) == PC5_FATAL);
    assert(pc5_notice_classify(L"Ошибка устройства", 100) == PC5_DEVICE);
    assert(pc5_notice_classify(L"Fatal Error: DXGI_ERROR_DEVICE_HUNG", 100) == PC5_DEVICE);
    assert(pc5_notice_classify(L"0x887A0005: GPU crashed", 100) == PC5_DEVICE);
    assert(pc5_notice_classify(L"VK_ERROR_OUT_OF_DEVICE_MEMORY", 100) == PC5_MEMORY);
    assert(pc5_notice_classify(L"Out of\n VIDEO   MEMORY", 100) == PC5_MEMORY);
    assert(pc5_notice_classify(L"GPU memory allocated", 100) == PC5_UNKNOWN);
    SetLastError(251);
    pc5_notice_open(PC5_FATAL, L"Out of video memory PrivateMarker", 0x40001);
    pc5_notice_return(IDCONTINUE);
    pc5_notice_open(PC5_DEVICE, L"PrivateMarker", 4);
    pc5_notice_return(0x40001);
    pc5_notice_open(PC5_UNKNOWN, L"Fatal Error", 6);
    pc5_notice_return(IDOK);
    assert(GetLastError() == 251 && records == 6);
    assert(!strcmp(lines[0], "wine-ps5: notice phase=open kind=memory buttons=1\n"));
    assert(!strcmp(lines[1], "wine-ps5: notice phase=return button=11\n"));
    assert(!strcmp(lines[2], "wine-ps5: notice phase=open kind=device buttons=4\n"));
    assert(!strcmp(lines[3], "wine-ps5: notice phase=return button=0\n"));
    assert(!strcmp(lines[4], "wine-ps5: notice phase=open kind=fatal buttons=6\n"));
    assert(!strcmp(lines[5], "wine-ps5: notice phase=return button=1\n"));
    pthread_t threads[8];
    for (unsigned i = 0; i < ARRAY_SIZE(threads); ++i) assert(!pthread_create(&threads[i], NULL, parallel, NULL));
    for (unsigned i = 0; i < ARRAY_SIZE(threads); ++i) assert(!pthread_join(threads[i], NULL));
    assert(records == 32 && pc5_open_count == 16 && pc5_return_count == 16);
    for (unsigned i = 6; i < records; ++i)
        assert(!strcmp(lines[i], "wine-ps5: notice phase=open kind=unknown buttons=9\n") ||
               !strcmp(lines[i], "wine-ps5: notice phase=return button=0\n"));
    puts("Native MessageBox: UTF-16, resources, bounds, LastError, privacy, button codes and concurrent caps passed");
    return 0;
}
