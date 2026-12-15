/* Number formatting and parsing for the VARIANT conversions, done with the
 * x87's 80-bit arithmetic (no C library): 10^k is exact in long double up
 * to 10^27, so the common cases round correctly. */
#include "oleaut.h"

long double oa_pow10(int e)
{
    long double r = 1, b = 10;
    unsigned n = e < 0 ? -e : e;
    while (n) {
        if (n & 1)
            r *= b;
        b *= b;
        n >>= 1;
    }
    return e < 0 ? 1 / r : r;
}

/* round to the nearest integer, ties to even: the x87 default rounding mode */
double oa_round_even(double x)
{
    long double r = x;
    __asm__("frndint" : "+t"(r));
    return (double)r;
}
static long double rnd_ld(long double x)
{
    __asm__("frndint" : "+t"(x));
    return x;
}

BOOL oa_is_nan(double d) { return d != d; }

static BOOL is_inf(double d) { return d == d && (d - d) != 0; }

/* digits of v with sig significant digits: returns the decimal exponent of the first digit */
static int real_digits(long double a, int sig, char *dig)
{
    int e = 0, bexp;
    /* estimate the exponent from the binary one, then correct */
    {
        long double m = a, ex;
        __asm__("fxtract" : "=t"(m), "=u"(ex) : "0"(m));
        bexp = (int)ex;
    }
    e = (int)(bexp * 0.30102999566398120);
    while (e > -5000 && a < oa_pow10(e))
        e--;
    while (e < 5000 && a >= oa_pow10(e + 1))
        e++;
    long double q = a / oa_pow10(e - sig + 1);
    unsigned long long m = (unsigned long long)rnd_ld(q);
    unsigned long long lim = 1;
    for (int i = 0; i < sig; i++)
        lim *= 10;
    if (m >= lim) {
        m = (m + 5) / 10;
        e++;
        if (m >= lim) {
            m /= 10;
        }
    }
    for (int i = sig - 1; i >= 0; i--) {
        dig[i] = (char)('0' + m % 10);
        m /= 10;
    }
    dig[sig] = 0;
    return e;
}

/* like printf("%.<sig>G"), with the exponent written E+NN / E-NN */
int oa_format_real(double v, int sig, char *out)
{
    char *o = out;
    if (oa_is_nan(v))
        return lstrlenA(lstrcpyA(out, "-1.#IND"));
    if (is_inf(v))
        return lstrlenA(lstrcpyA(out, v < 0 ? "-1.#INF" : "1.#INF"));
    if (v == 0) {
        lstrcpyA(out, "0");
        return 1;
    }
    if (v < 0) {
        *o++ = '-';
        v = -v;
    }
    char dig[24];
    int e = real_digits(v, sig, dig);
    int nd = sig;
    while (nd > 1 && dig[nd - 1] == '0')
        nd--;
    if (e < -4 || e >= sig) {
        *o++ = dig[0];
        if (nd > 1) {
            *o++ = '.';
            for (int i = 1; i < nd; i++)
                *o++ = dig[i];
        }
        *o++ = 'E';
        *o++ = e < 0 ? '-' : '+';
        int x = e < 0 ? -e : e;
        if (x >= 100)
            *o++ = (char)('0' + x / 100);
        *o++ = (char)('0' + (x / 10) % 10);
        *o++ = (char)('0' + x % 10);
    } else if (e >= 0) {
        for (int i = 0; i <= e; i++)
            *o++ = i < nd ? dig[i] : '0';
        if (nd > e + 1) {
            *o++ = '.';
            for (int i = e + 1; i < nd; i++)
                *o++ = dig[i];
        }
    } else {
        *o++ = '0';
        *o++ = '.';
        for (int i = 0; i < -e - 1; i++)
            *o++ = '0';
        for (int i = 0; i < nd; i++)
            *o++ = dig[i];
    }
    *o = 0;
    return (int)(o - out);
}

/* "  -1,234.50e2 ", "$12.34", "(5)", "&HFF", "&O17", "1." ... */
HRESULT oa_parse_number(const char *s, double *d, long long *ival, BOOL *is_int)
{
    const char *p = s;
    int neg = 0, paren = 0;
    *is_int = FALSE;
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p == '(') {
        paren = 1;
        p++;
    }
    if (*p == '$')
        p++;
    if (*p == '-' || *p == '+') {
        neg = *p == '-';
        p++;
    }
    if (*p == '$')
        p++;
    while (*p == ' ')
        p++;
    if (p[0] == '&' && (p[1] == 'H' || p[1] == 'h' || p[1] == 'O' || p[1] == 'o')) {
        int base = (p[1] == 'H' || p[1] == 'h') ? 16 : 8;
        unsigned long long v = 0;
        int any = 0;
        p += 2;
        for (;; p++) {
            int c = *p, dv;
            if (c >= '0' && c <= '9')
                dv = c - '0';
            else if (base == 16 && c >= 'a' && c <= 'f')
                dv = c - 'a' + 10;
            else if (base == 16 && c >= 'A' && c <= 'F')
                dv = c - 'A' + 10;
            else
                break;
            if (dv >= base)
                return DISP_E_TYPEMISMATCH;
            v = v * base + dv;
            any = 1;
        }
        while (*p == ' ' || *p == '\t')
            p++;
        if (!any || *p)
            return DISP_E_TYPEMISMATCH;
        /* &H literals are 16- or 32-bit two's complement, like VB */
        long long sv = (long long)v;
        if (v <= 0xFFFF && v >= 0x8000)
            sv = (short)v;
        else if (v <= 0xFFFFFFFFull && v >= 0x80000000ull)
            sv = (int)(unsigned)v;
        if (neg)
            sv = -sv;
        *ival = sv;
        *d = (double)sv;
        *is_int = TRUE;
        return S_OK;
    }
    unsigned long long mant = 0;
    int ndig = 0, dexp = 0, anydig = 0, frac = 0, exp_seen = 0;
    BOOL exact = TRUE;
    for (;; p++) {
        if (*p >= '0' && *p <= '9') {
            anydig = 1;
            if (ndig < 19) {
                if (mant || *p != '0')
                    ndig++;
                mant = mant * 10 + (*p - '0');
                if (frac)
                    dexp--;
            } else {
                if (!frac)
                    dexp++;
                if (*p != '0')
                    exact = FALSE;
            }
        } else if (*p == ',' && !frac && anydig) {
            /* thousands separator */
        } else if (*p == '.' && !frac) {
            frac = 1;
        } else
            break;
    }
    if (!anydig)
        return DISP_E_TYPEMISMATCH;
    if ((*p == 'e' || *p == 'E' || *p == 'd' || *p == 'D') &&
        ((p[1] >= '0' && p[1] <= '9') || ((p[1] == '-' || p[1] == '+') && p[2] >= '0' && p[2] <= '9'))) {
        p++;
        int eneg = 0, ev = 0;
        if (*p == '-' || *p == '+')
            eneg = *p++ == '-';
        while (*p >= '0' && *p <= '9') {
            if (ev < 100000)
                ev = ev * 10 + (*p - '0');
            p++;
        }
        dexp += eneg ? -ev : ev;
        exp_seen = 1;
    }
    while (*p == ' ' || *p == '\t')
        p++;
    if (paren) {
        if (*p != ')')
            return DISP_E_TYPEMISMATCH;
        neg = !neg;
        p++;
        while (*p == ' ')
            p++;
    }
    if (*p == '-' && !neg && !paren) {
        /* trailing minus */
        neg = 1;
        p++;
        while (*p == ' ')
            p++;
    }
    if (*p)
        return DISP_E_TYPEMISMATCH;
    long double v = mant;
    if (dexp > 4000)
        v = mant ? 1e4000L : 0;
    else if (dexp < -4000)
        v = 0;
    else if (dexp > 0)
        v *= oa_pow10(dexp);
    else if (dexp < 0)
        v /= oa_pow10(-dexp);
    if (neg)
        v = -v;
    *d = (double)v;
    /* an exact integer? */
    if (exact && dexp >= 0 && dexp < 19 && !exp_seen) {
        long double iv = mant * oa_pow10(dexp);
        if (iv < 9.2233720368547758e18L) {
            unsigned long long u = mant;
            for (int i = 0; i < dexp; i++)
                u *= 10;
            *ival = neg ? -(long long)u : (long long)u;
            *is_int = TRUE;
        }
    } else if (exact && dexp < 0) {
        /* 12.000 is still an integer */
        unsigned long long div = 1;
        for (int i = 0; i < -dexp && i < 19; i++)
            div *= 10;
        if (-dexp < 19 && mant % div == 0) {
            *ival = (long long)(mant / div) * (neg ? -1 : 1);
            *is_int = TRUE;
        }
    }
    return S_OK;
}
