/* SHELL32.DLL: entry point, the shell task allocator, class objects and
 * small shared helpers. */
#define LATEREG_IMPLEMENT
#include "sh.h"
#include <stdarg.h>

HINSTANCE sh_inst;

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r)
{
    if (reason == DLL_PROCESS_ATTACH)
        sh_inst = h;
    return TRUE;
}

int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);

void sh_log(const char *fmt, ...)
{
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    rtl_vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    OutputDebugStringA(b);
}

int sh_fmt(char *out, int n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = rtl_vsnprintf(out, n, fmt, ap);
    va_end(ap);
    return r;
}

char *sh_w2a(LPCWSTR w, char *buf, int n)
{
    if (!w)
        return NULL;
    if ((ULONG_PTR)w < 0x10000)
        return (char *)w;
    if (!WideCharToMultiByte(CP_ACP, 0, w, -1, buf, n, NULL, NULL) && n)
        buf[n - 1] = 0;
    return buf;
}

void sh_a2w(LPCSTR a, LPWSTR w, int n)
{
    if (!n)
        return;
    if (!a) {
        w[0] = 0;
        return;
    }
    if (!MultiByteToWideChar(CP_ACP, 0, a, -1, w, n))
        w[n - 1] = 0;
}

void *sh_alloc(DWORD n) { return HeapAlloc(GetProcessHeap(), 0, n ? n : 1); }
void *sh_zalloc(DWORD n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1); }
void sh_free(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}

char *sh_w2a_alloc(LPCWSTR w)
{
    if (!w)
        return NULL;
    int n = WideCharToMultiByte(CP_ACP, 0, w, -1, NULL, 0, NULL, NULL);
    char *a = sh_alloc(n + 1);
    if (a) {
        a[0] = 0;
        WideCharToMultiByte(CP_ACP, 0, w, -1, a, n + 1, NULL, NULL);
    }
    return a;
}

/* ------------------------------------------------------------------ IMalloc
 * The shell allocator and OLE32's task allocator are both the process heap,
 * so a PIDL may be freed with SHFree, IMalloc::Free, ILFree or CoTaskMemFree. */
static HRESULT WINAPI ma_qi(IMalloc *m, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IMalloc)) {
        *out = m;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI ma_addref(IMalloc *m) { return 2; }
static ULONG WINAPI ma_release(IMalloc *m) { return 1; }
static void *WINAPI ma_alloc(IMalloc *m, SIZE_T n) { return HeapAlloc(GetProcessHeap(), 0, n); }
static void *WINAPI ma_realloc(IMalloc *m, void *p, SIZE_T n)
{
    if (!p)
        return HeapAlloc(GetProcessHeap(), 0, n);
    if (!n) {
        HeapFree(GetProcessHeap(), 0, p);
        return NULL;
    }
    return HeapReAlloc(GetProcessHeap(), 0, p, n);
}
static void WINAPI ma_free(IMalloc *m, void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}
static SIZE_T WINAPI ma_getsize(IMalloc *m, void *p) { return p ? HeapSize(GetProcessHeap(), 0, p) : (SIZE_T)-1; }
static int WINAPI ma_didalloc(IMalloc *m, void *p) { return p ? -1 : 0; }
static void WINAPI ma_minimize(IMalloc *m) {}

static IMallocVtbl ma_vtbl = { ma_qi, ma_addref, ma_release, ma_alloc, ma_realloc, ma_free, ma_getsize, ma_didalloc,
                               ma_minimize };
IMalloc sh_malloc = { &ma_vtbl };

HRESULT WINAPI SHGetMalloc(LPMALLOC *out)
{
    if (!out)
        return E_INVALIDARG;
    *out = &sh_malloc;
    return S_OK;
}
LPVOID WINAPI SHAlloc(SIZE_T n) { return HeapAlloc(GetProcessHeap(), 0, n); }
void WINAPI SHFree(LPVOID p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}

/* ------------------------------------------------------------------ class objects */
typedef struct {
    IClassFactory cf;
    HRESULT (*create)(REFIID, void **);
} FACTORY;

static HRESULT WINAPI cf_qi(IClassFactory *f, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IClassFactory)) {
        *out = f;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI cf_addref(IClassFactory *f) { return 2; }
static ULONG WINAPI cf_release(IClassFactory *f) { return 1; }
static HRESULT WINAPI cf_create(IClassFactory *f, IUnknown *outer, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    return ((FACTORY *)f)->create(riid, out);
}
static HRESULT WINAPI cf_lock(IClassFactory *f, BOOL lock) { return S_OK; }
static IClassFactoryVtbl cf_vtbl = { cf_qi, cf_addref, cf_release, cf_create, cf_lock };

static HRESULT create_desktop(REFIID riid, void **out) { return desktop_folder_create(NULL, riid, out); }

static FACTORY link_factory = { { &cf_vtbl }, shelllink_create };
static FACTORY desktop_factory = { { &cf_vtbl }, create_desktop };

static const GUID clsid_shelllink = { 0x00021401, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
static const GUID clsid_desktop = { 0x00021400, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    FACTORY *f = NULL;
    if (IsEqualGUID(clsid, &clsid_shelllink))
        f = &link_factory;
    else if (IsEqualGUID(clsid, &clsid_desktop))
        f = &desktop_factory;
    if (!f)
        return CLASS_E_CLASSNOTAVAILABLE;
    return cf_qi(&f->cf, riid, out);
}

HRESULT WINAPI DllCanUnloadNow(void) { return S_FALSE; }

typedef struct {
    DWORD cbSize, dwMajorVersion, dwMinorVersion, dwBuildNumber, dwPlatformID;
} INF_DLLVERSIONINFO;

HRESULT WINAPI DllGetVersion(INF_DLLVERSIONINFO *v)
{
    if (!v || v->cbSize < sizeof *v)
        return E_INVALIDARG;
    v->dwMajorVersion = 4;
    v->dwMinorVersion = 0;
    v->dwBuildNumber = 950;
    v->dwPlatformID = 1;
    return S_OK;
}

HRESULT WINAPI DllRegisterServer(void) { return S_OK; }
HRESULT WINAPI DllUnregisterServer(void) { return S_OK; }
HRESULT WINAPI DllInstall(BOOL install, LPCWSTR cmd) { return S_OK; }
