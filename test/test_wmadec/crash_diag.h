/* VEH 崩溃诊断：捕获 0xC0000005，打印异常地址+栈回溯候选（配合 addr2line 定位） */
#include <windows.h>
#include <stdio.h>
#include <stdint.h>

static LONG WINAPI wmaVecHandler(EXCEPTION_POINTERS *ep)
{
    if (ep->ExceptionRecord->ExceptionCode != 0xC0000005)
        return EXCEPTION_CONTINUE_SEARCH;
    FILE *g = fopen("wma_crash.txt", "w");
    if (g)
    {
        uintptr_t eip = (uintptr_t)ep->ExceptionRecord->ExceptionAddress;
        fprintf(g, "SEGV at EIP=0x%08lx access=%lu addr=0x%p\n",
                (unsigned long)eip,
                (unsigned long)ep->ExceptionRecord->ExceptionInformation[0],
                ep->ExceptionRecord->ExceptionInformation[1]);
        /* 扫栈找候选返回地址（模块内 0x00400000 段附近） */
        uintptr_t *sp = (uintptr_t *)ep->ContextRecord->Esp;
        for (int i = 0; i < 512; i++)
        {
            uintptr_t v = sp[i];
            if (v > 0x00400000 && v < 0x02000000)
                fprintf(g, "  stack[%d @%p] = 0x%08lx\n", i, (void *)&sp[i], (unsigned long)v);
        }
        fclose(g);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static void wmaVehInit(void)
{
    AddVectoredExceptionHandler(1, wmaVecHandler);
}
