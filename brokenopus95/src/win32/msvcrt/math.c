/* Math library on the x87, with the domain/range reporting of the Visual C++
 * runtime (errno plus the user's _matherr when one is registered) and the
 * floating point control/status word interface. */
#include "crt.h"

typedef union {
    double d;
    u64 u;
} dbl;

double _HUGE = __builtin_huge_val();

#define _DOMAIN 1
#define _SING 2
#define _OVERFLOW 3
#define _UNDERFLOW 4
#define _TLOSS 5
#define _PLOSS 6

struct exception_info {
    int type;
    char *name;
    double arg1, arg2, retval;
};

static int(CDECL *user_matherr)(struct exception_info *);

void __setusermatherr(int(CDECL *f)(struct exception_info *)) { user_matherr = f; }
int _matherr(struct exception_info *e) { return 0; }

static double math_err(int type, const char *name, double a1, double a2, double ret)
{
    if (user_matherr) {
        struct exception_info e = { type, (char *)name, a1, a2, ret };
        if (user_matherr(&e))
            return e.retval;
        ret = e.retval;
    }
    errno = (type == _DOMAIN || type == _TLOSS) ? EDOM : ERANGE;
    return ret;
}

static inline double indef(void)
{
    dbl v;
    v.u = 0xFFF8000000000000ULL;
    return v.d;
}
static inline double inf(void) { return __builtin_huge_val(); }
static inline int is_nan(double x)
{
    dbl v = { x };
    return (v.u & 0x7FF0000000000000ULL) == 0x7FF0000000000000ULL && (v.u & 0xFFFFFFFFFFFFFULL);
}
static inline int is_inf(double x)
{
    dbl v = { x };
    return (v.u & 0x7FFFFFFFFFFFFFFFULL) == 0x7FF0000000000000ULL;
}
static inline int sign_of(double x)
{
    dbl v = { x };
    return (int)(v.u >> 63);
}

/* run x87 code at full 64-bit precision */
static inline unsigned short fpu_ext_begin(void)
{
    unsigned short cw, ncw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    ncw = (cw & ~0x0F00) | 0x0300;     /* 64-bit precision, round to nearest */
    __asm__ volatile("fldcw %0" ::"m"(ncw));
    return cw;
}
static inline void fpu_ext_end(unsigned short cw) { __asm__ volatile("fldcw %0" ::"m"(cw)); }

static inline long double x_fabs(long double x) { return x < 0 ? -x : x; }
static inline long double x_sqrt(long double x)
{
    __asm__("fsqrt" : "+t"(x));
    return x;
}
static inline long double x_atan2(long double y, long double x)
{
    long double r;
    __asm__("fpatan" : "=t"(r) : "0"(x), "u"(y) : "st(1)");
    return r;
}
/* 2^t for any t */
static long double x_exp2(long double t)
{
    long double ip, r;
    __asm__("frndint" : "=t"(ip) : "0"(t));
    long double f = t - ip;
    __asm__("f2xm1" : "=t"(r) : "0"(f));
    r += 1.0L;
    __asm__("fscale" : "=t"(r) : "0"(r), "u"(ip));
    return r;
}
static long double x_log2(long double x)
{
    long double r;
    __asm__("fyl2x" : "=t"(r) : "0"(x), "u"(1.0L) : "st(1)");
    return r;
}
#define LOG2E 1.44269504088896340735992468100189214L
#define LN2 0.693147180559945309417232121458176568L
#define LOG10_2 0.301029995663981195213738894724493027L

/* reduce into the range the fsin family accepts */
static long double x_reduce(long double x)
{
    long double twopi = 6.28318530717958647692528676655900577L;
    unsigned short sw;
    do {
        __asm__("fprem1\n\tfnstsw %%ax" : "+t"(x), "=a"(sw) : "u"(twopi));
    } while (sw & 0x400);
    return x;
}

double sin(double x)
{
    if (is_nan(x))
        return x;
    if (is_inf(x))
        return math_err(_DOMAIN, "sin", x, 0, indef());
    unsigned short cw = fpu_ext_begin();
    long double v = x;
    if (x_fabs(v) >= 9.2e18L)
        v = x_reduce(v);
    __asm__("fsin" : "+t"(v));
    fpu_ext_end(cw);
    return (double)v;
}

double cos(double x)
{
    if (is_nan(x))
        return x;
    if (is_inf(x))
        return math_err(_DOMAIN, "cos", x, 0, indef());
    unsigned short cw = fpu_ext_begin();
    long double v = x;
    if (x_fabs(v) >= 9.2e18L)
        v = x_reduce(v);
    __asm__("fcos" : "+t"(v));
    fpu_ext_end(cw);
    return (double)v;
}

double tan(double x)
{
    if (is_nan(x))
        return x;
    if (is_inf(x))
        return math_err(_DOMAIN, "tan", x, 0, indef());
    unsigned short cw = fpu_ext_begin();
    long double v = x, one;
    if (x_fabs(v) >= 9.2e18L)
        v = x_reduce(v);
    __asm__("fptan" : "=t"(one), "=u"(v) : "0"(v));
    fpu_ext_end(cw);
    return (double)v;
}

double atan(double x)
{
    if (is_nan(x))
        return x;
    unsigned short cw = fpu_ext_begin();
    long double r = x_atan2(x, 1.0L);
    fpu_ext_end(cw);
    return (double)r;
}

double atan2(double y, double x)
{
    if (is_nan(x) || is_nan(y))
        return x + y;
    if (x == 0 && y == 0) {
        if (sign_of(x))
            return sign_of(y) ? -3.14159265358979323846 : 3.14159265358979323846;
        return y;
    }
    unsigned short cw = fpu_ext_begin();
    long double r = x_atan2(y, x);
    fpu_ext_end(cw);
    return (double)r;
}

double asin(double x)
{
    if (is_nan(x))
        return x;
    if (x > 1.0 || x < -1.0)
        return math_err(_DOMAIN, "asin", x, 0, indef());
    unsigned short cw = fpu_ext_begin();
    long double v = x;
    long double r = x_atan2(v, x_sqrt((1.0L - v) * (1.0L + v)));
    fpu_ext_end(cw);
    return (double)r;
}

double acos(double x)
{
    if (is_nan(x))
        return x;
    if (x > 1.0 || x < -1.0)
        return math_err(_DOMAIN, "acos", x, 0, indef());
    unsigned short cw = fpu_ext_begin();
    long double v = x;
    long double r = x_atan2(x_sqrt((1.0L - v) * (1.0L + v)), v);
    fpu_ext_end(cw);
    return (double)r;
}

double exp(double x)
{
    if (is_nan(x))
        return x;
    if (is_inf(x))
        return sign_of(x) ? 0.0 : x;
    if (x > 709.782712893384)
        return math_err(_OVERFLOW, "exp", x, 0, inf());
    if (x < -745.1332191019412)
        return math_err(_UNDERFLOW, "exp", x, 0, 0.0);
    unsigned short cw = fpu_ext_begin();
    long double r = x_exp2(x * LOG2E);
    fpu_ext_end(cw);
    return (double)r;
}

double log(double x)
{
    if (is_nan(x))
        return x;
    if (x < 0)
        return math_err(_DOMAIN, "log", x, 0, indef());
    if (x == 0)
        return math_err(_SING, "log", x, 0, -inf());
    if (is_inf(x))
        return x;
    unsigned short cw = fpu_ext_begin();
    long double r = x_log2(x) * LN2;
    fpu_ext_end(cw);
    return (double)r;
}

double log10(double x)
{
    if (is_nan(x))
        return x;
    if (x < 0)
        return math_err(_DOMAIN, "log10", x, 0, indef());
    if (x == 0)
        return math_err(_SING, "log10", x, 0, -inf());
    if (is_inf(x))
        return x;
    unsigned short cw = fpu_ext_begin();
    long double r = x_log2(x) * LOG10_2;
    fpu_ext_end(cw);
    return (double)r;
}

double sqrt(double x)
{
    if (is_nan(x))
        return x;
    if (x < 0)
        return math_err(_DOMAIN, "sqrt", x, 0, indef());
    __asm__("fsqrt" : "+t"(x));
    return x;
}

static int is_integer(double y)
{
    double f = y;
    __asm__("frndint" : "+t"(f));
    return f == y;
}

static int is_odd_integer(double y)
{
    if (!is_integer(y) || y > 9.007199254740992e15 || y < -9.007199254740992e15)
        return 0;
    long long k = (long long)y;
    return (int)(k & 1);
}

double pow(double x, double y)
{
    if (y == 0)
        return 1.0;
    if (is_nan(x) || is_nan(y))
        return x + y;
    if (x == 1.0)
        return 1.0;
    if (is_inf(y)) {
        double ax = x < 0 ? -x : x;
        if (ax == 1.0)
            return 1.0;
        if ((ax > 1.0) == !sign_of(y))
            return inf();
        return 0.0;
    }
    if (x == 0) {
        if (y > 0)
            return is_odd_integer(y) ? x : 0.0;
        double r = (is_odd_integer(y) && sign_of(x)) ? -inf() : inf();
        return math_err(_SING, "pow", x, y, r);
    }
    if (is_inf(x)) {
        int odd = is_odd_integer(y);
        if (sign_of(x)) {
            if (y > 0)
                return odd ? -inf() : inf();
            return odd ? -0.0 : 0.0;
        }
        return y > 0 ? inf() : 0.0;
    }
    int neg = 0;
    if (x < 0) {
        if (!is_integer(y))
            return math_err(_DOMAIN, "pow", x, y, indef());
        neg = is_odd_integer(y);
        x = -x;
    }
    unsigned short cw = fpu_ext_begin();
    long double r;
    if (is_integer(y) && y <= 64 && y >= -64) {
        /* small integer powers by repeated squaring: exact where representable */
        long long n = (long long)y;
        unsigned long long k = n < 0 ? -n : n;
        long double b = x;
        r = 1.0L;
        while (k) {
            if (k & 1)
                r *= b;
            b *= b;
            k >>= 1;
        }
        if (n < 0)
            r = 1.0L / r;
    } else {
        long double t = (long double)y * x_log2(x);
        if (t > 1100.0L)
            r = 1e4000L;
        else if (t < -1200.0L)
            r = 0.0L;
        else
            r = x_exp2(t);
    }
    fpu_ext_end(cw);
    if (r > 1.7976931348623157e308L) {
        fpu_ext_end(cw);
        return math_err(_OVERFLOW, "pow", neg ? -x : x, y, neg ? -inf() : inf());
    }
    double d = (double)r;
    if (d == 0.0 && r != 0.0L)
        d = math_err(_UNDERFLOW, "pow", neg ? -x : x, y, 0.0);
    else if (d == 0.0)
        d = math_err(_UNDERFLOW, "pow", neg ? -x : x, y, 0.0);
    return neg ? -d : d;
}

double sinh(double x)
{
    if (is_nan(x) || is_inf(x))
        return x;
    if (x > 710.4758600739439 || x < -710.4758600739439)
        return math_err(_OVERFLOW, "sinh", x, 0, x > 0 ? inf() : -inf());
    unsigned short cw = fpu_ext_begin();
    long double e = x_exp2((long double)x * LOG2E);
    long double r = (e - 1.0L / e) / 2;
    if (x_fabs(x) < 1e-5)
        r = x;
    fpu_ext_end(cw);
    return (double)r;
}

double cosh(double x)
{
    if (is_nan(x))
        return x;
    if (is_inf(x))
        return inf();
    if (x > 710.4758600739439 || x < -710.4758600739439)
        return math_err(_OVERFLOW, "cosh", x, 0, inf());
    unsigned short cw = fpu_ext_begin();
    long double e = x_exp2((long double)x * LOG2E);
    long double r = (e + 1.0L / e) / 2;
    fpu_ext_end(cw);
    return (double)r;
}

double tanh(double x)
{
    if (is_nan(x))
        return x;
    if (x > 22)
        return 1.0;
    if (x < -22)
        return -1.0;
    unsigned short cw = fpu_ext_begin();
    long double e = x_exp2(2.0L * x * LOG2E);
    long double r = (e - 1.0L) / (e + 1.0L);
    if (x_fabs(x) < 1e-6)
        r = x;
    fpu_ext_end(cw);
    return (double)r;
}

double fabs(double x)
{
    dbl v = { x };
    v.u &= 0x7FFFFFFFFFFFFFFFULL;
    return v.d;
}

double floor(double x)
{
    dbl v = { x };
    int e = (int)((v.u >> 52) & 0x7FF) - 1023;
    if (e >= 52)
        return x;
    if (e < 0) {
        if ((v.u << 1) == 0)
            return x;
        return sign_of(x) ? -1.0 : 0.0;
    }
    u64 mask = 0xFFFFFFFFFFFFFULL >> e;
    if (!(v.u & mask))
        return x;
    if (sign_of(x))
        v.u += mask + 1;    /* toward -infinity: bump the magnitude before truncating */
    v.u &= ~mask;
    return v.d;
}

double ceil(double x)
{
    dbl v = { x };
    int e = (int)((v.u >> 52) & 0x7FF) - 1023;
    if (e >= 52)
        return x;
    if (e < 0) {
        if ((v.u << 1) == 0)
            return x;
        return sign_of(x) ? -0.0 : 1.0;
    }
    u64 mask = 0xFFFFFFFFFFFFFULL >> e;
    if (!(v.u & mask))
        return x;
    if (!sign_of(x))
        v.u += mask + 1;
    v.u &= ~mask;
    return v.d;
}

double fmod(double x, double y)
{
    if (is_nan(x) || is_nan(y))
        return x + y;
    if (is_inf(x) || y == 0)
        return math_err(_DOMAIN, "fmod", x, y, indef());
    if (is_inf(y))
        return x;
    long double a = x, b = y;
    unsigned short sw;
    do {
        __asm__("fprem\n\tfnstsw %%ax" : "+t"(a), "=a"(sw) : "u"(b));
    } while (sw & 0x400);
    return (double)a;
}

double modf(double x, double *ip)
{
    double t = x;
    if (is_nan(x)) {
        *ip = x;
        return x;
    }
    if (is_inf(x)) {
        *ip = x;
        return sign_of(x) ? -0.0 : 0.0;
    }
    dbl v = { x };
    int e = (int)((v.u >> 52) & 0x7FF) - 1023;
    if (e >= 52)
        t = x;
    else if (e < 0) {
        dbl z;
        z.u = v.u & 0x8000000000000000ULL;
        t = z.d;
    } else {
        v.u &= ~(0xFFFFFFFFFFFFFULL >> e);
        t = v.d;
    }
    *ip = t;
    double f = x - t;
    if (f == 0 && sign_of(x))
        f = -0.0;
    return f;
}

double frexp(double x, int *e)
{
    dbl v = { x };
    int ex = (int)((v.u >> 52) & 0x7FF);
    *e = 0;
    if (x == 0 || is_nan(x) || is_inf(x))
        return x;
    if (!ex) {
        /* denormal: normalise first */
        v.d = x * 18014398509481984.0;     /* 2^54 */
        ex = (int)((v.u >> 52) & 0x7FF) - 54;
    }
    *e = ex - 1022;
    v.u = (v.u & 0x800FFFFFFFFFFFFFULL) | (1022ULL << 52);
    return v.d;
}

double ldexp(double x, int n)
{
    if (x == 0 || is_nan(x) || is_inf(x))
        return x;
    if (n > 5000)
        n = 5000;
    if (n < -5000)
        n = -5000;
    long double r = x, sc = n;
    __asm__("fscale" : "+t"(r) : "u"(sc));
    if (x_fabs(r) > 1.7976931348623157e308L)
        return math_err(_OVERFLOW, "ldexp", x, n, sign_of(x) ? -inf() : inf());
    double d = (double)r;
    if (d == 0)
        return math_err(_UNDERFLOW, "ldexp", x, n, sign_of(x) ? -0.0 : 0.0);
    return d;
}

double _hypot(double x, double y)
{
    if (is_inf(x) || is_inf(y))
        return inf();
    if (is_nan(x) || is_nan(y))
        return x + y;
    unsigned short cw = fpu_ext_begin();
    long double a = x, b = y;
    long double r = x_sqrt(a * a + b * b);
    fpu_ext_end(cw);
    if (r > 1.7976931348623157e308L)
        return math_err(_OVERFLOW, "_hypot", x, y, inf());
    return (double)r;
}

struct complex_d {
    double x, y;
};
double _cabs(struct complex_d z) { return _hypot(z.x, z.y); }

double _copysign(double x, double s)
{
    dbl a = { x }, b = { s };
    a.u = (a.u & 0x7FFFFFFFFFFFFFFFULL) | (b.u & 0x8000000000000000ULL);
    return a.d;
}

double _chgsign(double x)
{
    dbl a = { x };
    a.u ^= 0x8000000000000000ULL;
    return a.d;
}

double _logb(double x)
{
    if (is_nan(x))
        return x;
    if (x == 0)
        return math_err(_SING, "_logb", x, 0, -inf());
    if (is_inf(x))
        return inf();
    int e;
    frexp(x, &e);
    return e - 1;
}

double _scalb(double x, long n) { return ldexp(x, n > 5000 ? 5000 : n < -5000 ? -5000 : (int)n); }

double _nextafter(double x, double y)
{
    if (is_nan(x) || is_nan(y))
        return x + y;
    if (x == y)
        return x;
    dbl v = { x };
    if (x == 0) {
        v.u = 1;
        if (y < 0)
            v.u |= 0x8000000000000000ULL;
        return v.d;
    }
    if ((x < y) == !sign_of(x))
        v.u++;
    else
        v.u--;
    return v.d;
}

int _isnan(double x) { return is_nan(x); }
int _finite(double x)
{
    dbl v = { x };
    return (v.u & 0x7FF0000000000000ULL) != 0x7FF0000000000000ULL;
}

#define _FPCLASS_SNAN 0x0001
#define _FPCLASS_QNAN 0x0002
#define _FPCLASS_NINF 0x0004
#define _FPCLASS_NN 0x0008
#define _FPCLASS_ND 0x0010
#define _FPCLASS_NZ 0x0020
#define _FPCLASS_PZ 0x0040
#define _FPCLASS_PD 0x0080
#define _FPCLASS_PN 0x0100
#define _FPCLASS_PINF 0x0200

int _fpclass(double x)
{
    dbl v = { x };
    int e = (int)((v.u >> 52) & 0x7FF);
    u64 f = v.u & 0xFFFFFFFFFFFFFULL;
    int s = sign_of(x);
    if (e == 0x7FF) {
        if (!f)
            return s ? _FPCLASS_NINF : _FPCLASS_PINF;
        return (f & 0x8000000000000ULL) ? _FPCLASS_QNAN : _FPCLASS_SNAN;
    }
    if (!e)
        return f ? (s ? _FPCLASS_ND : _FPCLASS_PD) : (s ? _FPCLASS_NZ : _FPCLASS_PZ);
    return s ? _FPCLASS_NN : _FPCLASS_PN;
}

double _jn(int n, double x);
double _yn(int n, double x);

/* Bessel functions of the first and second kind (series / asymptotic forms) */
double _j0(double x) { return _jn(0, x); }
double _j1(double x) { return _jn(1, x); }
double _jn(int n, double x)
{
    if (is_nan(x))
        return x;
    int neg = 0;
    if (n < 0) {
        n = -n;
        neg = n & 1;
    }
    long double ax = x_fabs(x), r;
    unsigned short cw = fpu_ext_begin();
    if (ax < 25.0L) {
        long double term = 1.0L, sum;
        for (int k = 1; k <= n; k++)
            term *= (ax / 2) / k;
        sum = term;
        for (int k = 1; k < 200; k++) {
            term *= -(ax * ax / 4) / (k * (long double)(k + n));
            sum += term;
            if (x_fabs(term) < 1e-22L * x_fabs(sum))
                break;
        }
        r = sum;
    } else {
        long double ph = ax - (n / 2.0L + 0.25L) * 3.14159265358979323846L, c = ph, s = ph;
        __asm__("fcos" : "+t"(c));
        __asm__("fsin" : "+t"(s));
        r = x_sqrt(2.0L / (3.14159265358979323846L * ax)) * c;
        (void)s;
    }
    fpu_ext_end(cw);
    if (x < 0 && (n & 1))
        r = -r;
    return neg ? (double)-r : (double)r;
}
double _y0(double x) { return _yn(0, x); }
double _y1(double x) { return _yn(1, x); }
double _yn(int n, double x)
{
    if (x < 0)
        return math_err(_DOMAIN, "_yn", x, n, -inf());
    if (x == 0)
        return math_err(_SING, "_yn", x, n, -inf());
    long double ph = x - (n / 2.0L + 0.25L) * 3.14159265358979323846L;
    __asm__("fsin" : "+t"(ph));
    return (double)(x_sqrt(2.0L / (3.14159265358979323846L * x)) * ph);
}

/* ------------------------------------------------------------------ control word */
#define _EM_INEXACT 0x00000001
#define _EM_UNDERFLOW 0x00000002
#define _EM_OVERFLOW 0x00000004
#define _EM_ZERODIVIDE 0x00000008
#define _EM_INVALID 0x00000010
#define _EM_DENORMAL 0x00080000
#define _RC_DOWN 0x00000100
#define _RC_UP 0x00000200
#define _RC_CHOP 0x00000300
#define _PC_24 0x00020000
#define _PC_53 0x00010000
#define _IC_AFFINE 0x00040000
#define _MCW_EM 0x0008001F
#define _MCW_RC 0x00000300
#define _MCW_PC 0x00030000
#define _MCW_IC 0x00040000

static unsigned to_abstract(unsigned short cw)
{
    unsigned a = 0;
    if (cw & 0x01) a |= _EM_INVALID;
    if (cw & 0x02) a |= _EM_DENORMAL;
    if (cw & 0x04) a |= _EM_ZERODIVIDE;
    if (cw & 0x08) a |= _EM_OVERFLOW;
    if (cw & 0x10) a |= _EM_UNDERFLOW;
    if (cw & 0x20) a |= _EM_INEXACT;
    switch (cw & 0xC00) {
    case 0x400: a |= _RC_DOWN; break;
    case 0x800: a |= _RC_UP; break;
    case 0xC00: a |= _RC_CHOP; break;
    }
    switch (cw & 0x300) {
    case 0x000: a |= _PC_24; break;
    case 0x200: a |= _PC_53; break;
    }
    if (cw & 0x1000)
        a |= _IC_AFFINE;
    return a;
}

static unsigned short to_x87(unsigned a)
{
    unsigned short cw = 0x40;
    if (a & _EM_INVALID) cw |= 0x01;
    if (a & _EM_DENORMAL) cw |= 0x02;
    if (a & _EM_ZERODIVIDE) cw |= 0x04;
    if (a & _EM_OVERFLOW) cw |= 0x08;
    if (a & _EM_UNDERFLOW) cw |= 0x10;
    if (a & _EM_INEXACT) cw |= 0x20;
    switch (a & _MCW_RC) {
    case _RC_DOWN: cw |= 0x400; break;
    case _RC_UP: cw |= 0x800; break;
    case _RC_CHOP: cw |= 0xC00; break;
    }
    switch (a & _MCW_PC) {
    case _PC_24: break;
    case _PC_53: cw |= 0x200; break;
    default: cw |= 0x300; break;
    }
    if (a & _IC_AFFINE)
        cw |= 0x1000;
    return cw;
}

unsigned int _control87(unsigned int newv, unsigned int mask)
{
    unsigned short cw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    unsigned a = to_abstract(cw);
    a = (a & ~mask) | (newv & mask);
    cw = to_x87(a);
    __asm__ volatile("fldcw %0" ::"m"(cw));
    return a;
}

unsigned int _controlfp(unsigned int newv, unsigned int mask)
{
    return _control87(newv, mask & ~_EM_DENORMAL);
}

unsigned int __control87_2(unsigned int newv, unsigned int mask, unsigned int *x86, unsigned int *sse)
{
    if (x86)
        *x86 = _control87(newv, mask);
    if (sse)
        *sse = 0;
    return 1;
}

static unsigned status_abstract(unsigned short sw)
{
    unsigned a = 0;
    if (sw & 0x01) a |= 0x10;       /* _SW_INVALID */
    if (sw & 0x02) a |= 0x80000;    /* _SW_DENORMAL */
    if (sw & 0x04) a |= 0x08;       /* _SW_ZERODIVIDE */
    if (sw & 0x08) a |= 0x04;       /* _SW_OVERFLOW */
    if (sw & 0x10) a |= 0x02;       /* _SW_UNDERFLOW */
    if (sw & 0x20) a |= 0x01;       /* _SW_INEXACT */
    return a;
}

unsigned int _statusfp(void)
{
    unsigned short sw;
    __asm__ volatile("fnstsw %0" : "=m"(sw));
    return status_abstract(sw);
}

unsigned int _clearfp(void)
{
    unsigned short sw;
    __asm__ volatile("fnstsw %0\n\tfnclex" : "=m"(sw));
    return status_abstract(sw);
}

void _fpreset(void)
{
    unsigned short cw = 0x027F;
    __asm__ volatile("fninit\n\tfldcw %0" ::"m"(cw));
}

int *__fpecode(void) { return &crt_td()->fpecode; }

void _fpmath(void) {}
void _setdefaultprecision(void) { _controlfp(_PC_53, _MCW_PC); }
