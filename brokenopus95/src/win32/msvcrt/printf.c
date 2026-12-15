/* The printf family: output sinks (strings, streams, counting) around the
 * shared formatting engine in fmt_core.h. */
#include "crt.h"

#define TCH char
#define E_FN(x) nfmt_##x
#include "fmt_core.h"
#undef TCH
#undef E_FN

#define FMT_WIDE 1
#define TCH wchar_t
#define E_FN(x) wfmt_##x
#include "fmt_core.h"
#undef TCH
#undef E_FN
#undef FMT_WIDE

int crt_format(struct crt_out *o, const char *fmt, va_list ap) { return nfmt_core(o, fmt, ap); }
int crt_wformat(struct crt_out *o, const wchar_t *fmt, va_list ap) { return wfmt_core(o, fmt, ap); }

/* ------------------------------------------------------------------ sinks */
struct strsink {
    struct crt_out o;
    void *buf;
    size_t cap;         /* capacity in characters; (size_t)-1 = unbounded */
    size_t pos;
};

static int put_str(struct crt_out *o, const void *data, int n)
{
    struct strsink *s = (struct strsink *)o;
    const char *d = data;
    for (int i = 0; i < n; i++) {
        if (s->pos < s->cap)
            ((char *)s->buf)[s->pos] = d[i];
        s->pos++;
    }
    return n;
}

static int put_wstr(struct crt_out *o, const void *data, int n)
{
    struct strsink *s = (struct strsink *)o;
    const wchar_t *d = data;
    for (int i = 0; i < n; i++) {
        if (s->pos < s->cap)
            ((wchar_t *)s->buf)[s->pos] = d[i];
        s->pos++;
    }
    return n;
}

static int put_count(struct crt_out *o, const void *data, int n) { return n; }

struct filesink {
    struct crt_out o;
    FILE *f;
};

static int put_file(struct crt_out *o, const void *data, int n)
{
    struct filesink *s = (struct filesink *)o;
    size_t w = crt_fwrite_nolock(data, 1, n, s->f);
    return w == (size_t)n ? n : -1;
}

static int put_wfile(struct crt_out *o, const void *data, int n)
{
    struct filesink *s = (struct filesink *)o;
    const wchar_t *d = data;
    for (int i = 0; i < n; i++)
        if (crt_fputwc_nolock(d[i], s->f) == WEOF)
            return -1;
    return n;
}

/* C99 flavour for internal use: always terminates, returns the full length */
int crt_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap)
{
    struct strsink s;
    s.o.put = put_str;
    s.buf = buf;
    s.cap = n ? n - 1 : 0;
    s.pos = 0;
    int r = nfmt_core(&s.o, fmt, ap);
    if (n)
        buf[s.pos < n - 1 ? s.pos : n - 1] = 0;
    return r;
}

/* Microsoft semantics: -1 when the output did not fit; no terminator unless
 * there was room for it */
int _vsnprintf(char *buf, size_t n, const char *fmt, va_list ap)
{
    struct strsink s;
    s.o.put = put_str;
    s.buf = buf;
    s.cap = n;
    s.pos = 0;
    int r = nfmt_core(&s.o, fmt, ap);
    if (r < 0)
        return -1;
    if (s.pos < n)
        buf[s.pos] = 0;
    return s.pos > n ? -1 : (int)s.pos;
}

int _snprintf(char *buf, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = _vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}

int vsprintf(char *buf, const char *fmt, va_list ap)
{
    struct strsink s;
    s.o.put = put_str;
    s.buf = buf;
    s.cap = (size_t)-1;
    s.pos = 0;
    int r = nfmt_core(&s.o, fmt, ap);
    buf[s.pos] = 0;
    return r;
}

int sprintf(char *buf, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vsprintf(buf, fmt, ap);
    va_end(ap);
    return r;
}

int _vscprintf(const char *fmt, va_list ap)
{
    struct crt_out o;
    o.put = put_count;
    return nfmt_core(&o, fmt, ap);
}

int _scprintf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = _vscprintf(fmt, ap);
    va_end(ap);
    return r;
}

int _vsnwprintf(wchar_t *buf, size_t n, const wchar_t *fmt, va_list ap)
{
    struct strsink s;
    s.o.put = put_wstr;
    s.buf = buf;
    s.cap = n;
    s.pos = 0;
    int r = wfmt_core(&s.o, fmt, ap);
    if (r < 0)
        return -1;
    if (s.pos < n)
        buf[s.pos] = 0;
    return s.pos > n ? -1 : (int)s.pos;
}

int _snwprintf(wchar_t *buf, size_t n, const wchar_t *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = _vsnwprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}

int vswprintf(wchar_t *buf, const wchar_t *fmt, va_list ap)
{
    struct strsink s;
    s.o.put = put_wstr;
    s.buf = buf;
    s.cap = (size_t)-1;
    s.pos = 0;
    int r = wfmt_core(&s.o, fmt, ap);
    buf[s.pos] = 0;
    return r;
}

int swprintf(wchar_t *buf, const wchar_t *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vswprintf(buf, fmt, ap);
    va_end(ap);
    return r;
}

int _vscwprintf(const wchar_t *fmt, va_list ap)
{
    struct crt_out o;
    o.put = put_count;
    return wfmt_core(&o, fmt, ap);
}

int _scwprintf(const wchar_t *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = _vscwprintf(fmt, ap);
    va_end(ap);
    return r;
}

/* ------------------------------------------------------------------ streams */
int vfprintf(FILE *f, const char *fmt, va_list ap)
{
    if (!f || !fmt) {
        errno = EINVAL;
        return -1;
    }
    crt_lock_file(f);
    int tmp = crt_stbuf(f);
    struct filesink s;
    s.o.put = put_file;
    s.f = f;
    int r = nfmt_core(&s.o, fmt, ap);
    crt_ftbuf(tmp, f);
    crt_unlock_file(f);
    return r;
}

int fprintf(FILE *f, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(f, fmt, ap);
    va_end(ap);
    return r;
}

int vprintf(const char *fmt, va_list ap) { return vfprintf(stdout, fmt, ap); }

int printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(stdout, fmt, ap);
    va_end(ap);
    return r;
}

int vfwprintf(FILE *f, const wchar_t *fmt, va_list ap)
{
    if (!f || !fmt) {
        errno = EINVAL;
        return -1;
    }
    crt_lock_file(f);
    int tmp = crt_stbuf(f);
    struct filesink s;
    s.o.put = put_wfile;
    s.f = f;
    int r = wfmt_core(&s.o, fmt, ap);
    crt_ftbuf(tmp, f);
    crt_unlock_file(f);
    return r;
}

int fwprintf(FILE *f, const wchar_t *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vfwprintf(f, fmt, ap);
    va_end(ap);
    return r;
}

int vwprintf(const wchar_t *fmt, va_list ap) { return vfwprintf(stdout, fmt, ap); }

int wprintf(const wchar_t *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vfwprintf(stdout, fmt, ap);
    va_end(ap);
    return r;
}
