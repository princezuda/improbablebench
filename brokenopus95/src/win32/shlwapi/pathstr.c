/* SHLWAPI.DLL: path and string functions (the shared bodies are in shl_t.h). */
#include <windows.h>
#include <stdarg.h>
#include "shl_inst.h"

LPSTR WINAPI StrFormatByteSizeA(DWORD v, LPSTR buf, UINT n) { return StrFormatByteSize64A(v, buf, n); }
LPWSTR WINAPI StrFormatByteSizeW(LONGLONG v, LPWSTR buf, UINT n) { return StrFormatByteSize64W(v, buf, n); }

int __cdecl wnsprintfA(LPSTR out, int n, LPCSTR fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = wvnsprintfA(out, n, fmt, ap);
    va_end(ap);
    return r;
}
int __cdecl wnsprintfW(LPWSTR out, int n, LPCWSTR fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = wvnsprintfW(out, n, fmt, ap);
    va_end(ap);
    return r;
}

/* PathCompactPath fits the path into dx pixels of the DC's font */
BOOL WINAPI PathCompactPathA(HDC dc, LPSTR p, UINT dx)
{
    SIZE sz;
    HDC own = NULL;
    if (!p)
        return FALSE;
    if (!dc)
        dc = own = GetDC(NULL);
    int n = lstrlenA(p);
    typedef BOOL(WINAPI * GTE)(HDC, LPCSTR, int, LPSIZE);
    GTE gte = (GTE)GetProcAddress(GetModuleHandleA("GDI32.DLL"), "GetTextExtentPoint32A");
    if (gte && gte(dc, p, n, &sz) && (UINT)sz.cx > dx) {
        char tmp[MAX_PATH];
        lstrcpynA(tmp, p, MAX_PATH);
        for (int max = n; max > 4; max--) {
            PathCompactPathExA(tmp, p, max, 0);
            if (gte(dc, tmp, lstrlenA(tmp), &sz) && (UINT)sz.cx <= dx)
                break;
        }
        lstrcpyA(p, tmp);
    }
    if (own)
        ReleaseDC(NULL, own);
    return TRUE;
}
BOOL WINAPI PathCompactPathW(HDC dc, LPWSTR p, UINT dx)
{
    char a[MAX_PATH];
    if (!p)
        return FALSE;
    WideCharToMultiByte(CP_ACP, 0, p, -1, a, MAX_PATH, NULL, NULL);
    PathCompactPathA(dc, a, dx);
    MultiByteToWideChar(CP_ACP, 0, a, -1, p, MAX_PATH);
    return TRUE;
}
void WINAPI PathSetDlgItemPathA(HWND dlg, int id, LPCSTR p)
{
    HWND c = GetDlgItem(dlg, id);
    if (!c)
        return;
    char tmp[MAX_PATH];
    RECT r;
    lstrcpynA(tmp, p ? p : "", MAX_PATH);
    GetClientRect(c, &r);
    HDC dc = GetDC(c);
    PathCompactPathA(dc, tmp, r.right);
    ReleaseDC(c, dc);
    SetWindowTextA(c, tmp);
}
void WINAPI PathSetDlgItemPathW(HWND dlg, int id, LPCWSTR p)
{
    char a[MAX_PATH];
    WideCharToMultiByte(CP_ACP, 0, p ? p : L"", -1, a, MAX_PATH, NULL, NULL);
    PathSetDlgItemPathA(dlg, id, a);
}

/* "C:\INFINITY\x" -> "%WINDIR%\x" etc. */
BOOL WINAPI PathUnExpandEnvStringsA(LPCSTR p, LPSTR out, UINT n)
{
    static const char *vars[] = { "ALLUSERSPROFILE", "APPDATA", "USERPROFILE", "ProgramFiles", "SystemRoot", "WINDIR", 0 };
    int best = 0;
    char bestname[32], val[MAX_PATH];
    for (int i = 0; vars[i]; i++) {
        DWORD l = GetEnvironmentVariableA(vars[i], val, sizeof val);
        if (l && l < sizeof val && (int)l > best && !StrCmpNIA(p, val, l) && (!p[l] || p[l] == '\\')) {
            best = l;
            lstrcpyA(bestname, vars[i]);
        }
    }
    if (!best)
        return FALSE;
    wnsprintfA(out, n, "%%%s%%%s", bestname, p + best);
    return TRUE;
}
BOOL WINAPI PathUnExpandEnvStringsW(LPCWSTR p, LPWSTR out, UINT n)
{
    char a[MAX_PATH], b[MAX_PATH];
    WideCharToMultiByte(CP_ACP, 0, p, -1, a, MAX_PATH, NULL, NULL);
    if (!PathUnExpandEnvStringsA(a, b, MAX_PATH))
        return FALSE;
    MultiByteToWideChar(CP_ACP, 0, b, -1, out, n);
    return TRUE;
}
void WINAPI PathUndecorateA(LPSTR p)
{
    /* "file[1].txt" -> "file.txt" */
    LPSTR e = PathFindExtensionA(p);
    if (e > p && e[-1] == ']') {
        LPSTR b = e - 1;
        while (b > p && *b != '[')
            b--;
        if (*b == '[')
            lstrcpyA(b, e);
    }
}
void WINAPI PathUndecorateW(LPWSTR p)
{
    LPWSTR e = PathFindExtensionW(p);
    if (e > p && e[-1] == ']') {
        LPWSTR b = e - 1;
        while (b > p && *b != '[')
            b--;
        if (*b == '[')
            lstrcpyW(b, e);
    }
}

/* SHStrDup always returns a Unicode copy in task memory; OLE32's task
 * allocator is the process heap, so CoTaskMemFree releases it. */
HRESULT WINAPI SHStrDupA(LPCSTR s, WCHAR **out)
{
    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    if (!s)
        return E_INVALIDARG;
    int n = MultiByteToWideChar(CP_ACP, 0, s, -1, NULL, 0);
    WCHAR *w = HeapAlloc(GetProcessHeap(), 0, (n ? n : 1) * 2);
    if (!w)
        return E_OUTOFMEMORY;
    w[0] = 0;
    MultiByteToWideChar(CP_ACP, 0, s, -1, w, n);
    *out = w;
    return S_OK;
}
HRESULT WINAPI SHStrDupW(LPCWSTR s, WCHAR **out)
{
    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    if (!s)
        return E_INVALIDARG;
    int n = lstrlenW(s) + 1;
    WCHAR *w = HeapAlloc(GetProcessHeap(), 0, n * 2);
    if (!w)
        return E_OUTOFMEMORY;
    lstrcpyW(w, s);
    *out = w;
    return S_OK;
}
