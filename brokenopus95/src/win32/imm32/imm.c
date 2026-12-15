/* IMM32.DLL: the input method manager with no input method installed.
 * Windows have no input context and every IME query answers "none". */
#include <windows.h>
#include <imm.h>

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r) { return TRUE; }

HIMC WINAPI ImmGetContext(HWND h) { return NULL; }
BOOL WINAPI ImmReleaseContext(HWND h, HIMC c) { return TRUE; }
HIMC WINAPI ImmAssociateContext(HWND h, HIMC c) { return NULL; }
BOOL WINAPI ImmAssociateContextEx(HWND h, HIMC c, DWORD flags) { return TRUE; }
HIMC WINAPI ImmCreateContext(void) { return NULL; }
BOOL WINAPI ImmDestroyContext(HIMC c) { return FALSE; }
BOOL WINAPI ImmIsIME(HKL hkl) { return FALSE; }
BOOL WINAPI ImmGetOpenStatus(HIMC c) { return FALSE; }
BOOL WINAPI ImmSetOpenStatus(HIMC c, BOOL open) { return FALSE; }
LONG WINAPI ImmGetCompositionStringA(HIMC c, DWORD idx, LPVOID buf, DWORD n) { return IMM_ERROR_NODATA; }
LONG WINAPI ImmGetCompositionStringW(HIMC c, DWORD idx, LPVOID buf, DWORD n) { return IMM_ERROR_NODATA; }
BOOL WINAPI ImmSetCompositionStringA(HIMC c, DWORD idx, LPVOID comp, DWORD cl, LPVOID read, DWORD rl) { return FALSE; }
BOOL WINAPI ImmSetCompositionStringW(HIMC c, DWORD idx, LPVOID comp, DWORD cl, LPVOID read, DWORD rl) { return FALSE; }
BOOL WINAPI ImmGetConversionStatus(HIMC c, LPDWORD conv, LPDWORD sent)
{
    if (conv)
        *conv = 0;
    if (sent)
        *sent = 0;
    return FALSE;
}
BOOL WINAPI ImmSetConversionStatus(HIMC c, DWORD conv, DWORD sent) { return FALSE; }
BOOL WINAPI ImmNotifyIME(HIMC c, DWORD action, DWORD idx, DWORD val) { return FALSE; }
HWND WINAPI ImmGetDefaultIMEWnd(HWND h) { return NULL; }
UINT WINAPI ImmGetVirtualKey(HWND h) { return VK_PROCESSKEY; }
BOOL WINAPI ImmSetCompositionWindow(HIMC c, LPCOMPOSITIONFORM f) { return FALSE; }
BOOL WINAPI ImmGetCompositionWindow(HIMC c, LPCOMPOSITIONFORM f) { return FALSE; }
BOOL WINAPI ImmSetCandidateWindow(HIMC c, LPCANDIDATEFORM f) { return FALSE; }
BOOL WINAPI ImmGetCandidateWindow(HIMC c, DWORD idx, LPCANDIDATEFORM f) { return FALSE; }
BOOL WINAPI ImmSetCompositionFontA(HIMC c, LPLOGFONTA f) { return FALSE; }
BOOL WINAPI ImmSetCompositionFontW(HIMC c, LPLOGFONTW f) { return FALSE; }
BOOL WINAPI ImmGetCompositionFontA(HIMC c, LPLOGFONTA f) { return FALSE; }
BOOL WINAPI ImmGetCompositionFontW(HIMC c, LPLOGFONTW f) { return FALSE; }
UINT WINAPI ImmGetDescriptionA(HKL hkl, LPSTR buf, UINT n)
{
    if (buf && n)
        buf[0] = 0;
    return 0;
}
UINT WINAPI ImmGetDescriptionW(HKL hkl, LPWSTR buf, UINT n)
{
    if (buf && n)
        buf[0] = 0;
    return 0;
}
UINT WINAPI ImmGetIMEFileNameA(HKL hkl, LPSTR buf, UINT n)
{
    if (buf && n)
        buf[0] = 0;
    return 0;
}
UINT WINAPI ImmGetIMEFileNameW(HKL hkl, LPWSTR buf, UINT n)
{
    if (buf && n)
        buf[0] = 0;
    return 0;
}
DWORD WINAPI ImmGetProperty(HKL hkl, DWORD idx) { return 0; }
BOOL WINAPI ImmSimulateHotKey(HWND h, DWORD id) { return FALSE; }
HKL WINAPI ImmInstallIMEA(LPCSTR file, LPCSTR text) { return NULL; }
HKL WINAPI ImmInstallIMEW(LPCWSTR file, LPCWSTR text) { return NULL; }
BOOL WINAPI ImmConfigureIMEA(HKL hkl, HWND h, DWORD mode, LPVOID data) { return FALSE; }
BOOL WINAPI ImmConfigureIMEW(HKL hkl, HWND h, DWORD mode, LPVOID data) { return FALSE; }
LRESULT WINAPI ImmEscapeA(HKL hkl, HIMC c, UINT esc, LPVOID data) { return 0; }
LRESULT WINAPI ImmEscapeW(HKL hkl, HIMC c, UINT esc, LPVOID data) { return 0; }
DWORD WINAPI ImmGetCandidateListA(HIMC c, DWORD idx, LPCANDIDATELIST l, DWORD n) { return 0; }
DWORD WINAPI ImmGetCandidateListW(HIMC c, DWORD idx, LPCANDIDATELIST l, DWORD n) { return 0; }
DWORD WINAPI ImmGetCandidateListCountA(HIMC c, LPDWORD count)
{
    if (count)
        *count = 0;
    return 0;
}
DWORD WINAPI ImmGetCandidateListCountW(HIMC c, LPDWORD count)
{
    if (count)
        *count = 0;
    return 0;
}
DWORD WINAPI ImmGetGuideLineA(HIMC c, DWORD idx, LPSTR buf, DWORD n) { return 0; }
DWORD WINAPI ImmGetGuideLineW(HIMC c, DWORD idx, LPWSTR buf, DWORD n) { return 0; }
BOOL WINAPI ImmDisableIME(DWORD tid) { return TRUE; }
BOOL WINAPI ImmDisableTextFrameService(DWORD tid) { return TRUE; }
BOOL WINAPI ImmGetHotKey(DWORD id, LPUINT mod, LPUINT vk, HKL *hkl) { return FALSE; }
BOOL WINAPI ImmSetHotKey(DWORD id, UINT mod, UINT vk, HKL hkl) { return FALSE; }
BOOL WINAPI ImmGetStatusWindowPos(HIMC c, LPPOINT pt) { return FALSE; }
BOOL WINAPI ImmSetStatusWindowPos(HIMC c, LPPOINT pt) { return FALSE; }
BOOL WINAPI ImmIsUIMessageA(HWND h, UINT m, WPARAM w, LPARAM l) { return FALSE; }
BOOL WINAPI ImmIsUIMessageW(HWND h, UINT m, WPARAM w, LPARAM l) { return FALSE; }
BOOL WINAPI ImmRegisterWordA(HKL hkl, LPCSTR read, DWORD style, LPCSTR reg) { return FALSE; }
BOOL WINAPI ImmRegisterWordW(HKL hkl, LPCWSTR read, DWORD style, LPCWSTR reg) { return FALSE; }
BOOL WINAPI ImmUnregisterWordA(HKL hkl, LPCSTR read, DWORD style, LPCSTR reg) { return FALSE; }
BOOL WINAPI ImmUnregisterWordW(HKL hkl, LPCWSTR read, DWORD style, LPCWSTR reg) { return FALSE; }
UINT WINAPI ImmEnumRegisterWordA(HKL hkl, REGISTERWORDENUMPROCA p, LPCSTR read, DWORD style, LPCSTR reg, LPVOID d)
{
    return 0;
}
UINT WINAPI ImmEnumRegisterWordW(HKL hkl, REGISTERWORDENUMPROCW p, LPCWSTR read, DWORD style, LPCWSTR reg, LPVOID d)
{
    return 0;
}
UINT WINAPI ImmGetRegisterWordStyleA(HKL hkl, UINT n, LPSTYLEBUFA buf) { return 0; }
UINT WINAPI ImmGetRegisterWordStyleW(HKL hkl, UINT n, LPSTYLEBUFW buf) { return 0; }
DWORD WINAPI ImmGetConversionListA(HKL hkl, HIMC c, LPCSTR src, LPCANDIDATELIST dst, DWORD n, UINT flag) { return 0; }
DWORD WINAPI ImmGetConversionListW(HKL hkl, HIMC c, LPCWSTR src, LPCANDIDATELIST dst, DWORD n, UINT flag)
{
    return 0;
}
BOOL WINAPI ImmGenerateMessage(HIMC c) { return FALSE; }
LPVOID WINAPI ImmLockIMC(HIMC c) { return NULL; }
BOOL WINAPI ImmUnlockIMC(HIMC c) { return FALSE; }
DWORD WINAPI ImmGetIMCLockCount(HIMC c) { return 0; }
LPVOID WINAPI ImmLockIMCC(HIMCC c) { return NULL; }
BOOL WINAPI ImmUnlockIMCC(HIMCC c) { return FALSE; }
HIMCC WINAPI ImmCreateIMCC(DWORD n) { return NULL; }
HIMCC WINAPI ImmDestroyIMCC(HIMCC c) { return c; }
DWORD WINAPI ImmGetIMCCSize(HIMCC c) { return 0; }
LRESULT WINAPI ImmRequestMessageA(HIMC c, WPARAM w, LPARAM l) { return 0; }
LRESULT WINAPI ImmRequestMessageW(HIMC c, WPARAM w, LPARAM l) { return 0; }
