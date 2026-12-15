/* Hardware profiles, IsTextUnicode, system shutdown, and the DLL entry. */
#include "adv.h"

#define ERROR_NO_SHUTDOWN_IN_PROGRESS_ 1116
#define ERROR_SHUTDOWN_IN_PROGRESS_ 1115
#define ERROR_BAD_NETPATH_ 53

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    return TRUE;
}

/* ------------------------------------------------------------------ hardware profile */
static void profile_value(const char *name, char *out, DWORD n, const char *def)
{
    HKEY k;
    DWORD type, sz = n;
    out[0] = 0;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "System\\CurrentControlSet\\Control\\IDConfigDB\\Hardware Profiles\\0001",
                      0, KEY_READ, &k) == 0) {
        if (RegQueryValueExA(k, name, NULL, &type, (BYTE *)out, &sz) || type != REG_SZ)
            out[0] = 0;
        RegCloseKey(k);
    }
    out[n - 1] = 0;
    if (!out[0])
        adv_strncpy0(out, def, n);
}

BOOL WINAPI GetCurrentHwProfileA(LPHW_PROFILE_INFOA lpHwProfileInfo)
{
    if (!lpHwProfileInfo) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    lpHwProfileInfo->dwDockInfo = DOCKINFO_DOCKED | DOCKINFO_UNDOCKED;  /* not a dockable machine */
    profile_value("HwProfileGuid", lpHwProfileInfo->szHwProfileGuid, HW_PROFILE_GUIDLEN,
                  "{00000000-0000-0000-0000-000000000000}");
    profile_value("FriendlyName", lpHwProfileInfo->szHwProfileName, MAX_PROFILE_LEN, "Original Configuration");
    return TRUE;
}

BOOL WINAPI GetCurrentHwProfileW(LPHW_PROFILE_INFOW lpHwProfileInfo)
{
    HW_PROFILE_INFOA a;
    if (!lpHwProfileInfo || !GetCurrentHwProfileA(&a)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    lpHwProfileInfo->dwDockInfo = a.dwDockInfo;
    adv_a2w_buf(a.szHwProfileGuid, adv_strlen(a.szHwProfileGuid) + 1, lpHwProfileInfo->szHwProfileGuid,
                HW_PROFILE_GUIDLEN);
    adv_a2w_buf(a.szHwProfileName, adv_strlen(a.szHwProfileName) + 1, lpHwProfileInfo->szHwProfileName,
                MAX_PROFILE_LEN);
    return TRUE;
}

/* ------------------------------------------------------------------ IsTextUnicode */
BOOL WINAPI IsTextUnicode(CONST VOID *lpv, int iSize, LPINT lpiResult)
{
    const BYTE *b = lpv;
    int tests = lpiResult ? *lpiResult : 0xFFFF, found = 0;
    if (!lpv || iSize < 2) {
        if (lpiResult)
            *lpiResult = 0;
        return FALSE;
    }
    const WCHAR *w = lpv;
    int n = iSize / 2;
    if (w[0] == 0xFEFF)
        found |= IS_TEXT_UNICODE_SIGNATURE;
    if (w[0] == 0xFFFE)
        found |= IS_TEXT_UNICODE_REVERSE_SIGNATURE;
    int ascii16 = 1, hi_zero = 0, lo_zero = 0, ctrl = 0, nul_bytes = 0;
    for (int i = 0; i < n; i++) {
        WCHAR c = w[i];
        if (c >= 0x100)
            ascii16 = 0;
        if ((c >> 8) == 0)
            hi_zero++;
        if ((c & 0xFF) == 0)
            lo_zero++;
        if (c == '\r' || c == '\n' || c == '\t' || c == ' ')
            ctrl++;
    }
    for (int i = 0; i < iSize - 1; i += 2)
        if (!b[i] && !b[i + 1])
            nul_bytes++;
    if (ascii16)
        found |= IS_TEXT_UNICODE_ASCII16;
    if (hi_zero * 2 > n)
        found |= IS_TEXT_UNICODE_STATISTICS;
    if (lo_zero * 2 > n)
        found |= IS_TEXT_UNICODE_REVERSE_STATISTICS;
    if (ctrl)
        found |= IS_TEXT_UNICODE_CONTROLS;
    /* an 8-bit text has many NUL-free odd bytes: two NULs in a row within the
     * text is only possible for UTF-16 */
    if (nul_bytes && nul_bytes < n)
        found |= IS_TEXT_UNICODE_NULL_BYTES;
    int any_null = 0;
    for (int i = 0; i < iSize; i++)
        if (!b[i])
            any_null = 1;
    if (!any_null)
        found |= IS_TEXT_UNICODE_ILLEGAL_CHARS;     /* no zero byte at all: nearly certainly 8-bit text */
    if (lpiResult)
        *lpiResult = found & tests;
    if (found & IS_TEXT_UNICODE_REVERSE_SIGNATURE)
        return FALSE;
    if (found & IS_TEXT_UNICODE_SIGNATURE)
        return TRUE;
    if (found & IS_TEXT_UNICODE_ILLEGAL_CHARS)
        return FALSE;
    return (found & (IS_TEXT_UNICODE_ASCII16 | IS_TEXT_UNICODE_STATISTICS)) != 0;
}

/* ------------------------------------------------------------------ shutdown */
static HANDLE abort_event;
static volatile LONG shutdown_pending;
static DWORD shutdown_mode, shutdown_delay;

static DWORD WINAPI shutdown_timer(LPVOID arg)
{
    DWORD r = WaitForSingleObject(abort_event, shutdown_delay * 1000);
    if (r == WAIT_TIMEOUT) {
        OutputDebugStringA("InitiateSystemShutdown: time is up, shutting down");
        SYSCALL(SYS_SHUTDOWN, shutdown_mode);
    }
    OutputDebugStringA("InitiateSystemShutdown: aborted");
    shutdown_pending = 0;
    return 0;
}

static BOOL local_machine(LPCSTR m)
{
    if (!m || !*m)
        return TRUE;
    while (*m == '\\')
        m++;
    char me[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD n = sizeof me;
    return GetComputerNameA(me, &n) && !adv_stricmp(me, m);
}

BOOL WINAPI InitiateSystemShutdownExA(LPSTR lpMachineName, LPSTR lpMessage, DWORD dwTimeout, BOOL bForceAppsClosed,
                                      BOOL bRebootAfterShutdown, DWORD dwReason)
{
    if (!local_machine(lpMachineName)) {
        SetLastError(ERROR_BAD_NETPATH_);
        return FALSE;
    }
    if (shutdown_pending) {
        SetLastError(ERROR_SHUTDOWN_IN_PROGRESS_);
        return FALSE;
    }
    char line[300];
    rtl_snprintf(line, sizeof line, "InitiateSystemShutdown: %s in %u s%s%s", bRebootAfterShutdown ? "restart" : "power off",
                 dwTimeout, lpMessage ? ": " : "", lpMessage ? lpMessage : "");
    OutputDebugStringA(line);
    shutdown_mode = bRebootAfterShutdown ? 1 : 2;
    if (!dwTimeout) {
        SYSCALL(SYS_SHUTDOWN, shutdown_mode);
        return TRUE;
    }
    if (!abort_event)
        abort_event = CreateEventA(NULL, FALSE, FALSE, NULL);
    else
        ResetEvent(abort_event);
    shutdown_delay = dwTimeout;
    shutdown_pending = 1;
    HANDLE t = CreateThread(NULL, 0, shutdown_timer, NULL, 0, NULL);
    if (!t) {
        shutdown_pending = 0;
        return FALSE;
    }
    CloseHandle(t);
    return TRUE;
}

BOOL WINAPI InitiateSystemShutdownA(LPSTR lpMachineName, LPSTR lpMessage, DWORD dwTimeout, BOOL bForceAppsClosed,
                                    BOOL bRebootAfterShutdown)
{
    return InitiateSystemShutdownExA(lpMachineName, lpMessage, dwTimeout, bForceAppsClosed, bRebootAfterShutdown, 0);
}

BOOL WINAPI InitiateSystemShutdownExW(LPWSTR lpMachineName, LPWSTR lpMessage, DWORD dwTimeout, BOOL bForceAppsClosed,
                                      BOOL bRebootAfterShutdown, DWORD dwReason)
{
    char *m = adv_w2a(lpMachineName), *msg = adv_w2a(lpMessage);
    BOOL ok = InitiateSystemShutdownExA(m, msg, dwTimeout, bForceAppsClosed, bRebootAfterShutdown, dwReason);
    adv_free(m);
    adv_free(msg);
    return ok;
}

BOOL WINAPI InitiateSystemShutdownW(LPWSTR lpMachineName, LPWSTR lpMessage, DWORD dwTimeout, BOOL bForceAppsClosed,
                                    BOOL bRebootAfterShutdown)
{
    return InitiateSystemShutdownExW(lpMachineName, lpMessage, dwTimeout, bForceAppsClosed, bRebootAfterShutdown, 0);
}

BOOL WINAPI AbortSystemShutdownA(LPSTR lpMachineName)
{
    if (!local_machine(lpMachineName)) {
        SetLastError(ERROR_BAD_NETPATH_);
        return FALSE;
    }
    if (!shutdown_pending || !abort_event) {
        SetLastError(ERROR_NO_SHUTDOWN_IN_PROGRESS_);
        return FALSE;
    }
    SetEvent(abort_event);
    return TRUE;
}

BOOL WINAPI AbortSystemShutdownW(LPWSTR lpMachineName)
{
    char *m = adv_w2a(lpMachineName);
    BOOL ok = AbortSystemShutdownA(m);
    adv_free(m);
    return ok;
}
