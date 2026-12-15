/* VARIANTs: init/clear/copy and VariantChangeType(Ex) between the common
 * types (EMPTY NULL I1 UI1 I2 UI2 I4 UI4 INT UINT I8 UI8 R4 R8 CY DATE BSTR
 * BOOL ERROR DECIMAL DISPATCH UNKNOWN) with OLE's rules: banker's rounding,
 * DISP_E_OVERFLOW out of range, DISP_E_TYPEMISMATCH for text that is not a
 * number, DISP_E_BADVARTYPE for types that do not exist. */
#include "oleaut.h"

#define FLT_MAX_ 3.402823466e+38
#define CY_LIMIT 922337203685477.5807

static BOOL valid_base(VARTYPE vt)
{
    switch (vt) {
    case VT_EMPTY: case VT_NULL: case VT_I2: case VT_I4: case VT_R4: case VT_R8: case VT_CY: case VT_DATE:
    case VT_BSTR: case VT_DISPATCH: case VT_ERROR: case VT_BOOL: case VT_VARIANT: case VT_UNKNOWN:
    case VT_DECIMAL: case VT_I1: case VT_UI1: case VT_UI2: case VT_UI4: case VT_I8: case VT_UI8: case VT_INT:
    case VT_UINT: case VT_RECORD:
        return TRUE;
    }
    return FALSE;
}

static HRESULT check_vt(VARTYPE vt)
{
    VARTYPE base = vt & VT_TYPEMASK;
    if (vt & ~(VT_TYPEMASK | VT_ARRAY | VT_BYREF))
        return DISP_E_BADVARTYPE;
    if (!valid_base(base))
        return DISP_E_BADVARTYPE;
    if (base == VT_VARIANT && !(vt & (VT_BYREF | VT_ARRAY)))
        return DISP_E_BADVARTYPE;
    if ((vt & VT_BYREF) && (base == VT_EMPTY || base == VT_NULL))
        return DISP_E_BADVARTYPE;
    return S_OK;
}

void WINAPI VariantInit(VARIANTARG *v)
{
    if (v) {
        V_VT(v) = VT_EMPTY;
        v->wReserved1 = v->wReserved2 = v->wReserved3 = 0;
    }
}

HRESULT WINAPI VariantClear(VARIANTARG *v)
{
    if (!v)
        return E_INVALIDARG;
    HRESULT hr = check_vt(V_VT(v));
    if (FAILED(hr))
        return hr;
    if (!(V_VT(v) & VT_BYREF)) {
        if (V_VT(v) & VT_ARRAY) {
            if (V_ARRAY(v))
                hr = SafeArrayDestroy(V_ARRAY(v));
        } else
            switch (V_VT(v)) {
            case VT_BSTR:
                SysFreeString(V_BSTR(v));
                break;
            case VT_DISPATCH:
            case VT_UNKNOWN:
                if (V_UNKNOWN(v))
                    V_UNKNOWN(v)->lpVtbl->Release(V_UNKNOWN(v));
                break;
            case VT_RECORD:
                if (V_RECORDINFO(v) && V_RECORD(v)) {
                    V_RECORDINFO(v)->lpVtbl->RecordClear(V_RECORDINFO(v), V_RECORD(v));
                    V_RECORDINFO(v)->lpVtbl->Release(V_RECORDINFO(v));
                }
                break;
            }
    }
    if (FAILED(hr))
        return hr;
    V_VT(v) = VT_EMPTY;
    return S_OK;
}

HRESULT WINAPI VariantCopy(VARIANTARG *dst, VARIANTARG *src)
{
    if (!dst || !src)
        return E_INVALIDARG;
    HRESULT hr = check_vt(V_VT(src));
    if (FAILED(hr))
        return hr;
    if (dst == src)
        return S_OK;
    hr = VariantClear(dst);
    if (FAILED(hr))
        return hr;
    VARTYPE vt = V_VT(src);
    if (vt == VT_DECIMAL) {
        dst->decVal = src->decVal;
        V_VT(dst) = VT_DECIMAL;
        return S_OK;
    }
    *dst = *src;
    if (vt & VT_BYREF)
        return S_OK;
    if (vt & VT_ARRAY) {
        V_ARRAY(dst) = NULL;
        if (V_ARRAY(src)) {
            hr = SafeArrayCopy(V_ARRAY(src), &V_ARRAY(dst));
            if (FAILED(hr))
                V_VT(dst) = VT_EMPTY;
        }
        return hr;
    }
    switch (vt) {
    case VT_BSTR:
        if (V_BSTR(src)) {
            V_BSTR(dst) = SysAllocStringByteLen((LPCSTR)V_BSTR(src), SysStringByteLen(V_BSTR(src)));
            if (!V_BSTR(dst)) {
                V_VT(dst) = VT_EMPTY;
                return E_OUTOFMEMORY;
            }
        }
        break;
    case VT_DISPATCH:
    case VT_UNKNOWN:
        if (V_UNKNOWN(dst))
            V_UNKNOWN(dst)->lpVtbl->AddRef(V_UNKNOWN(dst));
        break;
    case VT_RECORD:
        V_VT(dst) = VT_EMPTY;
        return E_NOTIMPL;
    }
    return S_OK;
}

/* a by-value copy of what a VT_BYREF variant points at */
HRESULT WINAPI VariantCopyInd(VARIANT *dst, VARIANTARG *src)
{
    if (!dst || !src)
        return E_INVALIDARG;
    VARTYPE vt = V_VT(src);
    HRESULT hr = check_vt(vt);
    if (FAILED(hr))
        return hr;
    if (!(vt & VT_BYREF))
        return VariantCopy(dst, src);
    VARIANT tmp;
    VariantInit(&tmp);
    VARTYPE base = vt & ~VT_BYREF;
    if (base == VT_VARIANT) {
        VARIANT *inner = V_VARIANTREF(src);
        if (!inner)
            return E_INVALIDARG;
        if (V_VT(inner) == (VT_VARIANT | VT_BYREF))
            return E_INVALIDARG;
        hr = VariantCopyInd(&tmp, inner);
    } else if (base & VT_ARRAY) {
        V_VT(&tmp) = base;
        hr = *V_ARRAYREF(src) ? SafeArrayCopy(*V_ARRAYREF(src), &V_ARRAY(&tmp)) : S_OK;
        if (!*V_ARRAYREF(src))
            V_ARRAY(&tmp) = NULL;
    } else {
        void *p = V_BYREF(src);
        if (!p)
            return E_INVALIDARG;
        VARIANT shallow;
        memset(&shallow, 0, sizeof shallow);
        switch (base) {
        case VT_I1: case VT_UI1: memcpy(&V_UI1(&shallow), p, 1); break;
        case VT_I2: case VT_UI2: case VT_BOOL: memcpy(&V_UI2(&shallow), p, 2); break;
        case VT_I4: case VT_UI4: case VT_INT: case VT_UINT: case VT_ERROR: case VT_R4:
            memcpy(&V_UI4(&shallow), p, 4);
            break;
        case VT_I8: case VT_UI8: case VT_R8: case VT_CY: case VT_DATE: memcpy(&V_UI8(&shallow), p, 8); break;
        case VT_BSTR: case VT_DISPATCH: case VT_UNKNOWN: memcpy(&V_BSTR(&shallow), p, sizeof(void *)); break;
        case VT_DECIMAL: memcpy(&shallow.decVal, p, sizeof(DECIMAL)); break;
        default: return E_INVALIDARG;
        }
        V_VT(&shallow) = base;
        hr = VariantCopy(&tmp, &shallow);
    }
    if (FAILED(hr))
        return hr;
    if (dst == (VARIANT *)src)
        V_VT(dst) = VT_EMPTY; /* the source only referenced its data */
    else {
        hr = VariantClear(dst);
        if (FAILED(hr)) {
            VariantClear(&tmp);
            return hr;
        }
    }
    *dst = tmp;
    return S_OK;
}

/* ------------------------------------------------------------------ numbers */
enum { K_INT, K_U64, K_REAL, K_CY };
typedef struct {
    int kind;
    long long i;
    unsigned long long u;
    double d;
    BOOL was_r4;
} NUM;

static long long cy_round_to_int(long long cy)
{
    long long q = cy / 10000, r = cy % 10000;
    if (r > 5000 || (r == 5000 && (q & 1)))
        q++;
    else if (r < -5000 || (r == -5000 && (q & 1)))
        q--;
    return q;
}

static double dec_to_double(const DECIMAL *d)
{
    long double v = (long double)d->Hi32 * 18446744073709551616.0L + (long double)d->Lo64;
    v /= oa_pow10(d->scale);
    return (double)(d->sign & DECIMAL_NEG ? -v : v);
}

static HRESULT double_to_dec(double x, DECIMAL *out)
{
    memset(out, 0, sizeof *out);
    long double a = x < 0 ? -x : x;
    if (a >= 7.9228162514264337593543950335e28L)
        return DISP_E_OVERFLOW;
    if (x < 0)
        out->sign = DECIMAL_NEG;
    if (a == 0)
        return S_OK;
    /* keep 15 significant digits like OLE does */
    int e = 0;
    while (a >= oa_pow10(e + 1))
        e++;
    while (e > -30 && a < oa_pow10(e))
        e--;
    int scale = 14 - e;
    if (scale < 0)
        scale = 0;
    if (scale > 28)
        scale = 28;
    long double m = a * oa_pow10(scale);
    __asm__("frndint" : "+t"(m));
    /* split into 96 bits */
    long double hi = 0;
    if (m >= 18446744073709551616.0L) {
        hi = m / 18446744073709551616.0L;
        __asm__("frndint" : "+t"(hi));
        /* frndint rounds; step back when it rounded up */
        if (hi * 18446744073709551616.0L > m)
            hi -= 1;
        m -= hi * 18446744073709551616.0L;
    }
    unsigned long long lo = 0;
    if (m >= 9223372036854775808.0L)
        lo = 0x8000000000000000ull | (unsigned long long)(long long)(m - 9223372036854775808.0L);
    else
        lo = (unsigned long long)(long long)m;
    out->Hi32 = (ULONG)(long long)hi;
    out->Lo64 = lo;
    /* strip trailing zeros */
    while (out->scale < scale && !out->Hi32 && lo && lo % 10 == 0 && scale > 0) {
        lo /= 10;
        scale--;
    }
    out->Lo64 = lo;
    out->scale = (BYTE)scale;
    return S_OK;
}

static HRESULT get_num(VARIANT *v, NUM *n)
{
    memset(n, 0, sizeof *n);
    n->kind = K_INT;
    switch (V_VT(v)) {
    case VT_EMPTY: n->i = 0; break;
    case VT_I1: n->i = V_I1(v); break;
    case VT_UI1: n->i = V_UI1(v); break;
    case VT_I2: n->i = V_I2(v); break;
    case VT_UI2: n->i = V_UI2(v); break;
    case VT_I4: case VT_INT: n->i = V_I4(v); break;
    case VT_UI4: case VT_UINT: n->i = V_UI4(v); break;
    case VT_ERROR: n->i = V_ERROR(v); break;
    case VT_I8: n->i = V_I8(v); break;
    case VT_UI8:
        if (V_UI8(v) > 0x7FFFFFFFFFFFFFFFull) {
            n->kind = K_U64;
            n->u = V_UI8(v);
        } else
            n->i = (long long)V_UI8(v);
        break;
    case VT_BOOL: n->i = V_BOOL(v) ? -1 : 0; break;
    case VT_R4: n->kind = K_REAL; n->d = V_R4(v); n->was_r4 = TRUE; break;
    case VT_R8: n->kind = K_REAL; n->d = V_R8(v); break;
    case VT_DATE: n->kind = K_REAL; n->d = V_DATE(v); break;
    case VT_CY: n->kind = K_CY; n->i = V_CY(v).int64; break;
    case VT_DECIMAL: {
        const DECIMAL *d = &v->decVal;
        if (!d->Hi32 && !d->scale && d->Lo64 <= 0x7FFFFFFFFFFFFFFFull) {
            n->i = (d->sign & DECIMAL_NEG) ? -(long long)d->Lo64 : (long long)d->Lo64;
        } else {
            n->kind = K_REAL;
            n->d = dec_to_double(d);
        }
        break;
    }
    default:
        return DISP_E_TYPEMISMATCH;
    }
    return S_OK;
}

static HRESULT num_to_int(const NUM *n, long long *out)
{
    switch (n->kind) {
    case K_INT: *out = n->i; return S_OK;
    case K_U64: return DISP_E_OVERFLOW;
    case K_CY: *out = cy_round_to_int(n->i); return S_OK;
    }
    if (oa_is_nan(n->d))
        return DISP_E_OVERFLOW;
    double r = oa_round_even(n->d);
    if (r >= 9.2233720368547758e18 || r < -9.2233720368547758e18)
        return DISP_E_OVERFLOW;
    *out = (long long)r;
    return S_OK;
}

static double num_to_double(const NUM *n)
{
    switch (n->kind) {
    case K_INT: return (double)n->i;
    case K_U64: return (double)(long long)(n->u >> 1) * 2.0 + (double)(n->u & 1);
    case K_CY: return (double)n->i / 10000.0;
    }
    return n->d;
}

static HRESULT store_num(const NUM *n, VARTYPE vt, VARIANT *dst)
{
    long long i;
    HRESULT hr;
    switch (vt) {
    case VT_BOOL: {
        BOOL nz = n->kind == K_REAL ? n->d != 0 : n->kind == K_U64 ? TRUE : n->i != 0;
        V_BOOL(dst) = nz ? VARIANT_TRUE : VARIANT_FALSE;
        break;
    }
    case VT_I1:
        if (FAILED(hr = num_to_int(n, &i)))
            return hr;
        if (i < -128 || i > 127)
            return DISP_E_OVERFLOW;
        V_I1(dst) = (CHAR)i;
        break;
    case VT_UI1:
        if (FAILED(hr = num_to_int(n, &i)))
            return hr;
        if (i < 0 || i > 255)
            return DISP_E_OVERFLOW;
        V_UI1(dst) = (BYTE)i;
        break;
    case VT_I2:
        if (FAILED(hr = num_to_int(n, &i)))
            return hr;
        if (i < -32768 || i > 32767)
            return DISP_E_OVERFLOW;
        V_I2(dst) = (SHORT)i;
        break;
    case VT_UI2:
        if (FAILED(hr = num_to_int(n, &i)))
            return hr;
        if (i < 0 || i > 65535)
            return DISP_E_OVERFLOW;
        V_UI2(dst) = (USHORT)i;
        break;
    case VT_I4:
    case VT_INT:
    case VT_ERROR:
        if (FAILED(hr = num_to_int(n, &i)))
            return hr;
        if (i < -2147483647LL - 1 || i > 2147483647LL)
            return DISP_E_OVERFLOW;
        V_I4(dst) = (LONG)i;
        break;
    case VT_UI4:
    case VT_UINT:
        if (FAILED(hr = num_to_int(n, &i)))
            return hr;
        if (i < 0 || i > 0xFFFFFFFFLL)
            return DISP_E_OVERFLOW;
        V_UI4(dst) = (ULONG)i;
        break;
    case VT_I8:
        if (FAILED(hr = num_to_int(n, &i)))
            return hr;
        V_I8(dst) = i;
        break;
    case VT_UI8:
        if (n->kind == K_U64) {
            V_UI8(dst) = n->u;
            break;
        }
        if (n->kind == K_REAL && n->d >= 9.2233720368547758e18 && n->d < 1.8446744073709552e19) {
            double half = oa_round_even(n->d / 2);
            V_UI8(dst) = (unsigned long long)(long long)half * 2;
            break;
        }
        if (FAILED(hr = num_to_int(n, &i)))
            return hr;
        if (i < 0)
            return DISP_E_OVERFLOW;
        V_UI8(dst) = (unsigned long long)i;
        break;
    case VT_R4: {
        double d = num_to_double(n);
        if (d > FLT_MAX_ || d < -FLT_MAX_)
            return DISP_E_OVERFLOW;
        V_R4(dst) = (float)d;
        break;
    }
    case VT_R8:
        V_R8(dst) = num_to_double(n);
        break;
    case VT_DATE: {
        double d = num_to_double(n);
        if (!(d >= -657434.0 && d < 2958466.0))
            return DISP_E_OVERFLOW;
        V_DATE(dst) = d;
        break;
    }
    case VT_CY:
        if (n->kind == K_CY)
            V_CY(dst).int64 = n->i;
        else if (n->kind == K_INT) {
            if (n->i > 922337203685477LL || n->i < -922337203685477LL)
                return DISP_E_OVERFLOW;
            V_CY(dst).int64 = n->i * 10000;
        } else {
            double d = num_to_double(n);
            if (!(d < CY_LIMIT && d > -CY_LIMIT - 0.0001))
                return DISP_E_OVERFLOW;
            long double s = (long double)d * 10000;
            __asm__("frndint" : "+t"(s));
            V_CY(dst).int64 = (long long)s;
        }
        break;
    case VT_DECIMAL: {
        DECIMAL dec;
        memset(&dec, 0, sizeof dec);
        if (n->kind == K_INT) {
            dec.Lo64 = n->i < 0 ? (unsigned long long)(-n->i) : (unsigned long long)n->i;
            dec.sign = n->i < 0 ? DECIMAL_NEG : 0;
        } else if (n->kind == K_U64)
            dec.Lo64 = n->u;
        else if (n->kind == K_CY) {
            unsigned long long a = n->i < 0 ? (unsigned long long)(-n->i) : (unsigned long long)n->i;
            int scale = 4;
            while (scale && a % 10 == 0 && a) {
                a /= 10;
                scale--;
            }
            if (!a)
                scale = 0;
            dec.Lo64 = a;
            dec.scale = (BYTE)scale;
            dec.sign = n->i < 0 ? DECIMAL_NEG : 0;
        } else if (FAILED(hr = double_to_dec(n->d, &dec)))
            return hr;
        dst->decVal = dec;
        break;
    }
    default:
        return DISP_E_TYPEMISMATCH;
    }
    V_VT(dst) = vt;
    return S_OK;
}

/* ------------------------------------------------------------------ text */
static void u64_str(unsigned long long v, char *out)
{
    char t[24];
    int n = 0;
    do {
        t[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (n)
        *out++ = t[--n];
    *out = 0;
}

static void i64_str(long long v, char *out)
{
    if (v < 0) {
        *out++ = '-';
        u64_str((unsigned long long)(-(v + 1)) + 1, out);
    } else
        u64_str((unsigned long long)v, out);
}

static void cy_str(long long v, char *out)
{
    char *o = out;
    unsigned long long a;
    if (v < 0) {
        *o++ = '-';
        a = (unsigned long long)(-(v + 1)) + 1;
    } else
        a = (unsigned long long)v;
    u64_str(a / 10000, o);
    unsigned f = (unsigned)(a % 10000);
    if (f) {
        o += lstrlenA(o);
        *o++ = '.';
        char d[5];
        for (int i = 3; i >= 0; i--) {
            d[i] = (char)('0' + f % 10);
            f /= 10;
        }
        int l = 4;
        while (l && d[l - 1] == '0')
            l--;
        memcpy(o, d, l);
        o[l] = 0;
    }
}

static void dec_str(const DECIMAL *d, char *out)
{
    if (d->Hi32) {
        oa_format_real(dec_to_double(d), 15, out);
        return;
    }
    char digits[32];
    u64_str(d->Lo64, digits);
    int n = lstrlenA(digits), sc = d->scale;
    char *o = out;
    if ((d->sign & DECIMAL_NEG) && d->Lo64)
        *o++ = '-';
    if (sc >= n) {
        *o++ = '0';
        *o++ = '.';
        for (int i = 0; i < sc - n; i++)
            *o++ = '0';
        lstrcpyA(o, digits);
    } else {
        memcpy(o, digits, n - sc);
        o += n - sc;
        if (sc) {
            *o++ = '.';
            lstrcpyA(o, digits + n - sc);
        } else
            *o = 0;
    }
    /* trailing zeros after the point go */
    if (sc) {
        int l = lstrlenA(out);
        while (l && out[l - 1] == '0')
            out[--l] = 0;
        if (l && out[l - 1] == '.')
            out[--l] = 0;
    }
}

static HRESULT to_bstr(VARIANT *src, USHORT flags, VARIANT *dst)
{
    char buf[128];
    switch (V_VT(src)) {
    case VT_EMPTY: buf[0] = 0; break;
    case VT_BOOL:
        if (flags & (VARIANT_ALPHABOOL | VARIANT_LOCALBOOL))
            lstrcpyA(buf, V_BOOL(src) ? "True" : "False");
        else
            lstrcpyA(buf, V_BOOL(src) ? "-1" : "0");
        break;
    case VT_I1: case VT_UI1: case VT_I2: case VT_UI2: case VT_I4: case VT_UI4: case VT_INT: case VT_UINT:
    case VT_I8: {
        NUM n;
        get_num(src, &n);
        i64_str(n.i, buf);
        break;
    }
    case VT_UI8: u64_str(V_UI8(src), buf); break;
    case VT_R4: oa_format_real(V_R4(src), 7, buf); break;
    case VT_R8: oa_format_real(V_R8(src), 15, buf); break;
    case VT_CY: cy_str(V_CY(src).int64, buf); break;
    case VT_DECIMAL: dec_str(&src->decVal, buf); break;
    case VT_DATE:
        if (oa_format_date(V_DATE(src), 0, buf) < 0)
            return DISP_E_OVERFLOW;
        break;
    default:
        return DISP_E_TYPEMISMATCH;
    }
    V_BSTR(dst) = oa_bstr_from_ansi(buf);
    if (!V_BSTR(dst))
        return E_OUTOFMEMORY;
    V_VT(dst) = VT_BSTR;
    return S_OK;
}

static HRESULT from_bstr(const WCHAR *s, VARTYPE vt, USHORT flags, VARIANT *dst)
{
    char a[512];
    if (!s)
        s = L"";
    oa_w2a(s, a, sizeof a);
    if (vt == VT_DATE) {
        double d;
        HRESULT hr = oa_parse_date(a, &d);
        if (FAILED(hr)) {
            /* a plain number is a date serial */
            long long iv;
            BOOL isint;
            if (FAILED(oa_parse_number(a, &d, &iv, &isint)))
                return hr;
        }
        NUM n = { K_REAL, 0, 0, d, FALSE };
        return store_num(&n, VT_DATE, dst);
    }
    if (vt == VT_BOOL) {
        char t[16];
        int k = 0;
        const char *p = a;
        while (*p == ' ')
            p++;
        while (*p && *p != ' ' && k < 15)
            t[k++] = *p++;
        t[k] = 0;
        if (!lstrcmpiA(t, "true") || !lstrcmpiA(t, "#true#") || !lstrcmpiA(t, "yes") || !lstrcmpiA(t, "on")) {
            V_BOOL(dst) = VARIANT_TRUE;
            V_VT(dst) = VT_BOOL;
            return S_OK;
        }
        if (!lstrcmpiA(t, "false") || !lstrcmpiA(t, "#false#") || !lstrcmpiA(t, "no") || !lstrcmpiA(t, "off")) {
            V_BOOL(dst) = VARIANT_FALSE;
            V_VT(dst) = VT_BOOL;
            return S_OK;
        }
    }
    double d;
    long long iv;
    BOOL isint;
    HRESULT hr = oa_parse_number(a, &d, &iv, &isint);
    if (FAILED(hr))
        return hr;
    NUM n;
    memset(&n, 0, sizeof n);
    if (isint) {
        n.kind = K_INT;
        n.i = iv;
    } else if (vt == VT_CY) {
        /* exact for up to four decimals */
        n.kind = K_REAL;
        n.d = d;
    } else {
        n.kind = K_REAL;
        n.d = d;
    }
    return store_num(&n, vt, dst);
}

/* get IDispatch's default value */
static HRESULT default_value(IUnknown *u, VARIANT *out)
{
    IDispatch *disp = NULL;
    if (!u)
        return DISP_E_TYPEMISMATCH;
    HRESULT hr = u->lpVtbl->QueryInterface(u, &IID_IDispatch, (void **)&disp);
    if (FAILED(hr) || !disp)
        return DISP_E_TYPEMISMATCH;
    DISPPARAMS dp = { NULL, NULL, 0, 0 };
    VariantInit(out);
    hr = disp->lpVtbl->Invoke(disp, DISPID_VALUE, &IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_PROPERTYGET, &dp, out,
                              NULL, NULL);
    disp->lpVtbl->Release(disp);
    return FAILED(hr) ? DISP_E_TYPEMISMATCH : S_OK;
}

/* src is not VT_BYREF; dst is VT_EMPTY */
HRESULT oa_coerce(VARIANT *dst, VARIANT *src, LCID lcid, USHORT flags, VARTYPE vt)
{
    VARTYPE sv = V_VT(src);
    if (sv == vt)
        return VariantCopy(dst, src);
    if (vt == VT_EMPTY)
        return S_OK;
    if ((sv & VT_ARRAY) || (vt & VT_ARRAY))
        return DISP_E_TYPEMISMATCH;
    if (vt == VT_NULL)
        return sv == VT_EMPTY ? (V_VT(dst) = VT_NULL, S_OK) : DISP_E_TYPEMISMATCH;
    if (sv == VT_NULL)
        return DISP_E_TYPEMISMATCH;
    if (vt == VT_DISPATCH || vt == VT_UNKNOWN) {
        if (sv != VT_DISPATCH && sv != VT_UNKNOWN)
            return DISP_E_TYPEMISMATCH;
        IUnknown *u = V_UNKNOWN(src), *r = NULL;
        if (!u) {
            V_VT(dst) = vt;
            V_UNKNOWN(dst) = NULL;
            return S_OK;
        }
        HRESULT hr = u->lpVtbl->QueryInterface(u, vt == VT_DISPATCH ? &IID_IDispatch : &IID_IUnknown, (void **)&r);
        if (FAILED(hr))
            return DISP_E_TYPEMISMATCH;
        V_VT(dst) = vt;
        V_UNKNOWN(dst) = r;
        return S_OK;
    }
    if (sv == VT_DISPATCH || sv == VT_UNKNOWN) {
        if (flags & VARIANT_NOVALUEPROP)
            return DISP_E_TYPEMISMATCH;
        VARIANT val;
        HRESULT hr = default_value(V_UNKNOWN(src), &val);
        if (FAILED(hr))
            return hr;
        if (V_VT(&val) == VT_DISPATCH || V_VT(&val) == VT_UNKNOWN) {
            VariantClear(&val);
            return DISP_E_TYPEMISMATCH;
        }
        hr = oa_coerce(dst, &val, lcid, flags, vt);
        VariantClear(&val);
        return hr;
    }
    if (vt == VT_RECORD || sv == VT_RECORD)
        return DISP_E_TYPEMISMATCH;
    if (sv == VT_ERROR && vt != VT_I4 && vt != VT_UI4 && vt != VT_INT && vt != VT_UINT && vt != VT_I2 &&
        vt != VT_UI2 && vt != VT_I8 && vt != VT_UI8)
        return DISP_E_TYPEMISMATCH;
    if (vt == VT_ERROR && sv != VT_I4 && sv != VT_UI4 && sv != VT_I2 && sv != VT_UI2 && sv != VT_UI1 && sv != VT_I1 &&
        sv != VT_INT && sv != VT_UINT)
        return DISP_E_TYPEMISMATCH;
    if (vt == VT_BSTR)
        return to_bstr(src, flags, dst);
    if (sv == VT_BSTR)
        return from_bstr(V_BSTR(src), vt, flags, dst);
    NUM n;
    HRESULT hr = get_num(src, &n);
    if (FAILED(hr))
        return hr;
    return store_num(&n, vt, dst);
}

HRESULT WINAPI VariantChangeTypeEx(VARIANTARG *dst, VARIANTARG *src, LCID lcid, USHORT flags, VARTYPE vt)
{
    if (!dst || !src)
        return E_INVALIDARG;
    HRESULT hr = check_vt(V_VT(src));
    if (FAILED(hr))
        return hr;
    hr = check_vt(vt);
    if (FAILED(hr))
        return hr;
    if (vt & VT_BYREF)
        return DISP_E_TYPEMISMATCH;
    VARIANT in;
    VariantInit(&in);
    hr = VariantCopyInd(&in, src);
    if (FAILED(hr))
        return hr;
    VARIANT out;
    VariantInit(&out);
    hr = oa_coerce(&out, &in, lcid, flags, vt);
    VariantClear(&in);
    if (FAILED(hr)) {
        VariantClear(&out);
        return hr;
    }
    hr = VariantClear(dst);
    if (FAILED(hr)) {
        VariantClear(&out);
        return hr;
    }
    *dst = out;
    return S_OK;
}

HRESULT WINAPI VariantChangeType(VARIANTARG *dst, VARIANTARG *src, USHORT flags, VARTYPE vt)
{
    return VariantChangeTypeEx(dst, src, LOCALE_USER_DEFAULT, flags, vt);
}

/* ------------------------------------------------------------------ arithmetic */
/* the type an operation on a and b is computed in */
static VARTYPE arith_type(VARTYPE a, VARTYPE b)
{
    static const VARTYPE order[] = { VT_UI1, VT_I2, VT_BOOL, VT_I4, VT_R4, VT_R8, VT_CY, VT_DATE, VT_DECIMAL };
    int ia = -1, ib = -1;
    if (a == VT_BOOL)
        a = VT_I2;
    if (b == VT_BOOL)
        b = VT_I2;
    if (a == VT_I1 || a == VT_UI2 || a == VT_UI4 || a == VT_INT || a == VT_UINT)
        a = VT_I4;
    if (b == VT_I1 || b == VT_UI2 || b == VT_UI4 || b == VT_INT || b == VT_UINT)
        b = VT_I4;
    if (a == VT_I8 || a == VT_UI8 || b == VT_I8 || b == VT_UI8)
        return VT_R8;
    for (unsigned i = 0; i < OA_ARRAY(order); i++) {
        if (order[i] == a)
            ia = i;
        if (order[i] == b)
            ib = i;
    }
    if (a == VT_EMPTY)
        ia = 1;
    if (b == VT_EMPTY)
        ib = 1;
    if (a == VT_BSTR)
        ia = 5;
    if (b == VT_BSTR)
        ib = 5;
    if (ia < 0 || ib < 0)
        return VT_EMPTY;
    VARTYPE r = order[ia > ib ? ia : ib];
    if (r == VT_R4 && (a == VT_I4 || b == VT_I4))
        r = VT_R8;
    return r;
}

typedef enum { OP_ADD, OP_SUB, OP_MUL, OP_DIV } OPKIND;

static HRESULT arith(LPVARIANT l, LPVARIANT r, LPVARIANT out, OPKIND op)
{
    VARIANT a, b;
    VariantInit(&a);
    VariantInit(&b);
    HRESULT hr = VariantCopyInd(&a, l);
    if (SUCCEEDED(hr))
        hr = VariantCopyInd(&b, r);
    if (FAILED(hr))
        goto done;
    VariantInit(out);
    if (V_VT(&a) == VT_NULL || V_VT(&b) == VT_NULL) {
        V_VT(out) = VT_NULL;
        goto done;
    }
    if (op == OP_ADD && V_VT(&a) == VT_BSTR && V_VT(&b) == VT_BSTR) {
        V_VT(out) = VT_BSTR;
        hr = VarBstrCat(V_BSTR(&a), V_BSTR(&b), &V_BSTR(out));
        goto done;
    }
    VARTYPE t = arith_type(V_VT(&a), V_VT(&b));
    if (t == VT_EMPTY) {
        hr = DISP_E_TYPEMISMATCH;
        goto done;
    }
    if (op == OP_DIV && t != VT_CY && t != VT_DECIMAL && t != VT_R4)
        t = VT_R8;
    VARIANT x, y;
    VariantInit(&x);
    VariantInit(&y);
    VARTYPE calc = (t == VT_CY || t == VT_DATE || t == VT_DECIMAL || t == VT_R4) ? VT_R8 : t;
    if (t == VT_UI1 || t == VT_I2)
        calc = VT_I4;
    hr = VariantChangeType(&x, &a, 0, calc);
    if (SUCCEEDED(hr))
        hr = VariantChangeType(&y, &b, 0, calc);
    if (FAILED(hr))
        goto done;
    if (calc == VT_I4) {
        long long p = V_I4(&x), q = V_I4(&y), res = 0;
        switch (op) {
        case OP_ADD: res = p + q; break;
        case OP_SUB: res = p - q; break;
        case OP_MUL: res = p * q; break;
        default: break;
        }
        NUM n = { K_INT, res, 0, 0, FALSE };
        /* promote on overflow like VB: I2 -> I4 -> R8 */
        if (FAILED(store_num(&n, t, out)) && FAILED(store_num(&n, VT_I4, out))) {
            NUM rn = { K_REAL, 0, 0, (double)res, FALSE };
            hr = store_num(&rn, VT_R8, out);
        }
    } else {
        double p = V_R8(&x), q = V_R8(&y), res = 0;
        switch (op) {
        case OP_ADD: res = p + q; break;
        case OP_SUB: res = p - q; break;
        case OP_MUL: res = p * q; break;
        case OP_DIV:
            if (q == 0) {
                hr = p == 0 ? DISP_E_OVERFLOW : DISP_E_DIVBYZERO;
                goto done;
            }
            res = p / q;
            break;
        }
        NUM n = { K_REAL, 0, 0, res, FALSE };
        hr = store_num(&n, t == VT_R4 && op != OP_DIV ? VT_R4 : t, out);
        if (hr == DISP_E_OVERFLOW && t == VT_R4)
            hr = store_num(&n, VT_R8, out);
    }
done:
    VariantClear(&a);
    VariantClear(&b);
    return hr;
}

HRESULT WINAPI VarAdd(LPVARIANT l, LPVARIANT r, LPVARIANT out) { return arith(l, r, out, OP_ADD); }
HRESULT WINAPI VarSub(LPVARIANT l, LPVARIANT r, LPVARIANT out) { return arith(l, r, out, OP_SUB); }
HRESULT WINAPI VarMul(LPVARIANT l, LPVARIANT r, LPVARIANT out) { return arith(l, r, out, OP_MUL); }
HRESULT WINAPI VarDiv(LPVARIANT l, LPVARIANT r, LPVARIANT out) { return arith(l, r, out, OP_DIV); }

static HRESULT int_pair(LPVARIANT l, LPVARIANT r, long long *a, long long *b, BOOL *null)
{
    VARIANT x, y;
    VariantInit(&x);
    VariantInit(&y);
    *null = FALSE;
    VARIANT *pl = (V_VT(l) & VT_BYREF) && (V_VT(l) & VT_TYPEMASK) == VT_VARIANT ? V_VARIANTREF(l) : l;
    VARIANT *pr = (V_VT(r) & VT_BYREF) && (V_VT(r) & VT_TYPEMASK) == VT_VARIANT ? V_VARIANTREF(r) : r;
    if (V_VT(pl) == VT_NULL || V_VT(pr) == VT_NULL) {
        *null = TRUE;
        return S_OK;
    }
    HRESULT hr = VariantChangeType(&x, l, 0, VT_I8);
    if (SUCCEEDED(hr))
        hr = VariantChangeType(&y, r, 0, VT_I8);
    if (SUCCEEDED(hr)) {
        *a = V_I8(&x);
        *b = V_I8(&y);
    }
    return hr;
}

static HRESULT int_result(long long v, LPVARIANT l, LPVARIANT r, LPVARIANT out)
{
    NUM n = { K_INT, v, 0, 0, FALSE };
    VariantInit(out);
    VARTYPE t = (V_VT(l) == VT_BOOL && V_VT(r) == VT_BOOL) ? VT_BOOL : VT_I4;
    if (t == VT_BOOL) {
        V_VT(out) = VT_BOOL;
        V_BOOL(out) = v ? VARIANT_TRUE : VARIANT_FALSE;
        return S_OK;
    }
    if (SUCCEEDED(store_num(&n, VT_I4, out)))
        return S_OK;
    return store_num(&n, VT_I8, out);
}

#define LOGIC_OP(name, expr)                                                                                         \
    HRESULT WINAPI name(LPVARIANT l, LPVARIANT r, LPVARIANT out)                                                     \
    {                                                                                                                \
        long long a = 0, b = 0;                                                                                      \
        BOOL null;                                                                                                   \
        HRESULT hr = int_pair(l, r, &a, &b, &null);                                                                  \
        if (FAILED(hr))                                                                                              \
            return hr;                                                                                               \
        if (null) {                                                                                                  \
            VariantInit(out);                                                                                        \
            V_VT(out) = VT_NULL;                                                                                     \
            return S_OK;                                                                                             \
        }                                                                                                            \
        return int_result(expr, l, r, out);                                                                          \
    }
LOGIC_OP(VarAnd, a & b)
LOGIC_OP(VarOr, a | b)
LOGIC_OP(VarXor, a ^ b)
LOGIC_OP(VarEqv, ~(a ^ b))
LOGIC_OP(VarImp, ~a | b)

HRESULT WINAPI VarIdiv(LPVARIANT l, LPVARIANT r, LPVARIANT out)
{
    long long a = 0, b = 0;
    BOOL null;
    HRESULT hr = int_pair(l, r, &a, &b, &null);
    if (FAILED(hr))
        return hr;
    VariantInit(out);
    if (null) {
        V_VT(out) = VT_NULL;
        return S_OK;
    }
    if (!b)
        return DISP_E_DIVBYZERO;
    return int_result(a / b, l, l, out);
}

HRESULT WINAPI VarMod(LPVARIANT l, LPVARIANT r, LPVARIANT out)
{
    long long a = 0, b = 0;
    BOOL null;
    HRESULT hr = int_pair(l, r, &a, &b, &null);
    if (FAILED(hr))
        return hr;
    VariantInit(out);
    if (null) {
        V_VT(out) = VT_NULL;
        return S_OK;
    }
    if (!b)
        return DISP_E_DIVBYZERO;
    return int_result(a % b, l, l, out);
}

HRESULT WINAPI VarPow(LPVARIANT l, LPVARIANT r, LPVARIANT out)
{
    VARIANT x, y;
    VariantInit(&x);
    VariantInit(&y);
    VariantInit(out);
    HRESULT hr = VariantChangeType(&x, l, 0, VT_R8);
    if (SUCCEEDED(hr))
        hr = VariantChangeType(&y, r, 0, VT_R8);
    if (FAILED(hr))
        return hr;
    double base = V_R8(&x), e = V_R8(&y), res;
    if (e == oa_round_even(e) && e >= -1024 && e <= 1024) {
        long double acc = 1, bb = base;
        long long k = (long long)(e < 0 ? -e : e);
        while (k) {
            if (k & 1)
                acc *= bb;
            bb *= bb;
            k >>= 1;
        }
        res = (double)(e < 0 ? 1 / acc : acc);
    } else {
        if (base < 0)
            return DISP_E_TYPEMISMATCH;
        /* b^e = 2^(e*log2 b) on the x87 */
        long double lg, v;
        __asm__("fyl2x" : "=t"(lg) : "0"((long double)base), "u"(1.0L) : "st(1)");
        v = lg * e;
        long double ip = v, fr;
        __asm__("frndint" : "+t"(ip));
        fr = v - ip;
        __asm__("f2xm1" : "+t"(fr));
        fr += 1;
        __asm__("fscale" : "+t"(fr) : "u"(ip));
        res = (double)fr;
    }
    V_VT(out) = VT_R8;
    V_R8(out) = res;
    return S_OK;
}

HRESULT WINAPI VarR8Pow(double l, double r, double *out)
{
    VARIANT a, b, c;
    V_VT(&a) = VT_R8;
    V_R8(&a) = l;
    V_VT(&b) = VT_R8;
    V_R8(&b) = r;
    HRESULT hr = VarPow(&a, &b, &c);
    if (SUCCEEDED(hr))
        *out = V_R8(&c);
    return hr;
}

HRESULT WINAPI VarCat(LPVARIANT l, LPVARIANT r, LPVARIANT out)
{
    VARIANT a, b;
    VariantInit(&a);
    VariantInit(&b);
    VARIANT *pl = l, *pr = r;
    if (V_VT(pl) == VT_NULL && V_VT(pr) == VT_NULL) {
        VariantInit(out);
        V_VT(out) = VT_NULL;
        return S_OK;
    }
    HRESULT hr = V_VT(pl) == VT_NULL ? S_OK : VariantChangeType(&a, pl, VARIANT_ALPHABOOL, VT_BSTR);
    if (SUCCEEDED(hr))
        hr = V_VT(pr) == VT_NULL ? S_OK : VariantChangeType(&b, pr, VARIANT_ALPHABOOL, VT_BSTR);
    if (SUCCEEDED(hr)) {
        VariantInit(out);
        V_VT(out) = VT_BSTR;
        hr = VarBstrCat(V_VT(&a) == VT_BSTR ? V_BSTR(&a) : NULL, V_VT(&b) == VT_BSTR ? V_BSTR(&b) : NULL,
                        &V_BSTR(out));
        if (FAILED(hr))
            V_VT(out) = VT_EMPTY;
    }
    VariantClear(&a);
    VariantClear(&b);
    return hr;
}

static HRESULT unary(LPVARIANT in, LPVARIANT out, int kind)
{
    VARIANT a;
    VariantInit(&a);
    HRESULT hr = VariantCopyInd(&a, in);
    if (FAILED(hr))
        return hr;
    VariantInit(out);
    if (V_VT(&a) == VT_NULL) {
        V_VT(out) = VT_NULL;
        return S_OK;
    }
    if (kind == 3) { /* Not */
        long long v;
        VARIANT t;
        VariantInit(&t);
        hr = VariantChangeType(&t, &a, 0, VT_I8);
        VariantClear(&a);
        if (FAILED(hr))
            return hr;
        v = ~V_I8(&t);
        NUM n = { K_INT, v, 0, 0, FALSE };
        return store_num(&n, V_VT(in) == VT_BOOL ? VT_BOOL : VT_I4, out);
    }
    VARTYPE vt = V_VT(&a);
    if (vt == VT_BSTR || vt == VT_EMPTY) {
        VARIANT t;
        VariantInit(&t);
        hr = VariantChangeType(&t, &a, 0, vt == VT_EMPTY ? VT_I2 : VT_R8);
        VariantClear(&a);
        if (FAILED(hr))
            return hr;
        a = t;
        vt = V_VT(&a);
    }
    if (vt == VT_BOOL) {
        V_VT(&a) = VT_I2;
        V_I2(&a) = V_BOOL(&a);
        vt = VT_I2;
    }
    NUM n;
    hr = get_num(&a, &n);
    VariantClear(&a);
    if (FAILED(hr))
        return hr;
    switch (kind) {
    case 0: /* Neg */
        if (n.kind == K_REAL)
            n.d = -n.d;
        else
            n.i = -n.i;
        break;
    case 1: /* Abs */
        if (n.kind == K_REAL)
            n.d = n.d < 0 ? -n.d : n.d;
        else if (n.i < 0)
            n.i = -n.i;
        break;
    case 2: /* Fix */
    case 4: /* Int */
        if (n.kind == K_REAL) {
            double t = (double)(long long)n.d;
            if (kind == 4 && t > n.d)
                t -= 1;
            n.d = t;
        } else if (n.kind == K_CY) {
            long long q = n.i / 10000;
            if (kind == 4 && n.i < 0 && n.i % 10000)
                q--;
            n.i = q * 10000;
        }
        break;
    }
    hr = store_num(&n, vt, out);
    if (hr == DISP_E_OVERFLOW && (vt == VT_I2 || vt == VT_UI1 || vt == VT_I4))
        hr = store_num(&n, vt == VT_I4 ? VT_R8 : VT_I4, out);
    return hr;
}
HRESULT WINAPI VarNeg(LPVARIANT in, LPVARIANT out) { return unary(in, out, 0); }
HRESULT WINAPI VarAbs(LPVARIANT in, LPVARIANT out) { return unary(in, out, 1); }
HRESULT WINAPI VarFix(LPVARIANT in, LPVARIANT out) { return unary(in, out, 2); }
HRESULT WINAPI VarNot(LPVARIANT in, LPVARIANT out) { return unary(in, out, 3); }
HRESULT WINAPI VarInt(LPVARIANT in, LPVARIANT out) { return unary(in, out, 4); }

HRESULT WINAPI VarRound(LPVARIANT in, int digits, LPVARIANT out)
{
    VARIANT a;
    VariantInit(&a);
    HRESULT hr = VariantChangeType(&a, in, 0, VT_R8);
    if (FAILED(hr))
        return hr;
    long double s = oa_pow10(digits);
    double r = oa_round_even((double)(V_R8(&a) * s)) / (double)s;
    NUM n = { K_REAL, 0, 0, r, FALSE };
    VariantInit(out);
    VARTYPE vt = V_VT(in) & VT_TYPEMASK;
    if (vt != VT_R4 && vt != VT_CY && vt != VT_DATE && vt != VT_DECIMAL)
        vt = VT_R8;
    return store_num(&n, vt, out);
}

HRESULT WINAPI VarCmp(LPVARIANT l, LPVARIANT r, LCID lcid, ULONG flags)
{
    VARIANT *pl = l, *pr = r;
    if (V_VT(pl) == VT_NULL || V_VT(pr) == VT_NULL)
        return VARCMP_NULL;
    if (V_VT(pl) == VT_BSTR && V_VT(pr) == VT_BSTR)
        return VarBstrCmp(V_BSTR(pl), V_BSTR(pr), lcid, flags);
    if (V_VT(pl) == VT_BSTR || V_VT(pr) == VT_BSTR) {
        /* a number against text: numbers sort first unless the text is numeric */
        VARIANT a;
        VariantInit(&a);
        VARIANT *s = V_VT(pl) == VT_BSTR ? pl : pr;
        if (FAILED(VariantChangeType(&a, s, 0, VT_R8)))
            return V_VT(pl) == VT_BSTR ? VARCMP_GT : VARCMP_LT;
    }
    VARIANT a, b;
    VariantInit(&a);
    VariantInit(&b);
    HRESULT hr = VariantChangeType(&a, l, 0, VT_R8);
    if (SUCCEEDED(hr))
        hr = VariantChangeType(&b, r, 0, VT_R8);
    if (FAILED(hr))
        return hr;
    return V_R8(&a) < V_R8(&b) ? VARCMP_LT : V_R8(&a) > V_R8(&b) ? VARCMP_GT : VARCMP_EQ;
}

/* VarFormat and friends: the value as text, ignoring picture formats */
HRESULT WINAPI VarFormat(LPVARIANT in, LPOLESTR fmt, int firstday, int firstweek, ULONG flags, BSTR *out)
{
    VARIANT t;
    VariantInit(&t);
    if (!out)
        return E_INVALIDARG;
    HRESULT hr = VariantChangeType(&t, in, VARIANT_ALPHABOOL, VT_BSTR);
    *out = SUCCEEDED(hr) ? V_BSTR(&t) : NULL;
    return hr;
}
HRESULT WINAPI VarFormatDateTime(LPVARIANT in, int fmt, ULONG flags, BSTR *out)
{
    VARIANT t;
    VariantInit(&t);
    if (!out)
        return E_INVALIDARG;
    HRESULT hr = VariantChangeType(&t, in, 0, VT_DATE);
    if (FAILED(hr))
        return hr;
    char buf[64];
    ULONG f = fmt == 2 ? VAR_DATEVALUEONLY : fmt == 3 || fmt == 4 ? VAR_TIMEVALUEONLY : 0;
    if (oa_format_date(V_DATE(&t), f, buf) < 0)
        return DISP_E_OVERFLOW;
    *out = oa_bstr_from_ansi(buf);
    return *out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT format_fixed(LPVARIANT in, int digits, BOOL percent, BOOL currency, BSTR *out)
{
    VARIANT t;
    VariantInit(&t);
    if (!out)
        return E_INVALIDARG;
    HRESULT hr = VariantChangeType(&t, in, 0, VT_R8);
    if (FAILED(hr))
        return hr;
    double v = V_R8(&t) * (percent ? 100 : 1);
    if (digits < 0)
        digits = 2;
    long double s = oa_pow10(digits);
    double r = oa_round_even((double)(v * s));
    BOOL neg = r < 0;
    if (neg)
        r = -r;
    unsigned long long whole = (unsigned long long)(long long)(r / (double)s);
    unsigned long long frac = (unsigned long long)(long long)(r - (double)whole * (double)s + 0.5);
    char w[32], buf[80], *o = buf;
    u64_str(whole, w);
    if (neg)
        *o++ = '-';
    if (currency)
        *o++ = '$';
    int l = lstrlenA(w);
    for (int i = 0; i < l; i++) {
        if (i && (l - i) % 3 == 0)
            *o++ = ',';
        *o++ = w[i];
    }
    if (digits > 0) {
        *o++ = '.';
        char f[32];
        for (int i = digits - 1; i >= 0; i--) {
            f[i] = (char)('0' + frac % 10);
            frac /= 10;
        }
        memcpy(o, f, digits);
        o += digits;
    }
    if (percent)
        *o++ = '%';
    *o = 0;
    *out = oa_bstr_from_ansi(buf);
    return *out ? S_OK : E_OUTOFMEMORY;
}
HRESULT WINAPI VarFormatNumber(LPVARIANT in, int digits, int lead, int paren, int group, ULONG flags, BSTR *out)
{
    return format_fixed(in, digits, FALSE, FALSE, out);
}
HRESULT WINAPI VarFormatPercent(LPVARIANT in, int digits, int lead, int paren, int group, ULONG flags, BSTR *out)
{
    return format_fixed(in, digits, TRUE, FALSE, out);
}
HRESULT WINAPI VarFormatCurrency(LPVARIANT in, int digits, int lead, int paren, int group, ULONG flags, BSTR *out)
{
    return format_fixed(in, digits, FALSE, TRUE, out);
}
HRESULT WINAPI VarTokenizeFormatString(LPOLESTR fmt, LPBYTE buf, int n, int firstday, int firstweek, LCID lcid,
                                       int *len)
{
    return E_NOTIMPL;
}
HRESULT WINAPI VarFormatFromTokens(LPVARIANT in, LPOLESTR fmt, LPBYTE tokens, ULONG flags, BSTR *out, LCID lcid)
{
    return VarFormat(in, fmt, 0, 0, flags, out);
}

/* ------------------------------------------------------------------ number parsing API */
HRESULT WINAPI VarParseNumFromStr(LPCOLESTR str, LCID lcid, ULONG flags, NUMPARSE *np, BYTE *digits)
{
    char a[256];
    double d;
    long long iv;
    BOOL isint;
    if (!str || !np || !digits)
        return E_INVALIDARG;
    oa_w2a(str, a, sizeof a);
    HRESULT hr = oa_parse_number(a, &d, &iv, &isint);
    if (FAILED(hr))
        return hr;
    /* report the value as decimal digits with a power-of-ten exponent */
    char buf[40];
    oa_format_real(d < 0 ? -d : d, 15, buf);
    int nd = 0, exp = 0, seen_point = 0;
    const char *p = buf;
    for (; *p && *p != 'E'; p++) {
        if (*p == '.') {
            seen_point = 1;
            continue;
        }
        if (nd < np->cDig && (nd || *p != '0')) {
            digits[nd++] = (BYTE)(*p - '0');
            if (seen_point)
                exp--;
        } else if (nd && !seen_point)
            exp++;
        else if (!nd && seen_point)
            exp--;
    }
    if (*p == 'E')
        exp += (p[1] == '-' ? -1 : 1) * (lstrlenA(p + 2) >= 1 ? (p[2] - '0') * 10 + (p[3] ? p[3] - '0' : 0) : 0);
    if (!nd)
        digits[nd++] = 0;
    np->cDig = nd;
    np->nPwr10 = exp;
    np->dwOutFlags = (d < 0 ? NUMPRS_NEG : 0) | (isint ? 0 : NUMPRS_DECIMAL);
    np->cchUsed = lstrlenW(str);
    np->nBaseShift = 0;
    return S_OK;
}

HRESULT WINAPI VarNumFromParseNum(NUMPARSE *np, BYTE *digits, ULONG vtbits, VARIANT *out)
{
    if (!np || !digits || !out)
        return E_INVALIDARG;
    long double v = 0;
    for (int i = 0; i < np->cDig; i++)
        v = v * 10 + digits[i];
    v *= oa_pow10(np->nPwr10);
    if (np->dwOutFlags & NUMPRS_NEG)
        v = -v;
    NUM n;
    memset(&n, 0, sizeof n);
    double d = (double)v;
    if (d == oa_round_even(d) && d < 9.2e18 && d > -9.2e18) {
        n.kind = K_INT;
        n.i = (long long)d;
    } else {
        n.kind = K_REAL;
        n.d = d;
    }
    static const struct {
        ULONG bit;
        VARTYPE vt;
    } pref[] = { { VTBIT_UI1, VT_UI1 }, { VTBIT_I2, VT_I2 }, { VTBIT_I4, VT_I4 }, { VTBIT_I8, VT_I8 },
                 { VTBIT_R4, VT_R4 },   { VTBIT_R8, VT_R8 }, { VTBIT_CY, VT_CY }, { VTBIT_DECIMAL, VT_DECIMAL } };
    VariantInit(out);
    for (unsigned i = 0; i < OA_ARRAY(pref); i++)
        if ((vtbits & pref[i].bit) && (n.kind == K_INT || pref[i].vt >= VT_R4 || pref[i].vt == VT_CY) &&
            SUCCEEDED(store_num(&n, pref[i].vt, out)))
            return S_OK;
    return DISP_E_OVERFLOW;
}
