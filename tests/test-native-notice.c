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
typedef uintptr_t HWND;
typedef uintptr_t ULONG_PTR;
enum { GA_PARENT = 1, GCW_ATOM = -32, WC_DIALOG = 0x8002 };
typedef __WCHAR_TYPE__ WCHAR;
_Static_assert(sizeof(WCHAR) == 2, "UTF-16");
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define IS_INTRESOURCE(p) ((uintptr_t)(p) < 65536)
enum { FALSE, TRUE, IDOK = 1, IDNO = 7, IDTRYAGAIN = 10, IDCONTINUE = 11,
       MB_TYPEMASK = 15, MB_CANCELTRYCONTINUE = 6 };
static _Thread_local DWORD last_error;
static DWORD GetLastError(void) { return last_error; }
static void SetLastError(DWORD e) { last_error = e; }
static unsigned parents, records;
static HWND NtUserGetAncestor(HWND hwnd, UINT type)
{
    ++parents;
    SetLastError(90);
    assert(type == GA_PARENT);
    return hwnd == 1 ? 0 : hwnd + 1;
}
static DWORD NtUserGetClassLongW(HWND hwnd, int code)
{
    SetLastError(91);
    assert(code == GCW_ATOM);
    return hwnd == 3 ? 42 : WC_DIALOG;
}
static char lines[37][96];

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
    SetLastError(256);
    pc5_notice_attach();
    assert(records == 33 && GetLastError() == 256);
    assert(!strcmp(lines[32], sizeof(void *) == 8 ? "wine-ps5: notice phase=attach bits=64\n" :
                                                     "wine-ps5: notice phase=attach bits=32\n"));
    pc5_notice_static(3, NULL, 18);
    pc5_notice_static(3, (const WCHAR *)(uintptr_t)10, 18);
    pc5_notice_static(3, L"private", 7);
    assert(!parents);
    pc5_notice_static(1, L"Out of video memory", 19);
    pc5_notice_static(2, L"Out of video memory", 19);
    assert(parents == 2 && records == 33 && GetLastError() == 256);
    /* Bound the classifier by the painter's returned length. A suffix
     * outside that length cannot turn an unknown label into an error. */
    pc5_notice_static(3, L"PrivateMarker Out of video memory", 13);
    assert(records == 34 && !strcmp(lines[33], "wine-ps5: notice phase=static kind=unknown\n"));
    pc5_notice_static(3, L"Out of video memory PrivateMarker", 19);
    pc5_notice_static(3, L"Out of video memory PrivateMarker", 19);
    assert(records == 35 && !strcmp(lines[34], "wine-ps5: notice phase=static kind=memory\n"));
    pc5_notice_static(3, L"Fatal Error", 11);
    pc5_notice_static(3, L"Device Lost", 11);
    assert(records == 37 && GetLastError() == 256);
    assert(!strcmp(lines[35], "wine-ps5: notice phase=static kind=fatal\n"));
    assert(!strcmp(lines[36], "wine-ps5: notice phase=static kind=device\n"));
    pc5_notice_static(3, L"PrivateMarker", 13);
    assert(parents == 7 && records == 37 && GetLastError() == 256);
    puts("Native user32: attach, dialog STATIC, UTF-16, privacy, LastError and concurrent message caps passed");
    return 0;
}
