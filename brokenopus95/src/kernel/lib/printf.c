#include "kernel.h"

struct outbuf {
    char *buf;
    size_t n, pos;
};

static void put(struct outbuf *o, char c)
{
    if (o->pos + 1 < o->n)
        o->buf[o->pos] = c;
    o->pos++;
}

static void put_num(struct outbuf *o, u64 v, int base, int upper, int width, int zero, int left, int neg, int plus)
{
    char tmp[24];
    const char *dig = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int len = 0;
    if (v == 0)
        tmp[len++] = '0';
    while (v) {
        u64 r;
        v = udiv64(v, base, &r);
        tmp[len++] = dig[r];
    }
    int sign = neg || plus;
    int pad = width - len - sign;
    if (!left && !zero)
        while (pad-- > 0)
            put(o, ' ');
    if (neg)
        put(o, '-');
    else if (plus)
        put(o, '+');
    if (!left && zero)
        while (pad-- > 0)
            put(o, '0');
    while (len)
        put(o, tmp[--len]);
    if (left)
        while (pad-- > 0)
            put(o, ' ');
}

int vsnprintf(char *buf, size_t n, const char *fmt, va_list ap)
{
    struct outbuf o = { buf, n, 0 };
    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            put(&o, *fmt);
            continue;
        }
        fmt++;
        int left = 0, zero = 0, plus = 0, width = 0, prec = -1, lng = 0;
        for (;; fmt++) {
            if (*fmt == '-')
                left = 1;
            else if (*fmt == '0')
                zero = 1;
            else if (*fmt == '+')
                plus = 1;
            else if (*fmt == ' ' || *fmt == '#')
                ;
            else
                break;
        }
        if (*fmt == '*') {
            width = va_arg(ap, int);
            fmt++;
        } else
            while (isdigit(*fmt))
                width = width * 10 + (*fmt++ - '0');
        if (*fmt == '.') {
            fmt++;
            prec = 0;
            if (*fmt == '*') {
                prec = va_arg(ap, int);
                fmt++;
            } else
                while (isdigit(*fmt))
                    prec = prec * 10 + (*fmt++ - '0');
        }
        while (*fmt == 'l' || *fmt == 'h' || *fmt == 'z') {
            if (*fmt == 'l')
                lng++;
            fmt++;
        }
        switch (*fmt) {
        case 'd':
        case 'i': {
            s64 v = lng >= 2 ? va_arg(ap, s64) : va_arg(ap, int);
            put_num(&o, v < 0 ? (u64)-v : (u64)v, 10, 0, width, zero, left, v < 0, plus);
            break;
        }
        case 'u': {
            u64 v = lng >= 2 ? va_arg(ap, u64) : va_arg(ap, unsigned);
            put_num(&o, v, 10, 0, width, zero, left, 0, 0);
            break;
        }
        case 'x':
        case 'X': {
            u64 v = lng >= 2 ? va_arg(ap, u64) : va_arg(ap, unsigned);
            put_num(&o, v, 16, *fmt == 'X', width, zero, left, 0, 0);
            break;
        }
        case 'o': {
            u64 v = lng >= 2 ? va_arg(ap, u64) : va_arg(ap, unsigned);
            put_num(&o, v, 8, 0, width, zero, left, 0, 0);
            break;
        }
        case 'p':
            put(&o, '0');
            put(&o, 'x');
            put_num(&o, (u32)va_arg(ap, void *), 16, 0, 8, 1, 0, 0, 0);
            break;
        case 'c':
            put(&o, (char)va_arg(ap, int));
            break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s)
                s = "(null)";
            int l = prec >= 0 ? (int)strnlen(s, prec) : (int)strlen(s);
            if (!left)
                while (width-- > l)
                    put(&o, ' ');
            for (int i = 0; i < l; i++)
                put(&o, s[i]);
            if (left)
                while (width-- > l)
                    put(&o, ' ');
            break;
        }
        case 'S': { /* UTF-16 string */
            const wchar *s = va_arg(ap, const wchar *);
            if (!s) {
                s = (const wchar *)L"";
            }
            for (int i = 0; s[i] && (prec < 0 || i < prec); i++)
                put(&o, s[i] < 128 ? (char)s[i] : '?');
            break;
        }
        case '%':
            put(&o, '%');
            break;
        default:
            put(&o, '%');
            put(&o, *fmt);
            if (!*fmt)
                fmt--;
            break;
        }
    }
    if (n)
        buf[o.pos < n ? o.pos : n - 1] = 0;
    return (int)o.pos;
}

int snprintf(char *buf, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}

int sprintf(char *buf, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(buf, 0x7FFFFFFF, fmt, ap);
    va_end(ap);
    return r;
}
