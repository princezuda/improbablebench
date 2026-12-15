/* Exact floating point <-> decimal conversion.
 *
 * double -> decimal: the binary value is expanded exactly with big integer
 * arithmetic; callers round the digit string the way the Visual C++ runtime
 * does (to 17 significant digits first, then half-up to the precision asked
 * for, so 0.5 prints as 1 and 2.5 as 3).
 *
 * decimal -> double: an extended precision estimate is corrected by exact
 * big integer comparison against the rounding midpoints, which gives the
 * correctly rounded (ties to even) result for any input length. */
#include "crt.h"

#define BN_LIMBS 280
typedef struct {
    int n;              /* limbs in use */
    u32 w[BN_LIMBS];    /* little endian */
} bn;

static void bn_set(bn *a, u64 v)
{
    a->n = 0;
    while (v) {
        a->w[a->n++] = (u32)v;
        v >>= 32;
    }
}

static void bn_mul_small(bn *a, u32 m)
{
    u64 carry = 0;
    for (int i = 0; i < a->n; i++) {
        u64 t = (u64)a->w[i] * m + carry;
        a->w[i] = (u32)t;
        carry = t >> 32;
    }
    if (carry && a->n < BN_LIMBS)
        a->w[a->n++] = (u32)carry;
}

static void bn_add_small(bn *a, u32 v)
{
    for (int i = 0; v && i < a->n; i++) {
        u64 t = (u64)a->w[i] + v;
        a->w[i] = (u32)t;
        v = (u32)(t >> 32);
    }
    if (v && a->n < BN_LIMBS)
        a->w[a->n++] = v;
}

static void bn_mul_pow5(bn *a, int k)
{
    while (k >= 13) {
        bn_mul_small(a, 1220703125u);   /* 5^13 */
        k -= 13;
    }
    static const u32 p5[13] = { 1, 5, 25, 125, 625, 3125, 15625, 78125, 390625, 1953125, 9765625, 48828125,
                                244140625 };
    if (k > 0)
        bn_mul_small(a, p5[k]);
}

static void bn_shl(bn *a, int k)
{
    if (!a->n || k <= 0)
        return;
    int words = k / 32, bits = k % 32;
    if (a->n + words + 1 > BN_LIMBS)
        words = BN_LIMBS - a->n - 1;
    if (bits) {
        u32 carry = 0;
        for (int i = 0; i < a->n; i++) {
            u32 v = a->w[i];
            a->w[i] = (v << bits) | carry;
            carry = v >> (32 - bits);
        }
        if (carry)
            a->w[a->n++] = carry;
    }
    if (words) {
        for (int i = a->n - 1; i >= 0; i--)
            a->w[i + words] = a->w[i];
        for (int i = 0; i < words; i++)
            a->w[i] = 0;
        a->n += words;
    }
}

static int bn_cmp(const bn *a, const bn *b)
{
    if (a->n != b->n)
        return a->n > b->n ? 1 : -1;
    for (int i = a->n - 1; i >= 0; i--)
        if (a->w[i] != b->w[i])
            return a->w[i] > b->w[i] ? 1 : -1;
    return 0;
}

/* divide by d in place, return the remainder */
static u32 bn_divmod_small(bn *a, u32 d)
{
    u64 rem = 0;
    for (int i = a->n - 1; i >= 0; i--) {
        u64 cur = (rem << 32) | a->w[i];
        u32 q;
        u32 r;
        /* 64/32 division that cannot overflow because rem < d */
        u32 hi = (u32)(cur >> 32), lo = (u32)cur;
        __asm__("divl %4" : "=a"(q), "=d"(r) : "a"(lo), "d"(hi), "rm"(d));
        a->w[i] = q;
        rem = r;
    }
    while (a->n && !a->w[a->n - 1])
        a->n--;
    return (u32)rem;
}

/* decimal digits of a big integer, most significant first; returns count */
static int bn_to_dec(bn *a, char *out, int max)
{
    char tmp[900];
    int n = 0;
    if (!a->n) {
        out[0] = '0';
        return 1;
    }
    while (a->n) {
        u32 r = bn_divmod_small(a, 1000000000u);
        for (int i = 0; i < 9; i++) {
            if (n < (int)sizeof tmp)
                tmp[n++] = '0' + r % 10;
            r /= 10;
        }
    }
    while (n > 1 && tmp[n - 1] == '0')
        n--;
    int k = 0;
    while (n > 0 && k < max)
        out[k++] = tmp[--n];
    return k;
}

typedef union {
    double d;
    u64 u;
} dbits;

void crt_double_to_dec(double v, struct crt_dec *d)
{
    dbits b;
    b.d = v;
    int exp = (int)((b.u >> 52) & 0x7FF);
    u64 frac = b.u & 0xFFFFFFFFFFFFFULL;
    d->neg = (int)(b.u >> 63);
    d->special = 0;
    if (exp == 0x7FF) {
        if (!frac)
            d->special = 1;
        else if (d->neg && frac == 0x8000000000000ULL)
            d->special = 4;
        else if (frac & 0x8000000000000ULL)
            d->special = 2;
        else
            d->special = 3;
        d->ndig = 0;
        d->exp10 = 1;
        return;
    }
    if (!exp && !frac) {
        d->dig[0] = '0';
        d->ndig = 1;
        d->exp10 = 1;
        return;
    }
    u64 m;
    int e2;
    if (exp) {
        m = frac | (1ULL << 52);
        e2 = exp - 1075;
    } else {
        m = frac;
        e2 = -1074;
    }
    /* strip trailing zero bits so the big numbers stay small */
    while (!(m & 1)) {
        m >>= 1;
        e2++;
    }
    bn a;
    bn_set(&a, m);
    int n;
    if (e2 >= 0) {
        bn_shl(&a, e2);
        n = bn_to_dec(&a, d->dig, sizeof d->dig);
        d->exp10 = n;
    } else {
        bn_mul_pow5(&a, -e2);
        n = bn_to_dec(&a, d->dig, sizeof d->dig);
        d->exp10 = n + e2;
    }
    while (n > 1 && d->dig[n - 1] == '0')
        n--;
    d->ndig = n;
}

/* keep nd significant digits, rounding half up on the digit string */
void crt_dec_round(struct crt_dec *d, int nd)
{
    if (d->special)
        return;
    if (nd < 0) {
        d->dig[0] = '0';
        d->ndig = 1;
        d->exp10 = 1;
        d->special = 0;
        return;
    }
    if (nd >= d->ndig)
        return;
    int up = d->dig[nd] >= '5';
    d->ndig = nd;
    if (up) {
        int i = nd - 1;
        while (i >= 0 && d->dig[i] == '9') {
            d->dig[i] = '0';
            i--;
        }
        if (i >= 0)
            d->dig[i]++;
        else {
            /* 999 -> 1000 */
            d->dig[0] = '1';
            if (nd == 0)
                d->ndig = 1;
            for (int k = 1; k < d->ndig; k++)
                d->dig[k] = '0';
            d->exp10++;
        }
    }
    if (d->ndig == 0) {
        d->dig[0] = '0';
        d->ndig = 1;
        d->exp10 = 1;
        return;
    }
    while (d->ndig > 1 && d->dig[d->ndig - 1] == '0')
        d->ndig--;
}

/* ------------------------------------------------------------------ decimal -> double */
static long double pow10_approx(int e)
{
    long double r = 1.0L, p = 10.0L;
    int neg = e < 0;
    unsigned u = neg ? -e : e;
    while (u) {
        if (u & 1)
            r *= p;
        p *= p;
        u >>= 1;
    }
    return neg ? 1.0L / r : r;
}

/* compare D*10^E (digits given) with K*2^s */
static int cmp_dec_bin(const char *dig, int nd, int E, u64 K, int s)
{
    bn a, bb;
    a.n = 0;
    for (int i = 0; i < nd; i += 9) {
        u32 chunk = 0, mul = 1;
        for (int k = i; k < nd && k < i + 9; k++) {
            chunk = chunk * 10 + (dig[k] - '0');
            mul *= 10;
        }
        bn_mul_small(&a, mul);
        if (!a.n)
            bn_set(&a, chunk);
        else
            bn_add_small(&a, chunk);
    }
    bn_set(&bb, K);
    if (E >= 0) {
        bn_mul_pow5(&a, E);
        bn_shl(&a, E);
    } else {
        bn_mul_pow5(&bb, -E);
        bn_shl(&bb, -E);
    }
    if (s >= 0)
        bn_shl(&bb, s);
    else
        bn_shl(&a, -s);
    return bn_cmp(&a, &bb);
}

static void decompose(double x, u64 *m, int *e2)
{
    dbits b;
    b.d = x;
    int exp = (int)((b.u >> 52) & 0x7FF);
    u64 frac = b.u & 0xFFFFFFFFFFFFFULL;
    if (exp) {
        *m = frac | (1ULL << 52);
        *e2 = exp - 1075;
    } else {
        *m = frac;
        *e2 = -1074;
    }
}

static double next_up(double x)
{
    dbits b;
    b.d = x;
    b.u++;
    return b.d;
}

static double next_down(double x)
{
    dbits b;
    b.d = x;
    if (b.u == 0)
        return 0.0;
    b.u--;
    return b.d;
}

/* value = 0.dig * 10^exp10 ; digits have no leading zeros */
double crt_make_double(const char *digits, int ndig, int exp10, int neg, int *range_err)
{
    char dig[800];
    int nd = 0;
    int sticky = 0;
    *range_err = 0;
    for (int i = 0; i < ndig; i++) {
        if (nd == 0 && digits[i] == '0') {
            exp10--;
            continue;
        }
        if (nd < 780)
            dig[nd++] = digits[i];
        else if (digits[i] != '0')
            sticky = 1;
    }
    while (nd > 0 && dig[nd - 1] == '0')
        nd--;
    dbits r;
    if (!nd) {
        r.u = neg ? 0x8000000000000000ULL : 0;
        return r.d;
    }
    if (sticky)
        dig[nd++] = '1';
    /* value = D * 10^E where D is the integer of the digit string */
    int E = exp10 - nd;
    if (exp10 > 310) {
        *range_err = 1;
        r.u = neg ? 0xFFF0000000000000ULL : 0x7FF0000000000000ULL;
        return r.d;
    }
    if (exp10 < -324) {
        *range_err = 1;
        r.u = neg ? 0x8000000000000000ULL : 0;
        return r.d;
    }
    /* estimate with the x87 at full 64-bit precision */
    unsigned short cw, cw64;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    cw64 = (cw & ~0x0F00) | 0x0300;
    __asm__ volatile("fldcw %0" ::"m"(cw64));
    u64 lead = 0;
    int nl = nd < 19 ? nd : 19;
    for (int i = 0; i < nl; i++)
        lead = lead * 10 + (dig[i] - '0');
    long double est = (long double)lead * pow10_approx(E + (nd - nl));
    double x = (double)est;
    __asm__ volatile("fldcw %0" ::"m"(cw));
    dbits xb;
    xb.d = x;
    if ((xb.u & 0x7FF0000000000000ULL) == 0x7FF0000000000000ULL)
        xb.u = 0x7FEFFFFFFFFFFFFFULL;
    if (xb.u == 0)
        xb.u = 1;
    x = xb.d;
    for (int iter = 0; iter < 200; iter++) {
        u64 m;
        int e2;
        dbits t;
        decompose(x, &m, &e2);
        t.d = x;
        int c = cmp_dec_bin(dig, nd, E, 2 * m + 1, e2 - 1);
        if (c > 0 || (c == 0 && (m & 1))) {
            if (t.u == 0x7FEFFFFFFFFFFFFFULL) {
                *range_err = 1;
                r.u = neg ? 0xFFF0000000000000ULL : 0x7FF0000000000000ULL;
                return r.d;
            }
            x = next_up(x);
            if (c == 0)
                break;
            continue;
        }
        if (c == 0)
            break;
        int lc;
        if (m == (1ULL << 52) && e2 > -1074)
            lc = cmp_dec_bin(dig, nd, E, 4 * m - 1, e2 - 2);
        else
            lc = cmp_dec_bin(dig, nd, E, 2 * m - 1, e2 - 1);
        if (lc < 0 || (lc == 0 && (m & 1))) {
            x = next_down(x);
            if (x == 0.0) {
                *range_err = 1;
                break;
            }
            if (lc == 0)
                break;
            continue;
        }
        break;
    }
    r.d = x;
    if (neg)
        r.u |= 0x8000000000000000ULL;
    return r.d;
}

/* parse a decimal floating point number the way strtod does; works on
 * narrow or wide text through the accessor */
typedef int (*chget)(const void *s, int i);
static int getn(const void *s, int i) { return ((const unsigned char *)s)[i]; }
static int getw(const void *s, int i) { return ((const wchar_t *)s)[i]; }

static double parse_float(const void *s, chget g, int *endidx, int *range_err)
{
    int i = 0;
    *range_err = 0;
    while (1) {
        int c = g(s, i);
        if (c == ' ' || (c >= 9 && c <= 13))
            i++;
        else
            break;
    }
    int neg = 0;
    if (g(s, i) == '+' || g(s, i) == '-') {
        neg = g(s, i) == '-';
        i++;
    }
    char dig[800];
    int nd = 0, exp10 = 0, any = 0, sticky = 0, seenpoint = 0, lead = 1;
    for (;; i++) {
        int c = g(s, i);
        if (c >= '0' && c <= '9') {
            any = 1;
            if (c == '0' && lead) {
                if (seenpoint)
                    exp10--;
                continue;
            }
            lead = 0;
            if (nd < 790)
                dig[nd++] = (char)c;
            else if (c != '0')
                sticky = 1;
            if (!seenpoint)
                exp10++;
        } else if (c == '.' && !seenpoint) {
            seenpoint = 1;
        } else
            break;
    }
    if (!any) {
        *endidx = 0;
        return 0.0;
    }
    /* digits beyond the buffer before the point still scale the value */
    int c = g(s, i);
    if (c == 'e' || c == 'E' || c == 'd' || c == 'D') {
        int j = i + 1, eneg = 0, ev = 0, edig = 0;
        if (g(s, j) == '+' || g(s, j) == '-') {
            eneg = g(s, j) == '-';
            j++;
        }
        while (g(s, j) >= '0' && g(s, j) <= '9') {
            if (ev < 100000)
                ev = ev * 10 + (g(s, j) - '0');
            j++;
            edig = 1;
        }
        if (edig) {
            i = j;
            exp10 += eneg ? -ev : ev;
        }
    }
    *endidx = i;
    if (sticky && nd < 800)
        dig[nd++] = '1';
    return crt_make_double(dig, nd, exp10, neg, range_err);
}

double crt_strtod(const char *s, char **end, int *range_err)
{
    int e;
    double v = parse_float(s, getn, &e, range_err);
    if (end)
        *end = (char *)s + e;
    return v;
}

double crt_wcstod(const wchar_t *s, wchar_t **end, int *range_err)
{
    int e;
    double v = parse_float(s, getw, &e, range_err);
    if (end)
        *end = (wchar_t *)s + e;
    return v;
}

double strtod(const char *s, char **end)
{
    int re;
    double v = crt_strtod(s, end, &re);
    if (re)
        errno = ERANGE;
    return v;
}

double wcstod(const wchar_t *s, wchar_t **end)
{
    int re;
    double v = crt_wcstod(s, end, &re);
    if (re)
        errno = ERANGE;
    return v;
}

double atof(const char *s)
{
    int re;
    return crt_strtod(s, NULL, &re);
}

double _wtof(const wchar_t *s)
{
    int re;
    return crt_wcstod(s, NULL, &re);
}

/* _atodbl/_atoflt style helpers used by some programs */
typedef struct { double x; } CRT_DOUBLE;
typedef struct { float f; } CRT_FLOAT;
int _atodbl(CRT_DOUBLE *r, char *s)
{
    int re;
    r->x = crt_strtod(s, NULL, &re);
    return re ? (r->x == 0.0 ? 4 /* _UNDERFLOW */ : 3 /* _OVERFLOW */) : 0;
}
int _atoflt(CRT_FLOAT *r, char *s)
{
    int re;
    double d = crt_strtod(s, NULL, &re);
    r->f = (float)d;
    return re ? (d == 0.0 ? 4 : 3) : 0;
}

/* ------------------------------------------------------------------ ecvt / fcvt / gcvt */
/* digits for _ecvt (fmode 0: ndigits significant) or _fcvt (fmode 1:
 * ndigits after the point); MSVC semantics: 17 significant digits at most
 * carry information, the rest are zeros */
char *crt_ecvt_buf(double v, int ndigits, int *decpt, int *sign, int fmode, char *buf, int bufsz)
{
    struct crt_dec d;
    crt_double_to_dec(v, &d);
    *sign = d.neg;
    if (d.special) {
        /* the runtime shows 1#INF / 1#QNAN / 1#SNAN / 1#IND as digits */
        const char *t = d.special == 1 ? "1#INF" : d.special == 2 ? "1#QNAN" : d.special == 3 ? "1#SNAN" : "1#IND";
        int k = 0;
        for (; t[k] && k < bufsz - 1; k++)
            buf[k] = t[k];
        int want = fmode ? ndigits + 1 : ndigits;
        while (k < want && k < bufsz - 1)
            buf[k++] = '0';
        buf[k] = 0;
        *decpt = 1;
        return buf;
    }
    if (d.ndig > 17)
        crt_dec_round(&d, 17);
    int nd = fmode ? d.exp10 + ndigits : ndigits;
    if (nd > bufsz - 1)
        nd = bufsz - 1;
    int is_zero = d.ndig == 1 && d.dig[0] == '0';
    if (nd < 0 || (fmode && nd == 0 && d.dig[0] < '5') || (fmode && is_zero && nd <= 0)) {
        buf[0] = 0;
        *decpt = fmode ? -ndigits : d.exp10;
        if (is_zero)
            *decpt = 0;
        return buf;
    }
    if (nd == 0) {
        /* rounds up to one unit at the last kept position */
        buf[0] = '1';
        buf[1] = 0;
        *decpt = d.exp10 + 1;
        return buf;
    }
    crt_dec_round(&d, nd);
    if (fmode) {
        nd = d.exp10 + ndigits;     /* rounding may have added a digit */
        if (nd > bufsz - 1)
            nd = bufsz - 1;
    }
    int k = 0;
    for (; k < nd; k++)
        buf[k] = k < d.ndig ? d.dig[k] : '0';
    buf[k] = 0;
    *decpt = is_zero ? 0 : d.exp10;
    return buf;
}

char *_ecvt(double v, int ndigits, int *decpt, int *sign)
{
    char *b = crt_td()->cvtbuf;
    if (ndigits < 0)
        ndigits = 0;
    return crt_ecvt_buf(v, ndigits, decpt, sign, 0, b, 350);
}

char *_fcvt(double v, int ndigits, int *decpt, int *sign)
{
    char *b = crt_td()->cvtbuf;
    return crt_ecvt_buf(v, ndigits, decpt, sign, 1, b, 350);
}

char *_gcvt(double v, int ndigits, char *buf)
{
    struct crt_dec d;
    char *p = buf;
    crt_double_to_dec(v, &d);
    if (d.neg)
        *p++ = '-';
    if (ndigits < 1)
        ndigits = 1;
    if (d.special) {
        const char *t = d.special == 1 ? "1.#INF" : d.special == 2 ? "1.#QNAN" : d.special == 3 ? "1.#SNAN" : "1.#IND";
        strcpy(p, t);
        return buf;
    }
    if (d.ndig > 17)
        crt_dec_round(&d, 17);
    crt_dec_round(&d, ndigits);
    int is_zero = d.ndig == 1 && d.dig[0] == '0';
    int mag = is_zero ? 0 : d.exp10 - 1;
    if (mag < -1 || mag > ndigits - 1) {
        *p++ = d.dig[0];
        *p++ = '.';
        for (int i = 1; i < d.ndig; i++)
            *p++ = d.dig[i];
        *p++ = 'e';
        *p++ = mag < 0 ? '-' : '+';
        int m = mag < 0 ? -mag : mag;
        *p++ = '0' + m / 100;
        *p++ = '0' + m / 10 % 10;
        *p++ = '0' + m % 10;
        *p = 0;
        return buf;
    }
    if (mag < 0) {
        *p++ = '0';
        *p++ = '.';
        for (int i = 0; i < -mag - 1; i++)
            *p++ = '0';
        for (int i = 0; i < d.ndig; i++)
            *p++ = d.dig[i];
    } else {
        for (int i = 0; i <= mag; i++)
            *p++ = i < d.ndig ? d.dig[i] : '0';
        *p++ = '.';
        for (int i = mag + 1; i < d.ndig; i++)
            *p++ = d.dig[i];
    }
    *p = 0;
    return buf;
}
