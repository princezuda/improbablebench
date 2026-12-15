/* Shared helpers for the Infinity 95 console programs (PROMPT and the small
 * utilities). There is no C runtime: everything here sits on KERNEL32 and
 * the rtl formatter. Included as a header so each program stays one image;
 * unused static functions cost nothing. */
#ifndef CONLIB_H
#define CONLIB_H

#include <windows.h>

typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;
typedef unsigned long long u64;

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
size_t strlen(const char *s);
void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);

/* ------------------------------------------------------------------ strings */
static inline int c_toupper(int c) { return (c >= 'a' && c <= 'z') ? c - 32 : c; }
static inline int c_tolower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static inline int c_isspace(int c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static inline int c_isdigit(int c) { return c >= '0' && c <= '9'; }
static inline int c_isalpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

static void c_strcpy(char *d, const char *s) { while ((*d++ = *s++)); }

static void c_strlcpy(char *d, const char *s, int n)
{
    int i = 0;
    if (n <= 0)
        return;
    for (; i + 1 < n && s[i]; i++)
        d[i] = s[i];
    d[i] = 0;
}

static void c_strlcat(char *d, const char *s, int n)
{
    int l = (int)strlen(d);
    if (l < n)
        c_strlcpy(d + l, s, n - l);
}

static int c_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return (u8)*a - (u8)*b;
}

static int c_stricmp(const char *a, const char *b)
{
    while (*a && c_toupper((u8)*a) == c_toupper((u8)*b))
        a++, b++;
    return c_toupper((u8)*a) - c_toupper((u8)*b);
}

static int c_strnicmp(const char *a, const char *b, int n)
{
    for (; n > 0; n--, a++, b++) {
        int x = c_toupper((u8)*a), y = c_toupper((u8)*b);
        if (x != y)
            return x - y;
        if (!x)
            return 0;
    }
    return 0;
}

static char *c_strchr(const char *s, int c)
{
    for (; *s; s++)
        if (*s == (char)c)
            return (char *)s;
    return c ? NULL : (char *)s;
}

static char *c_strrchr(const char *s, int c)
{
    const char *r = NULL;
    for (; *s; s++)
        if (*s == (char)c)
            r = s;
    return (char *)r;
}

/* substring search, optionally ignoring case */
static const char *c_strstr(const char *h, const char *n, int icase)
{
    int nl = (int)strlen(n);
    if (!nl)
        return h;
    for (; *h; h++) {
        int i = 0;
        for (; i < nl && h[i]; i++) {
            char a = h[i], b = n[i];
            if (icase) {
                a = (char)c_toupper((u8)a);
                b = (char)c_toupper((u8)b);
            }
            if (a != b)
                break;
        }
        if (i == nl)
            return h;
    }
    return NULL;
}

static void c_strupr(char *s)
{
    for (; *s; s++)
        *s = (char)c_toupper((u8)*s);
}

static long c_atol(const char *s)
{
    long v = 0;
    int neg = 0;
    while (c_isspace(*s))
        s++;
    if (*s == '-' || *s == '+')
        neg = *s++ == '-';
    while (c_isdigit(*s))
        v = v * 10 + (*s++ - '0');
    return neg ? -v : v;
}

static char *c_skipws(const char *s)
{
    while (*s == ' ' || *s == '\t')
        s++;
    return (char *)s;
}

static void c_rtrim(char *s)
{
    int l = (int)strlen(s);
    while (l > 0 && c_isspace((u8)s[l - 1]))
        s[--l] = 0;
}

/* ------------------------------------------------------------------ memory */
static void *xalloc(size_t n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1); }
static void xfree(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}
static void *xrealloc(void *p, size_t n)
{
    if (!p)
        return xalloc(n);
    return HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, p, n ? n : 1);
}
static char *xstrdup(const char *s)
{
    size_t l = strlen(s);
    char *d = xalloc(l + 1);
    if (d)
        memcpy(d, s, l + 1);
    return d;
}

/* ------------------------------------------------------------------ output */
static void h_write(HANDLE h, const char *s, int n)
{
    DWORD w;
    if (n > 0)
        WriteFile(h, s, n, &w, NULL);
}

static void h_puts(HANDLE h, const char *s) { h_write(h, s, (int)strlen(s)); }

static void h_vprintf(HANDLE h, const char *fmt, va_list ap)
{
    char buf[1024];
    int n = rtl_vsnprintf(buf, sizeof buf, fmt, ap);
    if (n > (int)sizeof buf - 1)
        n = sizeof buf - 1;
    h_write(h, buf, n);
}

static void h_printf(HANDLE h, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    h_vprintf(h, fmt, ap);
    va_end(ap);
}

static BOOL is_console(HANDLE h)
{
    DWORD m;
    return h && h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &m);
}

/* 1234567 -> "1,234,567" */
static char *fmt_commas(u64 v, char *out)
{
    char tmp[32];
    int n = 0, d = 0;
    do {
        if (d && d % 3 == 0)
            tmp[n++] = ',';
        tmp[n++] = (char)('0' + (int)(v % 10));
        v /= 10;
        d++;
    } while (v);
    for (int i = 0; i < n; i++)
        out[i] = tmp[n - 1 - i];
    out[n] = 0;
    return out;
}

/* one key from the console (raw), upper-cased; 0 when input is not a console */
static int read_key(HANDLE in)
{
    DWORD mode;
    if (!GetConsoleMode(in, &mode)) {
        char c;
        DWORD got;
        if (ReadFile(in, &c, 1, &got, NULL) && got)
            return c_toupper((u8)c);
        return 0;
    }
    SetConsoleMode(in, mode & ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT));
    int ch = 0;
    for (;;) {
        INPUT_RECORD ir;
        DWORD got;
        if (!ReadConsoleInputA(in, &ir, 1, &got) || !got) {
            ch = 0;
            break;
        }
        if (ir.EventType == KEY_EVENT && ir.Event.KeyEvent.bKeyDown && ir.Event.KeyEvent.uChar.AsciiChar) {
            ch = c_toupper((u8)ir.Event.KeyEvent.uChar.AsciiChar);
            break;
        }
    }
    SetConsoleMode(in, mode);
    return ch;
}

/* ------------------------------------------------------------------ names */
static int glob_match(const char *p, const char *s)
{
    for (;;) {
        if (!*p)
            return !*s;
        if (*p == '*') {
            while (*p == '*')
                p++;
            if (!*p)
                return 1;
            for (;; s++) {
                if (glob_match(p, s))
                    return 1;
                if (!*s)
                    return 0;
            }
        }
        if (!*s)
            return 0;
        if (*p != '?' && c_toupper((u8)*p) != c_toupper((u8)*s))
            return 0;
        p++, s++;
    }
}

/* DOS-style wildcard match, case-insensitive: "*.*" matches everything,
 * "name." matches only names without an extension and "name.*" also
 * matches a name with none */
static int wild_match(const char *p, const char *s)
{
    char tmp[MAX_PATH];
    int pl = (int)strlen(p);
    int sdot = c_strchr(s, '.') != NULL;
    if (!c_strcmp(p, "*.*"))
        return 1;
    if (pl && pl < MAX_PATH && p[pl - 1] == '.') {
        if (sdot)
            return 0;
        c_strlcpy(tmp, p, pl);
        return glob_match(tmp, s);
    }
    if (pl >= 2 && pl < MAX_PATH && p[pl - 2] == '.' && p[pl - 1] == '*' && !sdot) {
        c_strlcpy(tmp, p, pl - 1);
        if (glob_match(tmp, s))
            return 1;
    }
    return glob_match(p, s);
}

static int has_wild(const char *s) { return c_strchr(s, '*') || c_strchr(s, '?'); }

static const char *base_name(const char *path)
{
    const char *b = path;
    for (const char *p = path; *p; p++)
        if (*p == '\\' || *p == '/' || (*p == ':' && p == path + 1))
            b = p + 1;
    return b;
}

static void path_join(char *out, int n, const char *dir, const char *name)
{
    c_strlcpy(out, dir, n);
    int l = (int)strlen(out);
    if (l && out[l - 1] != '\\' && out[l - 1] != ':')
        c_strlcat(out, "\\", n);
    c_strlcat(out, name, n);
}

static BOOL is_dir(const char *p)
{
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static BOOL file_exists(const char *p)
{
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

/* ------------------------------------------------------------------ buffered line input */
struct lreader {
    HANDLE h;
    char buf[4096];
    int pos, len;
    int eof;
};

/* one line without its CR/LF; returns length or -1 at end. Ctrl+Z ends text. */
static int lr_getline(struct lreader *r, char *out, int max, int *truncated)
{
    int k = 0;
    if (truncated)
        *truncated = 0;
    for (;;) {
        if (r->pos >= r->len) {
            if (r->eof)
                return k ? k : -1;
            DWORD got = 0;
            if (!ReadFile(r->h, r->buf, sizeof r->buf, &got, NULL) || !got) {
                r->eof = 1;
                out[k] = 0;
                return k ? k : -1;
            }
            r->len = got;
            r->pos = 0;
        }
        char c = r->buf[r->pos++];
        if (c == 0x1A) {
            r->eof = 1;
            r->pos = r->len;
            out[k] = 0;
            return k ? k : -1;
        }
        if (c == '\n') {
            out[k] = 0;
            return k;
        }
        if (c == '\r')
            continue;
        if (k < max - 1)
            out[k++] = c;
        else if (truncated)
            *truncated = 1;
    }
}

#endif
