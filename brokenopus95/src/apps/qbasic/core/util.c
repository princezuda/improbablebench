/* Small self-contained helpers: character classes, strings, a formatter,
 * growable arrays and the reference-counted BASIC string type. */
#include "qb.h"

int qb_isalpha(int c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
int qb_isdigit(int c) { return c >= '0' && c <= '9'; }
int qb_isalnum(int c) { return qb_isalpha(c) || qb_isdigit(c); }
int qb_isspace(int c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
int qb_toupper(int c) { return (c >= 'a' && c <= 'z') ? c - 32 : c; }
int qb_tolower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

int qb_strieq(const char *a, const char *b)
{
    while (*a && *b) {
        if (qb_toupper((unsigned char)*a) != qb_toupper((unsigned char)*b))
            return 0;
        a++, b++;
    }
    return *a == *b;
}

int qb_strnieq(const char *a, const char *b, int n)
{
    for (int i = 0; i < n; i++) {
        if (qb_toupper((unsigned char)a[i]) != qb_toupper((unsigned char)b[i]))
            return 0;
        if (!a[i])
            return 1;
    }
    return 1;
}

int qb_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}

void qb_strlcpy(char *d, const char *s, int n)
{
    if (n <= 0)
        return;
    int i = 0;
    for (; i < n - 1 && s[i]; i++)
        d[i] = s[i];
    d[i] = 0;
}

char *qb_strndup(const char *s, int n)
{
    char *r = qb_alloc(n + 1);
    memcpy(r, s, n);
    r[n] = 0;
    return r;
}

char *qb_strdup(const char *s) { return qb_strndup(s, (int)strlen(s)); }

int qb_itoa(long long v, char *out)
{
    char tmp[24];
    int n = 0, neg = v < 0;
    unsigned long long u = neg ? (unsigned long long)(-(v + 1)) + 1 : (unsigned long long)v;
    do {
        tmp[n++] = (char)('0' + (int)(u % 10));
        u /= 10;
    } while (u);
    int k = 0;
    if (neg)
        out[k++] = '-';
    while (n)
        out[k++] = tmp[--n];
    out[k] = 0;
    return k;
}

/* ---------------------------------------------------------------- format */
typedef struct { char *buf; int n, pos; } Out;

static void oput(Out *o, char c)
{
    if (o->pos < o->n - 1)
        o->buf[o->pos] = c;
    o->pos++;
}

int qb_vsnprintf(char *buf, int n, const char *fmt, va_list ap)
{
    Out o = { buf, n, 0 };
    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            oput(&o, *fmt);
            continue;
        }
        fmt++;
        int left = 0, zero = 0, width = 0, prec = -1, lng = 0;
        for (;; fmt++) {
            if (*fmt == '-')
                left = 1;
            else if (*fmt == '0')
                zero = 1;
            else
                break;
        }
        if (*fmt == '*') {
            width = va_arg(ap, int);
            fmt++;
        } else
            while (qb_isdigit(*fmt))
                width = width * 10 + (*fmt++ - '0');
        if (*fmt == '.') {
            fmt++;
            prec = 0;
            if (*fmt == '*') {
                prec = va_arg(ap, int);
                fmt++;
            } else
                while (qb_isdigit(*fmt))
                    prec = prec * 10 + (*fmt++ - '0');
        }
        while (*fmt == 'l') {
            lng++;
            fmt++;
        }
        char tmp[40];
        const char *s = tmp;
        int len = 0;
        switch (*fmt) {
        case 'd': case 'i': {
            long long v = lng >= 2 ? va_arg(ap, long long) : lng ? va_arg(ap, long) : va_arg(ap, int);
            len = qb_itoa(v, tmp);
            break;
        }
        case 'u': case 'x': case 'X': {
            unsigned long long v = lng >= 2 ? va_arg(ap, unsigned long long)
                                 : lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int);
            int base = *fmt == 'u' ? 10 : 16;
            const char *dig = *fmt == 'x' ? "0123456789abcdef" : "0123456789ABCDEF";
            char r[40];
            int k = 0;
            do {
                r[k++] = dig[v % base];
                v /= base;
            } while (v);
            while (k)
                tmp[len++] = r[--k];
            tmp[len] = 0;
            break;
        }
        case 'c':
            tmp[0] = (char)va_arg(ap, int);
            len = 1;
            break;
        case 's':
            s = va_arg(ap, const char *);
            if (!s)
                s = "(null)";
            len = (int)strlen(s);
            if (prec >= 0 && len > prec)
                len = prec;
            break;
        case '%':
            tmp[0] = '%';
            len = 1;
            break;
        default:
            tmp[0] = *fmt;
            len = 1;
            break;
        }
        int pad = width > len ? width - len : 0;
        if (!left)
            while (pad-- > 0)
                oput(&o, zero && *fmt != 's' ? '0' : ' ');
        for (int i = 0; i < len; i++)
            oput(&o, s[i]);
        if (left)
            while (pad-- > 0)
                oput(&o, ' ');
        if (!*fmt)
            break;
    }
    if (o.n > 0)
        o.buf[o.pos < o.n ? o.pos : o.n - 1] = 0;
    return o.pos;
}

int qb_snprintf(char *buf, int n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = qb_vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}

/* ---------------------------------------------------------------- arrays */
void *qb_grow(void *p, int n, int *cap, int esz)
{
    int nc = *cap ? *cap * 2 : 16;
    while (nc <= n)
        nc *= 2;
    void *q = qb_realloc(p, (size_t)nc * esz);
    memset((char *)q + (size_t)*cap * esz, 0, (size_t)(nc - *cap) * esz);
    *cap = nc;
    return q;
}

/* --------------------------------------------------------------- strings */
QStr *qs_new(int len)
{
    if (len < 0)
        len = 0;
    QStr *s = qb_alloc(sizeof(QStr) + len + 1);
    s->ref = 1;
    s->len = len;
    return s;
}

QStr *qs_make(const char *p, int len)
{
    if (len <= 0)
        return 0;
    QStr *s = qs_new(len);
    memcpy(s->d, p, len);
    return s;
}

QStr *qs_cstr(const char *p) { return qs_make(p, (int)strlen(p)); }

void qs_unref(QStr *s)
{
    if (s && --s->ref <= 0)
        qb_free(s);
}

QStr *qs_cat(QStr *a, QStr *b)
{
    int la = qs_len(a), lb = qs_len(b);
    if (!lb)
        return qs_ref(a);
    if (!la)
        return qs_ref(b);
    QStr *r = qs_new(la + lb);
    memcpy(r->d, a->d, la);
    memcpy(r->d + la, b->d, lb);
    return r;
}

int qs_cmp(const QStr *a, const QStr *b)
{
    int la = qs_len(a), lb = qs_len(b);
    int n = la < lb ? la : lb;
    int c = n ? memcmp(qs_ptr(a), qs_ptr(b), n) : 0;
    if (c)
        return c < 0 ? -1 : 1;
    return la < lb ? -1 : la > lb ? 1 : 0;
}

void val_free(Val *v)
{
    if (v->t == T_STR && v->s)
        qs_unref(v->s);
    v->t = T_NONE;
}

double val_num(const Val *v)
{
    switch (v->t) {
    case T_INT: case T_LNG: return v->i;
    case T_SNG: case T_DBL: return v->d;
    default: return 0;
    }
}

int type_size(Prog *p, int t, int rx)
{
    switch (t) {
    case T_INT: return 2;
    case T_LNG: case T_SNG: return 4;
    case T_DBL: return 8;
    case T_STR: return SLOT;
    case T_FSTR: return rx;
    case T_UDT: return p->udts[rx].size;
    }
    return 0;
}
