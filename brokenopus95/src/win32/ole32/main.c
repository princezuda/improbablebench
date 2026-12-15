/* OLE32.DLL: entry point, per-thread state, the task allocator and GUIDs. */
#define LATEREG_IMPLEMENT
#include "ole.h"
#include <stdarg.h>
#define INF_WANT_GUID_NULL
#include "../shell32/iids.inc"

HINSTANCE ole_inst;
static DWORD tls_slot = TLS_OUT_OF_INDEXES;

int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r)
{
    if (reason == DLL_PROCESS_ATTACH) {
        ole_inst = h;
        tls_slot = TlsAlloc();
    } else if (reason == DLL_THREAD_DETACH && tls_slot != TLS_OUT_OF_INDEXES) {
        THREADSTATE *t = TlsGetValue(tls_slot);
        if (t) {
            if (t->error)
                t->error->lpVtbl->Release(t->error);
            HeapFree(GetProcessHeap(), 0, t);
            TlsSetValue(tls_slot, NULL);
        }
    }
    return TRUE;
}

THREADSTATE *ole_thread(void)
{
    if (tls_slot == TLS_OUT_OF_INDEXES)
        tls_slot = TlsAlloc();
    THREADSTATE *t = TlsGetValue(tls_slot);
    if (!t) {
        t = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *t);
        TlsSetValue(tls_slot, t);
    }
    return t;
}

void ole_log(const char *fmt, ...)
{
    char b[400];
    va_list ap;
    va_start(ap, fmt);
    rtl_vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    OutputDebugStringA(b);
}

int ole_fmt(char *out, int n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = rtl_vsnprintf(out, n, fmt, ap);
    va_end(ap);
    return r;
}

void *ole_alloc(SIZE_T n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1); }
void ole_free(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}

/* ------------------------------------------------------------------ task allocator
 * The process heap, shared with SHELL32's allocator and OLEAUT32's BSTRs. */
static IMallocSpy *spy;

static HRESULT WINAPI m_qi(IMalloc *m, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IMalloc)) {
        *out = m;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI m_addref(IMalloc *m) { return 2; }
static ULONG WINAPI m_release(IMalloc *m) { return 1; }
static void *WINAPI m_alloc(IMalloc *m, SIZE_T n) { return HeapAlloc(GetProcessHeap(), 0, n); }
static void *WINAPI m_realloc(IMalloc *m, void *p, SIZE_T n)
{
    if (!p)
        return HeapAlloc(GetProcessHeap(), 0, n);
    if (!n) {
        HeapFree(GetProcessHeap(), 0, p);
        return NULL;
    }
    return HeapReAlloc(GetProcessHeap(), 0, p, n);
}
static void WINAPI m_free(IMalloc *m, void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}
static SIZE_T WINAPI m_getsize(IMalloc *m, void *p) { return p ? HeapSize(GetProcessHeap(), 0, p) : (SIZE_T)-1; }
static int WINAPI m_didalloc(IMalloc *m, void *p) { return p ? 1 : -1; }
static void WINAPI m_minimize(IMalloc *m) {}
static IMallocVtbl m_vtbl = { m_qi, m_addref, m_release, m_alloc, m_realloc, m_free, m_getsize, m_didalloc, m_minimize };
IMalloc ole_malloc = { &m_vtbl };

HRESULT WINAPI CoGetMalloc(DWORD ctx, LPMALLOC *out)
{
    if (!out)
        return E_INVALIDARG;
    if (ctx != MEMCTX_TASK && ctx != MEMCTX_SHARED) {
        *out = NULL;
        return E_INVALIDARG;
    }
    *out = &ole_malloc;
    return S_OK;
}
LPVOID WINAPI CoTaskMemAlloc(SIZE_T n) { return HeapAlloc(GetProcessHeap(), 0, n ? n : 1); }
LPVOID WINAPI CoTaskMemRealloc(LPVOID p, SIZE_T n) { return m_realloc(&ole_malloc, p, n); }
void WINAPI CoTaskMemFree(LPVOID p) { m_free(&ole_malloc, p); }
HRESULT WINAPI CoRegisterMallocSpy(LPMALLOCSPY s)
{
    if (spy)
        return CO_E_OBJISREG;
    spy = s;
    return S_OK;
}
HRESULT WINAPI CoRevokeMallocSpy(void)
{
    if (!spy)
        return CO_E_OBJNOTREG;
    spy = NULL;
    return S_OK;
}

/* ------------------------------------------------------------------ GUIDs */
static const char hexd[] = "0123456789ABCDEF";

int guid_to_ansi(REFGUID g, char *out)
{
    return ole_fmt(out, 39, "{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", (unsigned)g->Data1, g->Data2,
                   g->Data3, g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3], g->Data4[4], g->Data4[5], g->Data4[6],
                   g->Data4[7]);
}

static int hexv(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static BOOL parse_hex(const char *s, int n, DWORD *out)
{
    DWORD v = 0;
    for (int i = 0; i < n; i++) {
        int d = hexv(s[i]);
        if (d < 0)
            return FALSE;
        v = v * 16 + d;
    }
    *out = v;
    return TRUE;
}

/* exactly "{XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX}" */
BOOL guid_from_ansi(const char *s, GUID *g)
{
    DWORD v;
    if (!s || lstrlenA(s) != 38 || s[0] != '{' || s[9] != '-' || s[14] != '-' || s[19] != '-' || s[24] != '-' ||
        s[37] != '}')
        return FALSE;
    if (!parse_hex(s + 1, 8, &v))
        return FALSE;
    g->Data1 = v;
    if (!parse_hex(s + 10, 4, &v))
        return FALSE;
    g->Data2 = (WORD)v;
    if (!parse_hex(s + 15, 4, &v))
        return FALSE;
    g->Data3 = (WORD)v;
    for (int i = 0; i < 2; i++) {
        if (!parse_hex(s + 20 + i * 2, 2, &v))
            return FALSE;
        g->Data4[i] = (BYTE)v;
    }
    for (int i = 0; i < 6; i++) {
        if (!parse_hex(s + 25 + i * 2, 2, &v))
            return FALSE;
        g->Data4[2 + i] = (BYTE)v;
    }
    return TRUE;
}

INT WINAPI StringFromGUID2(REFGUID g, LPOLESTR out, INT cch)
{
    char a[40];
    if (!g || !out || cch < 39)
        return 0;
    guid_to_ansi(g, a);
    for (int i = 0; i < 39; i++)
        out[i] = (WCHAR)(BYTE)a[i];
    return 39;
}

HRESULT WINAPI StringFromCLSID(REFCLSID g, LPOLESTR *out)
{
    if (!out)
        return E_INVALIDARG;
    *out = CoTaskMemAlloc(39 * sizeof(WCHAR));
    if (!*out)
        return E_OUTOFMEMORY;
    StringFromGUID2(g, *out, 39);
    return S_OK;
}
HRESULT WINAPI StringFromIID(REFIID g, LPOLESTR *out) { return StringFromCLSID(g, out); }

static void w2a(LPCOLESTR w, char *a, int n)
{
    int i = 0;
    for (; w[i] && i < n - 1; i++)
        a[i] = w[i] < 128 ? (char)w[i] : '?';
    a[i] = 0;
}

HRESULT WINAPI CLSIDFromProgID(LPCOLESTR progid, LPCLSID out)
{
    char a[256], key[300], val[64];
    if (!progid || !out)
        return E_INVALIDARG;
    WideCharToMultiByte(CP_ACP, 0, progid, -1, a, sizeof a, NULL, NULL);
    ole_fmt(key, sizeof key, "%s\\CLSID", a);
    if (!lr_get_string(HKEY_CLASSES_ROOT, key, NULL, val, sizeof val) || !guid_from_ansi(val, out)) {
        memset(out, 0, sizeof *out);
        return CO_E_CLASSSTRING;
    }
    return S_OK;
}
HRESULT WINAPI CLSIDFromProgIDEx(LPCOLESTR progid, LPCLSID out) { return CLSIDFromProgID(progid, out); }

HRESULT WINAPI CLSIDFromString(LPCOLESTR s, LPCLSID out)
{
    char a[64];
    if (!out)
        return E_INVALIDARG;
    if (!s || !*s) {
        memset(out, 0, sizeof *out);
        return S_OK;
    }
    if (s[0] == '{' && lstrlenW(s) == 38) {
        w2a(s, a, sizeof a);
        if (guid_from_ansi(a, out))
            return S_OK;
        memset(out, 0, sizeof *out);
        return CO_E_CLASSSTRING;
    }
    /* not a GUID: a ProgID */
    return CLSIDFromProgID(s, out) == S_OK ? S_OK : CO_E_CLASSSTRING;
}

HRESULT WINAPI IIDFromString(LPCOLESTR s, LPIID out)
{
    char a[64];
    if (!out)
        return E_INVALIDARG;
    if (!s) {
        memset(out, 0, sizeof *out);
        return S_OK;
    }
    if (lstrlenW(s) != 38)
        return CO_E_IIDSTRING;
    w2a(s, a, sizeof a);
    if (!guid_from_ansi(a, out)) {
        memset(out, 0, sizeof *out);
        return CO_E_IIDSTRING;
    }
    return S_OK;
}

HRESULT WINAPI ProgIDFromCLSID(REFCLSID clsid, LPOLESTR *out)
{
    char g[40], key[64], val[256];
    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    guid_to_ansi(clsid, g);
    ole_fmt(key, sizeof key, "CLSID\\%s\\ProgID", g);
    if (!lr_get_string(HKEY_CLASSES_ROOT, key, NULL, val, sizeof val) || !val[0])
        return REGDB_E_CLASSNOTREG;
    int n = MultiByteToWideChar(CP_ACP, 0, val, -1, NULL, 0);
    *out = CoTaskMemAlloc(n * sizeof(WCHAR));
    if (!*out)
        return E_OUTOFMEMORY;
    MultiByteToWideChar(CP_ACP, 0, val, -1, *out, n);
    return S_OK;
}

/* version 4 (random) GUIDs from a generator seeded with timing noise */
static unsigned long long rng_state;

static unsigned long long rng_next(void)
{
    if (!rng_state) {
        LARGE_INTEGER q;
        unsigned lo, hi;
        QueryPerformanceCounter(&q);
        __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
        rng_state = ((unsigned long long)hi << 32 | lo) ^ ((unsigned long long)q.LowPart << 17) ^
                    ((unsigned long long)GetTickCount() << 40) ^ GetCurrentProcessId() * 0x9E3779B97F4A7C15ull ^
                    (ULONG_PTR)&q;
        if (!rng_state)
            rng_state = 0x243F6A8885A308D3ull;
    }
    unsigned lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    rng_state ^= lo;
    /* xorshift64* */
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return rng_state * 0x2545F4914F6CDD1Dull;
}

HRESULT WINAPI CoCreateGuid(GUID *g)
{
    if (!g)
        return E_INVALIDARG;
    unsigned long long a = rng_next(), b = rng_next();
    memcpy(g, &a, 8);
    memcpy((BYTE *)g + 8, &b, 8);
    g->Data3 = (g->Data3 & 0x0FFF) | 0x4000;
    g->Data4[0] = (g->Data4[0] & 0x3F) | 0x80;
    return S_OK;
}

#undef IsEqualGUID
BOOL WINAPI IsEqualGUID(REFGUID a, REFGUID b) { return !memcmp(a, b, sizeof(GUID)); }
