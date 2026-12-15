/* Tiny runtime linked into every Infinity 95 DLL and application: the memory
 * and string primitives the compiler may call on its own, 64-bit division
 * helpers, and a small formatter. */
#include <stddef.h>
#include <stdarg.h>
#include "infsys.h"

typedef unsigned int u32;
typedef unsigned long long u64;
typedef long long s64;

void *memcpy(void *d, const void *s, size_t n)
{
    void *r = d;
    __asm__ volatile("cld; rep movsl; movl %%edx,%%ecx; rep movsb"
                     : "+D"(d), "+S"(s), "=c"(n)
                     : "c"(n >> 2), "d"(n & 3)
                     : "memory");
    return r;
}

void *memmove(void *d, const void *s, size_t n)
{
    unsigned char *dp = d;
    const unsigned char *sp = s;
    if (dp == sp || !n)
        return d;
    if (dp < sp || dp >= sp + n)
        return memcpy(d, s, n);
    while (n--)
        dp[n] = sp[n];
    return d;
}

void *memset(void *d, int c, size_t n)
{
    void *r = d;
    u32 v = (unsigned char)c;
    v |= v << 8;
    v |= v << 16;
    __asm__ volatile("cld; rep stosl; movl %%edx,%%ecx; rep stosb"
                     : "+D"(d), "=c"(n)
                     : "a"(v), "c"(n >> 2), "d"(n & 3)
                     : "memory");
    return r;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = a, *y = b;
    for (; n; n--, x++, y++)
        if (*x != *y)
            return *x - *y;
    return 0;
}

size_t strlen(const char *s)
{
    const char *p = s;
    while (*p)
        p++;
    return p - s;
}

static u64 udiv(u64 n, u64 d, u64 *rem)
{
    u64 q = 0, r = 0;
    if (!d) {
        volatile int z = 0;
        z = 1 / z;      /* raise #DE like the hardware would */
        return 0;
    }
    if ((d >> 32) == 0 && (n >> 32) < d) {
        u32 lo = (u32)n, hi = (u32)(n >> 32), dd = (u32)d, qq, rr;
        __asm__("divl %4" : "=a"(qq), "=d"(rr) : "a"(lo), "d"(hi), "rm"(dd));
        if (rem)
            *rem = rr;
        return qq;
    }
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1);
        if (r >= d) {
            r -= d;
            q |= 1ULL << i;
        }
    }
    if (rem)
        *rem = r;
    return q;
}

u64 __udivdi3(u64 n, u64 d) { return udiv(n, d, 0); }
u64 __umoddi3(u64 n, u64 d) { u64 r; udiv(n, d, &r); return r; }
u64 __udivmoddi4(u64 n, u64 d, u64 *r) { return udiv(n, d, r); }
s64 __divdi3(s64 n, s64 d)
{
    int neg = (n < 0) ^ (d < 0);
    u64 q = udiv(n < 0 ? -(u64)n : (u64)n, d < 0 ? -(u64)d : (u64)d, 0);
    return neg ? -(s64)q : (s64)q;
}
s64 __moddi3(s64 n, s64 d)
{
    u64 r;
    udiv(n < 0 ? -(u64)n : (u64)n, d < 0 ? -(u64)d : (u64)d, &r);
    return n < 0 ? -(s64)r : (s64)r;
}
s64 __divmoddi4(s64 n, s64 d, s64 *rem)
{
    s64 q = __divdi3(n, d);
    if (rem)
        *rem = n - q * d;
    return q;
}

/* MSVC-style helpers some objects expect */
s64 _alldiv(s64 a, s64 b) { return __divdi3(a, b); }
u64 _aulldiv(u64 a, u64 b) { return __udivdi3(a, b); }

void __main(void) {}

/* ------------------------------------------------------------------ formatter */
struct fo { char *b; size_t n, pos; };
static void fput(struct fo *o, char c)
{
    if (o->pos + 1 < o->n)
        o->b[o->pos] = c;
    o->pos++;
}

static void fnum(struct fo *o, u64 v, int base, int upper, int width, int zero, int left, int neg, int prec)
{
    char tmp[32];
    const char *dig = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int len = 0;
    if (v == 0 && prec != 0)
        tmp[len++] = '0';
    while (v) {
        u64 r;
        v = udiv(v, base, &r);
        tmp[len++] = dig[r];
    }
    while (len < prec)
        tmp[len++] = '0';
    int pad = width - len - (neg ? 1 : 0);
    if (!left && !zero)
        while (pad-- > 0)
            fput(o, ' ');
    if (neg)
        fput(o, '-');
    if (!left && zero)
        while (pad-- > 0)
            fput(o, '0');
    while (len)
        fput(o, tmp[--len]);
    if (left)
        while (pad-- > 0)
            fput(o, ' ');
}

int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap)
{
    struct fo o = { buf, n, 0 };
    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            fput(&o, *fmt);
            continue;
        }
        fmt++;
        int left = 0, zero = 0, width = 0, prec = -1, lng = 0;
        for (;; fmt++) {
            if (*fmt == '-')
                left = 1;
            else if (*fmt == '0')
                zero = 1;
            else if (*fmt == '+' || *fmt == ' ' || *fmt == '#')
                ;
            else
                break;
        }
        if (*fmt == '*') {
            width = va_arg(ap, int);
            fmt++;
        } else
            while (*fmt >= '0' && *fmt <= '9')
                width = width * 10 + (*fmt++ - '0');
        if (*fmt == '.') {
            fmt++;
            prec = 0;
            if (*fmt == '*') {
                prec = va_arg(ap, int);
                fmt++;
            } else
                while (*fmt >= '0' && *fmt <= '9')
                    prec = prec * 10 + (*fmt++ - '0');
        }
        while (*fmt == 'l' || *fmt == 'h' || *fmt == 'I' || *fmt == '6' || *fmt == '4') {
            if (*fmt == 'l' || *fmt == '6')
                lng++;
            fmt++;
        }
        switch (*fmt) {
        case 'd':
        case 'i': {
            s64 v = lng >= 2 ? va_arg(ap, s64) : va_arg(ap, int);
            fnum(&o, v < 0 ? -(u64)v : (u64)v, 10, 0, width, zero, left, v < 0, prec);
            break;
        }
        case 'u':
        case 'x':
        case 'X':
        case 'o': {
            u64 v = lng >= 2 ? va_arg(ap, u64) : va_arg(ap, unsigned);
            fnum(&o, v, *fmt == 'u' ? 10 : *fmt == 'o' ? 8 : 16, *fmt == 'X', width, zero, left, 0, prec);
            break;
        }
        case 'p':
            fnum(&o, (u32)va_arg(ap, void *), 16, 1, 8, 1, 0, 0, -1);
            break;
        case 'c':
            fput(&o, (char)va_arg(ap, int));
            break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s)
                s = "(null)";
            int l = 0;
            while (s[l] && (prec < 0 || l < prec))
                l++;
            if (!left)
                while (width-- > l)
                    fput(&o, ' ');
            for (int i = 0; i < l; i++)
                fput(&o, s[i]);
            if (left)
                while (width-- > l)
                    fput(&o, ' ');
            break;
        }
        case 'S': {
            const unsigned short *s = va_arg(ap, const unsigned short *);
            if (!s)
                s = (const unsigned short *)L"(null)";
            for (int i = 0; s[i] && (prec < 0 || i < prec); i++)
                fput(&o, s[i] < 256 ? (char)s[i] : '?');
            break;
        }
        case '%':
            fput(&o, '%');
            break;
        default:
            fput(&o, '%');
            if (*fmt)
                fput(&o, *fmt);
            else
                fmt--;
        }
    }
    if (n)
        buf[o.pos < n ? o.pos : n - 1] = 0;
    return (int)o.pos;
}

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = rtl_vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}

/* write a line to the system trace log (every DLL links the rtl) */
void inf_log(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    rtl_vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    u32 args[12] = { 4, (u32)buf };
    u32 r;
    __asm__ volatile("int $0x2e" : "=a"(r) : "a"(SYS_DEBUG_PRINT), "d"(args) : "memory", "ecx");
}
