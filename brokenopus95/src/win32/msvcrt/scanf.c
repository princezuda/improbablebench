/* The scanf family around the engine in scan_core.h. */
#include "crt.h"

#define TCH char
#define S_FN(x) nscan_##x
#include "scan_core.h"
#undef TCH
#undef S_FN

#define SCAN_WIDE 1
#define TCH wchar_t
#define S_FN(x) wscan_##x
#include "scan_core.h"
#undef TCH
#undef S_FN
#undef SCAN_WIDE

int crt_scan(const char *fmt, crt_getfn get, crt_ungetfn unget, void *ctx, va_list ap)
{
    return nscan_core(fmt, get, unget, ctx, ap);
}

int crt_wscan(const wchar_t *fmt, crt_getfn get, crt_ungetfn unget, void *ctx, va_list ap)
{
    return wscan_core(fmt, get, unget, ctx, ap);
}

/* ------------------------------------------------------------------ sources */
struct strsrc {
    const void *p;
    size_t left;    /* characters still available */
};

static int str_get(void *ctx)
{
    struct strsrc *s = ctx;
    if (!s->left)
        return EOF;
    unsigned char c = *(const unsigned char *)s->p;
    if (!c)
        return EOF;
    s->p = (const char *)s->p + 1;
    s->left--;
    return c;
}

static void str_unget(int c, void *ctx)
{
    struct strsrc *s = ctx;
    s->p = (const char *)s->p - 1;
    s->left++;
}

static int wstr_get(void *ctx)
{
    struct strsrc *s = ctx;
    if (!s->left)
        return EOF;
    wchar_t c = *(const wchar_t *)s->p;
    if (!c)
        return EOF;
    s->p = (const wchar_t *)s->p + 1;
    s->left--;
    return c;
}

static void wstr_unget(int c, void *ctx)
{
    struct strsrc *s = ctx;
    s->p = (const wchar_t *)s->p - 1;
    s->left++;
}

static int file_get(void *ctx) { return crt_fgetc_nolock((FILE *)ctx); }
static void file_unget(int c, void *ctx) { crt_ungetc_nolock(c, (FILE *)ctx); }
static int wfile_get(void *ctx)
{
    wint_t c = crt_fgetwc_nolock((FILE *)ctx);
    return c == WEOF ? EOF : c;
}
static void wfile_unget(int c, void *ctx) { crt_ungetwc_nolock((wint_t)c, (FILE *)ctx); }

/* ------------------------------------------------------------------ narrow */
int vsscanf(const char *s, const char *fmt, va_list ap)
{
    struct strsrc src = { s, (size_t)-1 };
    return nscan_core(fmt, str_get, str_unget, &src, ap);
}

int sscanf(const char *s, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vsscanf(s, fmt, ap);
    va_end(ap);
    return r;
}

int _snscanf(const char *s, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    struct strsrc src = { s, n };
    int r = nscan_core(fmt, str_get, str_unget, &src, ap);
    va_end(ap);
    return r;
}

int vfscanf(FILE *f, const char *fmt, va_list ap)
{
    crt_lock_file(f);
    int r = nscan_core(fmt, file_get, file_unget, f, ap);
    crt_unlock_file(f);
    return r;
}

int fscanf(FILE *f, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vfscanf(f, fmt, ap);
    va_end(ap);
    return r;
}

int vscanf(const char *fmt, va_list ap) { return vfscanf(stdin, fmt, ap); }

int scanf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vfscanf(stdin, fmt, ap);
    va_end(ap);
    return r;
}

/* ------------------------------------------------------------------ wide */
int vswscanf(const wchar_t *s, const wchar_t *fmt, va_list ap)
{
    struct strsrc src = { s, (size_t)-1 };
    return wscan_core(fmt, wstr_get, wstr_unget, &src, ap);
}

int swscanf(const wchar_t *s, const wchar_t *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vswscanf(s, fmt, ap);
    va_end(ap);
    return r;
}

int _snwscanf(const wchar_t *s, size_t n, const wchar_t *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    struct strsrc src = { s, n };
    int r = wscan_core(fmt, wstr_get, wstr_unget, &src, ap);
    va_end(ap);
    return r;
}

int vfwscanf(FILE *f, const wchar_t *fmt, va_list ap)
{
    crt_lock_file(f);
    int r = wscan_core(fmt, wfile_get, wfile_unget, f, ap);
    crt_unlock_file(f);
    return r;
}

int fwscanf(FILE *f, const wchar_t *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vfwscanf(f, fmt, ap);
    va_end(ap);
    return r;
}

int wscanf(const wchar_t *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vfwscanf(stdin, fmt, ap);
    va_end(ap);
    return r;
}
