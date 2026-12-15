/* KERNEL32 exported memory helpers and MulDiv. */
#include "k32.h"

#undef RtlZeroMemory
#undef RtlMoveMemory
#undef RtlFillMemory
#undef RtlCopyMemory
void WINAPI RtlZeroMemory(PVOID d, SIZE_T n) { memset(d, 0, n); }
void WINAPI RtlMoveMemory(PVOID d, const VOID *s, SIZE_T n) { memmove(d, s, n); }
void WINAPI RtlFillMemory(PVOID d, SIZE_T n, BYTE v) { memset(d, v, n); }

int WINAPI MulDiv(int a, int b, int c)
{
    if (!c)
        return -1;
    s64 r = (s64)a * b;
    /* round half away from zero like Windows */
    if ((r < 0) != (c < 0))
        r -= c / 2;
    else
        r += c / 2;
    return (int)(r / c);
}

LANGID WINAPI GetUserDefaultUILanguage(void) { return 0x0409; }
LANGID WINAPI GetSystemDefaultUILanguage(void) { return 0x0409; }
DWORD WINAPI VerLanguageNameA(DWORD lang, LPSTR buf, DWORD n)
{
    const char *s = "English (United States)";
    k_strncpy0(buf, s, n);
    return k_strlen(buf);
}
DWORD WINAPI GetProcessId(HANDLE h) { return h == GetCurrentProcess() ? GetCurrentProcessId() : 0; }
DWORD WINAPI GetThreadId(HANDLE h) { return h == GetCurrentThread() ? GetCurrentThreadId() : 0; }
BOOL WINAPI GetModuleHandleExA(DWORD f, LPCSTR n, HMODULE *m)
{
    *m = GetModuleHandleA((f & 4) ? NULL : n);
    return *m != NULL;
}
UINT WINAPI GetErrorMode(void) { return pdata()[PD_ERRMODE]; }
