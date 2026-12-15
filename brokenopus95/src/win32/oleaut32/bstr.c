/* OLEAUT32.DLL: entry point and BSTRs.
 * A BSTR points just past a 32-bit byte length and is followed by a NUL
 * WCHAR; the block comes from the task allocator (the process heap), so
 * SysFreeString and CoTaskMemFree agree on it. */
#include "oleaut.h"
#include <stdarg.h>
#define INF_WANT_GUID_NULL
#include "../shell32/iids.inc"

int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r) { return TRUE; }

void oa_log(const char *fmt, ...)
{
    char b[400];
    va_list ap;
    va_start(ap, fmt);
    rtl_vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    OutputDebugStringA(b);
}

int oa_fmt(char *out, int n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = rtl_vsnprintf(out, n, fmt, ap);
    va_end(ap);
    return r;
}

static BSTR bstr_alloc(UINT bytes)
{
    /* length prefix + data + NUL WCHAR (+1 so an odd byte length still ends in a full NUL) */
    BYTE *p = CoTaskMemAlloc(4 + bytes + 3);
    if (!p)
        return NULL;
    *(DWORD *)p = bytes;
    p[4 + bytes] = p[4 + bytes + 1] = p[4 + bytes + 2] = 0;
    return (BSTR)(p + 4);
}

BSTR WINAPI SysAllocStringLen(const OLECHAR *s, UINT len)
{
    if (len >= 0x7FFFFFF0u / 2)
        return NULL;
    BSTR b = bstr_alloc(len * 2);
    if (!b)
        return NULL;
    if (s)
        memcpy(b, s, len * 2);
    else
        memset(b, 0, len * 2);
    return b;
}

BSTR WINAPI SysAllocString(const OLECHAR *s)
{
    if (!s)
        return NULL;
    return SysAllocStringLen(s, lstrlenW(s));
}

BSTR WINAPI SysAllocStringByteLen(LPCSTR s, UINT len)
{
    if (len >= 0x7FFFFFF0u)
        return NULL;
    BSTR b = bstr_alloc(len);
    if (!b)
        return NULL;
    if (s)
        memcpy(b, s, len);
    else
        memset(b, 0, len);
    return b;
}

void WINAPI SysFreeString(BSTR b)
{
    if (b)
        CoTaskMemFree((BYTE *)b - 4);
}

UINT WINAPI SysStringLen(BSTR b) { return b ? *((DWORD *)b - 1) / 2 : 0; }
UINT WINAPI SysStringByteLen(BSTR b) { return b ? *((DWORD *)b - 1) : 0; }

INT WINAPI SysReAllocStringLen(BSTR *pb, const OLECHAR *s, UINT len)
{
    if (!pb)
        return FALSE;
    /* s may point into the old string, so build the new one first */
    BSTR n = SysAllocStringLen(s, len);
    if (!n && (s || len))
        return FALSE;
    SysFreeString(*pb);
    *pb = n;
    return TRUE;
}

INT WINAPI SysReAllocString(BSTR *pb, const OLECHAR *s)
{
    if (!pb)
        return FALSE;
    if (!s) {
        SysFreeString(*pb);
        *pb = NULL;
        return TRUE;
    }
    return SysReAllocStringLen(pb, s, lstrlenW(s));
}

BSTR oa_bstr_from_ansi(const char *s)
{
    int n = MultiByteToWideChar(CP_ACP, 0, s, -1, NULL, 0);
    BSTR b = SysAllocStringLen(NULL, n ? n - 1 : 0);
    if (b && n)
        MultiByteToWideChar(CP_ACP, 0, s, -1, b, n);
    return b;
}

int oa_w2a(const WCHAR *w, char *a, int n)
{
    int i = 0;
    if (w)
        for (; w[i] && i < n - 1; i++)
            a[i] = w[i] < 128 ? (char)w[i] : (w[i] == 0xA0 ? ' ' : '?');
    a[i] = 0;
    return i;
}

HRESULT WINAPI VarBstrCat(BSTR a, BSTR b, BSTR *out)
{
    if (!out)
        return E_INVALIDARG;
    UINT la = SysStringByteLen(a), lb = SysStringByteLen(b);
    BSTR r = SysAllocStringByteLen(NULL, la + lb);
    if (!r)
        return E_OUTOFMEMORY;
    if (la)
        memcpy(r, a, la);
    if (lb)
        memcpy((BYTE *)r + la, b, lb);
    *out = r;
    return S_OK;
}

/* VARCMP_LT 0, VARCMP_EQ 1, VARCMP_GT 2 */
HRESULT WINAPI VarBstrCmp(BSTR a, BSTR b, LCID lcid, ULONG flags)
{
    UINT la = SysStringLen(a), lb = SysStringLen(b);
    if (!la || !lb) {
        if (!la && !lb)
            return VARCMP_EQ;
        return la ? VARCMP_GT : VARCMP_LT;
    }
    int r = CompareStringW(lcid ? lcid : LOCALE_USER_DEFAULT, flags & ~0x30000000, a, la, b, lb);
    if (!r) {
        /* locale compare unavailable: ordinal */
        UINT n = la < lb ? la : lb;
        for (UINT i = 0; i < n; i++) {
            WCHAR x = a[i], y = b[i];
            if (flags & NORM_IGNORECASE) {
                if (x >= 'a' && x <= 'z')
                    x -= 32;
                if (y >= 'a' && y <= 'z')
                    y -= 32;
            }
            if (x != y)
                return x < y ? VARCMP_LT : VARCMP_GT;
        }
        return la == lb ? VARCMP_EQ : la < lb ? VARCMP_LT : VARCMP_GT;
    }
    return r - 1; /* CSTR_LESS_THAN 1 .. CSTR_GREATER_THAN 3 */
}

HRESULT WINAPI BstrFromVector(SAFEARRAY *psa, BSTR *out)
{
    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    if (!psa || psa->cDims != 1 || psa->cbElements != 1)
        return E_INVALIDARG;
    *out = SysAllocStringByteLen(psa->pvData, psa->rgsabound[0].cElements);
    return *out ? S_OK : E_OUTOFMEMORY;
}

HRESULT WINAPI VectorFromBstr(BSTR b, SAFEARRAY **out)
{
    SAFEARRAYBOUND sab = { SysStringByteLen(b), 0 };
    if (!out)
        return E_INVALIDARG;
    *out = SafeArrayCreate(VT_UI1, 1, &sab);
    if (!*out)
        return E_OUTOFMEMORY;
    memcpy((*out)->pvData, b, sab.cElements);
    return S_OK;
}

/* marshalling helpers for BSTRs used by proxies: size only (no RPC here) */
ULONG WINAPI BSTR_UserSize(ULONG *flags, ULONG start, BSTR *b) { return start + 12 + SysStringByteLen(*b); }
