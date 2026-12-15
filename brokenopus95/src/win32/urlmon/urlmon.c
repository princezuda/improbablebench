/* URLMON.DLL: URL monikers are not provided. Downloads fail cleanly with
 * INET_E_DOWNLOAD_FAILURE so programs fall back to their own paths, and the
 * small query helpers give plain answers. */
/* lean: <objbase.h> would bring in <urlmon.h>, whose prototypes use interface types */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define CLASS_E_CLASSNOTAVAILABLE_ ((HRESULT)0x80040111L)

#define INET_E_DOWNLOAD_FAILURE_ ((HRESULT)0x800C0008L)
#define INET_E_UNKNOWN_PROTOCOL_ ((HRESULT)0x800C000DL)
#define E_NOTIMPL_ ((HRESULT)0x80004001L)

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r) { return TRUE; }

HRESULT WINAPI URLDownloadToFileA(void *caller, LPCSTR url, LPCSTR file, DWORD res, void *cb)
{
    return INET_E_DOWNLOAD_FAILURE_;
}
HRESULT WINAPI URLDownloadToFileW(void *caller, LPCWSTR url, LPCWSTR file, DWORD res, void *cb)
{
    return INET_E_DOWNLOAD_FAILURE_;
}
HRESULT WINAPI URLDownloadToCacheFileA(void *caller, LPCSTR url, LPSTR file, DWORD n, DWORD res, void *cb)
{
    return INET_E_DOWNLOAD_FAILURE_;
}
HRESULT WINAPI URLDownloadToCacheFileW(void *caller, LPCWSTR url, LPWSTR file, DWORD n, DWORD res, void *cb)
{
    return INET_E_DOWNLOAD_FAILURE_;
}
HRESULT WINAPI URLOpenStreamA(void *caller, LPCSTR url, DWORD res, void *cb) { return INET_E_DOWNLOAD_FAILURE_; }
HRESULT WINAPI URLOpenStreamW(void *caller, LPCWSTR url, DWORD res, void *cb) { return INET_E_DOWNLOAD_FAILURE_; }
HRESULT WINAPI URLOpenBlockingStreamA(void *caller, LPCSTR url, void **out, DWORD res, void *cb)
{
    if (out)
        *out = NULL;
    return INET_E_DOWNLOAD_FAILURE_;
}
HRESULT WINAPI URLOpenBlockingStreamW(void *caller, LPCWSTR url, void **out, DWORD res, void *cb)
{
    if (out)
        *out = NULL;
    return INET_E_DOWNLOAD_FAILURE_;
}
HRESULT WINAPI URLOpenPullStreamA(void *caller, LPCSTR url, DWORD res, void *cb) { return INET_E_DOWNLOAD_FAILURE_; }
HRESULT WINAPI CreateURLMoniker(void *ctx, LPCWSTR url, void **out)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL_;
}
HRESULT WINAPI CreateURLMonikerEx(void *ctx, LPCWSTR url, void **out, DWORD flags)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL_;
}
HRESULT WINAPI CreateAsyncBindCtx(DWORD res, void *cb, void *en, void **out)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL_;
}
HRESULT WINAPI RegisterBindStatusCallback(void *bc, void *cb, void **prev, DWORD res)
{
    if (prev)
        *prev = NULL;
    return S_OK;
}
HRESULT WINAPI RevokeBindStatusCallback(void *bc, void *cb) { return S_OK; }

/* a URL is valid when it has a scheme of two or more letters */
HRESULT WINAPI IsValidURL(void *bc, LPCWSTR url, DWORD res)
{
    int i = 0;
    if (!url)
        return E_INVALIDARG;
    while ((url[i] >= 'a' && url[i] <= 'z') || (url[i] >= 'A' && url[i] <= 'Z'))
        i++;
    return i > 1 && url[i] == ':' ? S_OK : S_FALSE;
}

HRESULT WINAPI ObtainUserAgentString(DWORD opt, LPSTR out, DWORD *n)
{
    static const char ua[] = "Mozilla/4.0 (compatible; MSIE 4.01; Infinity 95)";
    if (!out || !n)
        return E_INVALIDARG;
    if (*n < sizeof ua) {
        *n = sizeof ua;
        return E_OUTOFMEMORY;
    }
    lstrcpyA(out, ua);
    *n = sizeof ua;
    return S_OK;
}

HRESULT WINAPI FindMimeFromData(void *bc, LPCWSTR url, void *buf, DWORD n, LPCWSTR proposed, DWORD flags, LPWSTR *out,
                                DWORD res)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL_;
}
HRESULT WINAPI CoInternetParseUrl(LPCWSTR url, DWORD action, DWORD flags, LPWSTR out, DWORD n, DWORD *used, DWORD res)
{
    return INET_E_UNKNOWN_PROTOCOL_;
}
HRESULT WINAPI CoInternetGetSession(DWORD mode, void **out, DWORD res)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL_;
}
HRESULT WINAPI CoInternetCreateSecurityManager(void *sp, void **out, DWORD res)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL_;
}
HRESULT WINAPI HlinkNavigateString(void *target, LPCWSTR url)
{
    typedef HINSTANCE(WINAPI * SE)(HWND, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, INT);
    HMODULE sh = LoadLibraryA("SHELL32.DLL");
    SE f = sh ? (SE)GetProcAddress(sh, "ShellExecuteW") : NULL;
    if (!f || !url)
        return E_FAIL;
    return (ULONG_PTR)f(NULL, NULL, url, NULL, NULL, SW_SHOWNORMAL) > 32 ? S_OK : E_FAIL;
}
HRESULT WINAPI HlinkSimpleNavigateToString(LPCWSTR target, LPCWSTR loc, LPCWSTR frame, void *u, void *bc,
                                           void *cb, DWORD flags, DWORD res)
{
    return HlinkNavigateString(u, target);
}
HRESULT WINAPI DllCanUnloadNow(void) { return S_FALSE; }
HRESULT WINAPI DllGetClassObject(const void *c, const void *r, void **out)
{
    if (out)
        *out = NULL;
    return CLASS_E_CLASSNOTAVAILABLE_;
}
HRESULT WINAPI DllRegisterServer(void) { return S_OK; }
