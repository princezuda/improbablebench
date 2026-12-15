/* Numbers: elementary functions written from scratch (no libm), decimal
 * formatting with the BASIC PRINT rules, and numeric literal parsing. */
#include "qb.h"

typedef union { double d; uint64_t u; } DU;

#define QB_PI 3.14159265358979323846
#define LN2_HI 6.93147180369123816490e-01
#define LN2_LO 1.90821492927058770002e-10
#define SQRT2 1.41421356237309504880

int qb_isnan(double x) { DU a; a.d = x; return ((a.u >> 52) & 0x7ff) == 0x7ff && (a.u & 0xfffffffffffffULL); }
int qb_isinf(double x) { DU a; a.d = x; return ((a.u >> 52) & 0x7ff) == 0x7ff && !(a.u & 0xfffffffffffffULL); }
double qb_fabs(double x) { return x < 0 ? -x : x; }

double qb_trunc(double x)
{
    if (qb_fabs(x) >= 4503599627370496.0 || qb_isnan(x))
        return x;
    return (double)(long long)x;
}

double qb_floor(double x)
{
    if (qb_fabs(x) >= 4503599627370496.0 || qb_isnan(x))
        return x;
    long long i = (long long)x;
    if (x < 0 && (double)i != x)
        i--;
    return (double)i;
}

double qb_round_even(double x)
{
    double r = qb_floor(x);
    double d = x - r;
    if (d > 0.5)
        return r + 1;
    if (d < 0.5)
        return r;
    /* exactly halfway: round to even */
    long long i = (long long)r;
    return (i & 1) ? r + 1 : r;
}

float qb_tosingle(double x) { return (float)x; }

static double scale2(double x, int k)
{
    DU p;
    while (k > 1000) {
        p.u = (uint64_t)(1000 + 1023) << 52;
        x *= p.d;
        k -= 1000;
    }
    while (k < -1000) {
        p.u = (uint64_t)(-1000 + 1023) << 52;
        x *= p.d;
        k += 1000;
    }
    p.u = (uint64_t)(k + 1023) << 52;
    return x * p.d;
}

double qb_sqrt(double x)
{
    if (x <= 0 || qb_isinf(x) || qb_isnan(x))
        return x <= 0 ? 0 : x;
    DU a;
    a.d = x;
    int e = (int)((a.u >> 52) & 0x7ff) - 1023;
    double y = scale2(1.0, e / 2);
    if (e == -1023)
        y = 1e-160;
    for (int i = 0; i < 9; i++)
        y = 0.5 * (y + x / y);
    return y;
}

double qb_exp(double x)
{
    if (qb_isnan(x))
        return x;
    if (x > 709.78)
        return 1e308 * 10.0;
    if (x < -745.2)
        return 0;
    double k = qb_round_even(x / (LN2_HI + LN2_LO));
    double r = x - k * LN2_HI - k * LN2_LO;
    double s = 1, t = 1;
    for (int i = 1; i <= 15; i++) {
        t *= r / i;
        s += t;
    }
    return scale2(s, (int)k);
}

double qb_log(double x)
{
    if (x <= 0)
        return 0;
    DU a;
    a.d = x;
    int e = (int)((a.u >> 52) & 0x7ff) - 1023;
    if (e == -1023) {           /* subnormal */
        a.d = x * 18014398509481984.0;  /* 2^54 */
        e = (int)((a.u >> 52) & 0x7ff) - 1023 - 54;
    }
    a.u = (a.u & 0x000fffffffffffffULL) | 0x3ff0000000000000ULL;
    double m = a.d;
    if (m > SQRT2) {
        m *= 0.5;
        e++;
    }
    double f = (m - 1) / (m + 1), f2 = f * f, s = 0, t = f;
    for (int k = 1; k <= 25; k += 2) {
        s += t / k;
        t *= f2;
    }
    return 2 * s + e * LN2_LO + e * LN2_HI;
}

static double sin_kernel(double x)
{
    double x2 = x * x;
    /* x - x^3/3! + x^5/5! ... in Horner form */
    double p = 1.0 / 355687428096000.0;          /* 1/17! */
    p = -1.0 / 1307674368000.0 + x2 * p;         /* 1/15! */
    p = 1.0 / 6227020800.0 + x2 * p;             /* 1/13! */
    p = -1.0 / 39916800.0 + x2 * p;              /* 1/11! */
    p = 1.0 / 362880.0 + x2 * p;                 /* 1/9! */
    p = -1.0 / 5040.0 + x2 * p;
    p = 1.0 / 120.0 + x2 * p;
    p = -1.0 / 6.0 + x2 * p;
    return x + x * x2 * p;
}

static double cos_kernel(double x)
{
    double x2 = x * x;
    double p = 1.0 / 6402373705728000.0;         /* 1/18! */
    p = -1.0 / 20922789888000.0 + x2 * p;        /* 1/16! */
    p = 1.0 / 87178291200.0 + x2 * p;            /* 1/14! */
    p = -1.0 / 479001600.0 + x2 * p;             /* 1/12! */
    p = 1.0 / 3628800.0 + x2 * p;
    p = -1.0 / 40320.0 + x2 * p;
    p = 1.0 / 720.0 + x2 * p;
    p = -1.0 / 24.0 + x2 * p;
    p = 0.5 - x2 * p;
    return 1.0 - x2 * p;
}

static double reduce(double x, int *q)
{
    const double pio2_1 = 1.57079632673412561417e+00;
    const double pio2_2 = 6.07710050630396597660e-11;
    const double pio2_3 = 2.02226624879595063154e-21;
    double k = qb_round_even(x * (2.0 / QB_PI));
    *q = (int)((long long)qb_fmod(k, 4.0)) & 3;
    return x - k * pio2_1 - k * pio2_2 - k * pio2_3;
}

double qb_fmod(double x, double y)
{
    if (y == 0)
        return 0;
    double q = qb_trunc(x / y);
    double r = x - q * y;
    if (qb_fabs(r) >= qb_fabs(y))
        r = 0;
    return r;
}

double qb_sin(double x)
{
    if (qb_isnan(x) || qb_isinf(x) || qb_fabs(x) > 1e15)
        return 0;
    int q;
    double r = reduce(x, &q);
    switch (q) {
    case 0: return sin_kernel(r);
    case 1: return cos_kernel(r);
    case 2: return -sin_kernel(r);
    default: return -cos_kernel(r);
    }
}

double qb_cos(double x)
{
    if (qb_isnan(x) || qb_isinf(x) || qb_fabs(x) > 1e15)
        return 1;
    int q;
    double r = reduce(x, &q);
    switch (q) {
    case 0: return cos_kernel(r);
    case 1: return -sin_kernel(r);
    case 2: return -cos_kernel(r);
    default: return sin_kernel(r);
    }
}

double qb_tan(double x)
{
    double c = qb_cos(x);
    if (c == 0)
        c = 1e-300;
    return qb_sin(x) / c;
}

double qb_atan(double x)
{
    if (qb_isnan(x))
        return x;
    int neg = x < 0;
    if (neg)
        x = -x;
    int inv = 0, add = 0;
    if (x > 1) {
        x = 1 / x;
        inv = 1;
    }
    const double SQRT3 = 1.73205080756887729353;
    if (x > 0.26794919243112270) {
        x = (x * SQRT3 - 1) / (SQRT3 + x);
        add = 1;
    }
    double x2 = x * x, s = 0, t = x;
    for (int k = 1; k <= 41; k += 2) {
        s += ((k >> 1) & 1) ? -t / k : t / k;
        t *= x2;
    }
    if (add)
        s += QB_PI / 6;
    if (inv)
        s = QB_PI / 2 - s;
    return neg ? -s : s;
}

double qb_atan2(double y, double x)
{
    if (x > 0)
        return qb_atan(y / x);
    if (x < 0)
        return y >= 0 ? qb_atan(y / x) + QB_PI : qb_atan(y / x) - QB_PI;
    return y > 0 ? QB_PI / 2 : y < 0 ? -QB_PI / 2 : 0;
}

double qb_pow(double x, double y, int *err)
{
    *err = 0;
    if (y == 0)
        return 1;
    if (y == qb_trunc(y) && qb_fabs(y) < 2147483648.0) {
        long long n = (long long)y;
        int neg = n < 0;
        if (neg)
            n = -n;
        if (x == 0) {
            if (neg) {
                *err = E_DIVZERO;
                return 0;
            }
            return 0;
        }
        double r = 1, b = x;
        while (n) {
            if (n & 1)
                r *= b;
            b *= b;
            n >>= 1;
        }
        return neg ? 1 / r : r;
    }
    if (x < 0) {
        *err = E_ILLFUNC;
        return 0;
    }
    if (x == 0)
        return y > 0 ? 0 : (*err = E_DIVZERO, 0);
    return qb_exp(y * qb_log(x));
}

/* ------------------------------------------------------------- formatting */
static long double pow10l(int k)
{
    long double r = 1, b = 10;
    int neg = k < 0;
    if (neg)
        k = -k;
    while (k) {
        if (k & 1)
            r *= b;
        b *= b;
        k >>= 1;
    }
    return neg ? 1 / r : r;
}

/* prec significant digits of |v| into digits (no terminator); *exp10 is the
 * exponent of the first digit (v = d.ddd x 10^exp10). Returns the number of
 * digits kept after dropping trailing zeros (at least 1). */
int fmt_digits(double v, int prec, char *digits, int *exp10)
{
    long double x = v < 0 ? -(long double)v : (long double)v;
    if (x == 0) {
        digits[0] = '0';
        *exp10 = 0;
        return 1;
    }
    DU a;
    a.d = (double)x;
    int be = (int)((a.u >> 52) & 0x7ff) - 1023;
    int e = (int)(be * 0.30102999566398119521);
    long double y = x / pow10l(e);
    while (y >= 10) {
        y /= 10;
        e++;
    }
    while (y < 1) {
        y *= 10;
        e--;
    }
    long double sc = y * pow10l(prec - 1);
    long long n = (long long)(sc + 0.5L);
    long long lim = 1;
    for (int i = 0; i < prec; i++)
        lim *= 10;
    if (n >= lim) {
        n = (n + 5) / 10;
        e++;
    }
    for (int i = prec - 1; i >= 0; i--) {
        digits[i] = (char)('0' + (int)(n % 10));
        n /= 10;
    }
    int nd = prec;
    while (nd > 1 && digits[nd - 1] == '0')
        nd--;
    *exp10 = e;
    return nd;
}

/* forprint: 1 = PRINT (sign/space before, space after), 0 = STR$ (sign or
 * space before), 2 = bare (no leading space, used by WRITE and INPUT echo) */
int fmt_number(double v, int t, char *out, int forprint)
{
    int k = 0;
    if (t == T_INT || t == T_LNG) {
        long long iv = (long long)v;
        if (iv >= 0 && forprint != 2)
            out[k++] = ' ';
        k += qb_itoa(iv, out + k);
        if (forprint == 1)
            out[k++] = ' ';
        out[k] = 0;
        return k;
    }
    int prec = t == T_DBL ? 16 : 7;
    if (t == T_SNG)
        v = qb_tosingle(v);
    if (v < 0)
        out[k++] = '-';
    else if (forprint != 2)
        out[k++] = ' ';
    char d[20];
    int e, nd = fmt_digits(v, prec, d, &e);
    if (v == 0) {
        out[k++] = '0';
    } else if (e >= 0 && e + 1 <= prec) {
        for (int i = 0; i <= e; i++)
            out[k++] = i < nd ? d[i] : '0';
        if (nd > e + 1) {
            out[k++] = '.';
            for (int i = e + 1; i < nd; i++)
                out[k++] = d[i];
        }
    } else if (e < 0 && (-e - 1) + nd <= prec) {
        out[k++] = '.';
        for (int i = 0; i < -e - 1; i++)
            out[k++] = '0';
        for (int i = 0; i < nd; i++)
            out[k++] = d[i];
    } else {
        out[k++] = d[0];
        if (nd > 1) {
            out[k++] = '.';
            for (int i = 1; i < nd; i++)
                out[k++] = d[i];
        }
        out[k++] = t == T_DBL ? 'D' : 'E';
        out[k++] = e < 0 ? '-' : '+';
        int ae = e < 0 ? -e : e;
        if (ae >= 100)
            out[k++] = (char)('0' + ae / 100);
        out[k++] = (char)('0' + (ae / 10) % 10);
        out[k++] = (char)('0' + ae % 10);
    }
    if (forprint == 1)
        out[k++] = ' ';
    out[k] = 0;
    return k;
}

/* ---------------------------------------------------------------- parsing */
static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c = qb_toupper(c);
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Parses a number the way VAL does (blanks are ignored). *type receives the
 * natural type of a literal. Returns the value; *used the characters consumed. */
double parse_number(const char *s, int n, int *used, int *type)
{
    int i = 0;
    int neg = 0;
    *type = T_SNG;
    while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n'))
        i++;
    if (i < n && (s[i] == '-' || s[i] == '+')) {
        neg = s[i] == '-';
        i++;
    }
    while (i < n && (s[i] == ' ' || s[i] == '\t'))
        i++;
    if (i < n && s[i] == '&') {
        int base = 8;
        i++;
        if (i < n && qb_toupper(s[i]) == 'H') {
            base = 16;
            i++;
        } else if (i < n && qb_toupper(s[i]) == 'O')
            i++;
        else if (i < n && qb_toupper(s[i]) == 'B') {
            base = 2;
            i++;
        }
        uint64_t v = 0;
        int nd = 0;
        while (i < n) {
            int d = hexval((unsigned char)s[i]);
            if (d < 0 || d >= base)
                break;
            v = v * base + d;
            nd++;
            i++;
        }
        int lng = 0;
        if (i < n && s[i] == '&') {
            lng = 1;
            i++;
        } else if (i < n && s[i] == '%')
            i++;
        double r;
        if (!lng && v <= 0xFFFF) {
            *type = T_INT;
            r = (double)(int16_t)(uint16_t)v;
        } else {
            *type = T_LNG;
            r = (double)(int32_t)(uint32_t)v;
        }
        *used = i;
        return neg ? -r : r;
    }
    uint64_t mant = 0;
    int nsig = 0, dexp = 0, digits = 0, dot = 0, sawexp = 0, dbl = 0;
    int start = i;
    while (i < n) {
        char c = s[i];
        if (c == ' ' || c == '\t') {
            i++;
            continue;
        }
        if (qb_isdigit(c)) {
            digits++;
            if (mant == 0 && c == '0') {
                if (dot)
                    dexp--;
            } else if (nsig < 19) {
                mant = mant * 10 + (c - '0');
                nsig++;
                if (dot)
                    dexp--;
            } else if (!dot)
                dexp++;
            i++;
        } else if (c == '.' && !dot) {
            dot = 1;
            i++;
        } else
            break;
    }
    if (!digits) {
        *used = start > 0 && neg ? start : i;
        *used = i;
        *type = T_INT;
        return 0;
    }
    if (i < n && (qb_toupper(s[i]) == 'E' || qb_toupper(s[i]) == 'D')) {
        int j = i + 1, en = 0, eneg = 0, ed = 0;
        if (j < n && (s[j] == '+' || s[j] == '-')) {
            eneg = s[j] == '-';
            j++;
        }
        while (j < n && (qb_isdigit(s[j]) || s[j] == ' ')) {
            if (s[j] != ' ') {
                if (en < 10000)
                    en = en * 10 + (s[j] - '0');
                ed++;
            }
            j++;
        }
        sawexp = 1;
        dbl = qb_toupper(s[i]) == 'D';
        dexp += eneg ? -en : en;
        i = j;
    }
    long double v = (long double)mant;
    if (dexp)
        v *= pow10l(dexp);
    double r = (double)v;
    /* natural type */
    if (dbl)
        *type = T_DBL;
    else if (sawexp)
        *type = nsig > 7 ? T_DBL : T_SNG;
    else if (!dot && r <= 32767)
        *type = T_INT;
    else if (!dot && r <= 2147483647.0)
        *type = T_LNG;
    else
        *type = nsig > 7 ? T_DBL : T_SNG;
    *used = i;
    return neg ? -r : r;
}
