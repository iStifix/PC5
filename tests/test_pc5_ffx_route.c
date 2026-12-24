/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise the real PC5 Wine module loader with a local stand-in provider.
 * No game code is used. Both providers report distinct function addresses. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <assert.h>
#ifdef PROVIDER
__declspec(dllexport) uint32_t ffxCreateContext(void **ctx, void *d, void *a)
{
    (void)d; (void)a; *ctx = (void *)0x501; return 0;
}
__declspec(dllexport) uint32_t ffxDestroyContext(void **ctx, void *a) { (void)a; *ctx = NULL; return 0; }
__declspec(dllexport) uint32_t ffxDispatch(void **ctx, void *d) { (void)ctx; (void)d; return 101; }
__declspec(dllexport) uint32_t ffxQuery(void **ctx, void *d) { (void)ctx; (void)d; return 102; }
__declspec(dllexport) uint32_t ffxConfigure(void **ctx, void *d) { (void)ctx; (void)d; return 103; }
#else
typedef uint32_t (*Create)(void **, void *, void *);
typedef uint32_t (*Destroy)(void **, void *);
int main(int argc, char **argv)
{
    static const char *const names[] = {"ffxCreateContext","ffxDestroyContext","ffxDispatch","ffxQuery","ffxConfigure"};
    assert(argc == 3);
    HMODULE m=LoadLibraryA(argv[1]);
    assert(m);
    FARPROC proc[5];
    for (int j=4;j>=0;--j) {
        proc[j]=GetProcAddress(m,names[j]);
        assert(proc[j]);
    }
    HMODULE adapter=GetModuleHandleA("pc5_fsr4.dll");
    assert(!!adapter == (argv[2][0]=='1'));
    for (int j=0;j<5;++j) {
        if (adapter) assert(proc[j] == GetProcAddress(adapter,names[j]));
        assert(proc[j] == GetProcAddress(m,names[j]));
    }
    assert(!GetProcAddress(m,"ffxUnknown"));
    void *ctx=NULL;
    assert(!((Create)(void *)proc[0])(&ctx,NULL,NULL) && ctx==(void *)0x501);
    for(int j=2;j<5;++j) assert(((Destroy)(void *)proc[j])(&ctx,NULL)==(unsigned)(99+j));
    assert(!((Destroy)(void *)proc[1])(&ctx,NULL) && !ctx);
    printf("Wine x64 FFX route %s provider=%d complete and original calls passed\n",argv[1],!!adapter);
    return 0;
}
#endif
