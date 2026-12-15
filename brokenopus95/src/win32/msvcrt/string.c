/* String and memory functions, narrow and wide, and the error message table.
 * memcpy/memmove/memset/memcmp/strlen are exported under crt_ names (the
 * link aliases them) because the tiny rtl library linked into every module
 * already defines the plain names. */
#include "crt.h"

void *crt_memmove(void *d, const void *s, size_t n)
{
    unsigned char *dp = d;
    const unsigned char *sp = s;
    if (dp == sp || !n)
        return d;
    if (dp < sp || dp >= sp + n) {
        /* forward copy, word at a time when both are aligned alike */
        if ((((u32)dp ^ (u32)sp) & 3) == 0) {
            while (((u32)dp & 3) && n) {
                *dp++ = *sp++;
                n--;
            }
            u32 *dw = (u32 *)dp;
            const u32 *sw = (const u32 *)sp;
            for (; n >= 4; n -= 4)
                *dw++ = *sw++;
            dp = (unsigned char *)dw;
            sp = (const unsigned char *)sw;
        }
        while (n--)
            *dp++ = *sp++;
    } else {
        while (n--)
            dp[n] = sp[n];
    }
    return d;
}

void *crt_memset(void *d, int c, size_t n)
{
    unsigned char *p = d;
    while (n && ((u32)p & 3)) {
        *p++ = (unsigned char)c;
        n--;
    }
    u32 v = (unsigned char)c * 0x01010101u;
    u32 *w = (u32 *)p;
    for (; n >= 4; n -= 4)
        *w++ = v;
    p = (unsigned char *)w;
    while (n--)
        *p++ = (unsigned char)c;
    return d;
}

int crt_memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = a, *y = b;
    for (; n; n--, x++, y++)
        if (*x != *y)
            return *x - *y;
    return 0;
}

size_t crt_strlen(const char *s)
{
    const char *p = s;
    while (*p)
        p++;
    return p - s;
}

void *memchr(const void *s, int c, size_t n)
{
    const unsigned char *p = s;
    for (; n; n--, p++)
        if (*p == (unsigned char)c)
            return (void *)p;
    return NULL;
}

void *_memccpy(void *d, const void *s, int c, size_t n)
{
    unsigned char *dp = d;
    const unsigned char *sp = s;
    while (n--) {
        unsigned char ch = *sp++;
        *dp++ = ch;
        if (ch == (unsigned char)c)
            return dp;
    }
    return NULL;
}

int _memicmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = a, *y = b;
    for (; n; n--, x++, y++) {
        int p = tolower(*x), q = tolower(*y);
        if (p != q)
            return p - q;
    }
    return 0;
}

void _swab(char *src, char *dst, int n)
{
    for (; n > 1; n -= 2, src += 2, dst += 2) {
        char t = src[0];
        dst[0] = src[1];
        dst[1] = t;
    }
}

/* ------------------------------------------------------------------ narrow strings */
char *strcpy(char *d, const char *s)
{
    char *r = d;
    while ((*d++ = *s++))
        ;
    return r;
}

char *strncpy(char *d, const char *s, size_t n)
{
    char *r = d;
    while (n && *s) {
        *d++ = *s++;
        n--;
    }
    while (n--)
        *d++ = 0;
    return r;
}

char *strcat(char *d, const char *s)
{
    strcpy(d + strlen(d), s);
    return d;
}

char *strncat(char *d, const char *s, size_t n)
{
    char *p = d + strlen(d);
    while (n-- && *s)
        *p++ = *s++;
    *p = 0;
    return d;
}

int strcmp(const char *a, const char *b)
{
    const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b;
    while (*x && *x == *y)
        x++, y++;
    return *x < *y ? -1 : *x > *y ? 1 : 0;
}

int strncmp(const char *a, const char *b, size_t n)
{
    const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b;
    for (; n; n--, x++, y++) {
        if (*x != *y)
            return *x - *y;
        if (!*x)
            return 0;
    }
    return 0;
}

char *strchr(const char *s, int c)
{
    for (;; s++) {
        if (*s == (char)c)
            return (char *)s;
        if (!*s)
            return NULL;
    }
}

char *strrchr(const char *s, int c)
{
    const char *r = NULL;
    for (;; s++) {
        if (*s == (char)c)
            r = s;
        if (!*s)
            return (char *)r;
    }
}

char *strstr(const char *h, const char *n)
{
    if (!*n)
        return (char *)h;
    size_t ln = strlen(n);
    for (; *h; h++)
        if (*h == *n && !strncmp(h, n, ln))
            return (char *)h;
    return NULL;
}

size_t strspn(const char *s, const char *set)
{
    unsigned char map[32];
    memset(map, 0, sizeof map);
    for (; *set; set++)
        map[(unsigned char)*set >> 3] |= 1 << (*set & 7);
    size_t n = 0;
    while (s[n] && (map[(unsigned char)s[n] >> 3] & (1 << (s[n] & 7))))
        n++;
    return n;
}

size_t strcspn(const char *s, const char *set)
{
    unsigned char map[32];
    memset(map, 0, sizeof map);
    for (; *set; set++)
        map[(unsigned char)*set >> 3] |= 1 << (*set & 7);
    size_t n = 0;
    while (s[n] && !(map[(unsigned char)s[n] >> 3] & (1 << (s[n] & 7))))
        n++;
    return n;
}

char *strpbrk(const char *s, const char *set)
{
    s += strcspn(s, set);
    return *s ? (char *)s : NULL;
}

char *strtok(char *s, const char *delim)
{
    char *p = s ? s : (char *)TEBF(TEB_STRTOK_OFF);
    if (!p)
        return NULL;
    p += strspn(p, delim);
    if (!*p) {
        TEBF(TEB_STRTOK_OFF) = (u32)p;
        return NULL;
    }
    char *tok = p;
    p += strcspn(p, delim);
    if (*p)
        *p++ = 0;
    TEBF(TEB_STRTOK_OFF) = (u32)p;
    return tok;
}

int strcoll(const char *a, const char *b) { return strcmp(a, b); }
int _strcoll(const char *a, const char *b) { return strcmp(a, b); }
int _stricoll(const char *a, const char *b) { return _stricmp(a, b); }
int _strncoll(const char *a, const char *b, size_t n) { return strncmp(a, b, n); }
int _strnicoll(const char *a, const char *b, size_t n) { return _strnicmp(a, b, n); }

size_t strxfrm(char *d, const char *s, size_t n)
{
    size_t len = strlen(s);
    if (n) {
        size_t k = len < n ? len + 1 : n;
        memcpy(d, s, k);
    }
    return len;
}

static int lc(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

int _stricmp(const char *a, const char *b)
{
    int x, y;
    do {
        x = lc((unsigned char)*a++);
        y = lc((unsigned char)*b++);
    } while (x && x == y);
    return x - y;
}

int _strnicmp(const char *a, const char *b, size_t n)
{
    int x = 0, y = 0;
    while (n--) {
        x = lc((unsigned char)*a++);
        y = lc((unsigned char)*b++);
        if (!x || x != y)
            break;
    }
    return x - y;
}

char *_strdup(const char *s)
{
    if (!s)
        return NULL;
    char *d = malloc(strlen(s) + 1);
    if (d)
        strcpy(d, s);
    return d;
}

char *_strlwr(char *s)
{
    for (char *p = s; *p; p++)
        *p = (char)tolower((unsigned char)*p);
    return s;
}

char *_strupr(char *s)
{
    for (char *p = s; *p; p++)
        *p = (char)toupper((unsigned char)*p);
    return s;
}

char *_strrev(char *s)
{
    char *a = s, *b = s + strlen(s);
    while (a < --b) {
        char t = *a;
        *a++ = *b;
        *b = t;
    }
    return s;
}

char *_strset(char *s, int c)
{
    for (char *p = s; *p; p++)
        *p = (char)c;
    return s;
}

char *_strnset(char *s, int c, size_t n)
{
    for (char *p = s; *p && n; p++, n--)
        *p = (char)c;
    return s;
}

/* ------------------------------------------------------------------ wide strings */
size_t wcslen(const wchar_t *s)
{
    const wchar_t *p = s;
    while (*p)
        p++;
    return p - s;
}

wchar_t *wcscpy(wchar_t *d, const wchar_t *s)
{
    wchar_t *r = d;
    while ((*d++ = *s++))
        ;
    return r;
}

wchar_t *wcsncpy(wchar_t *d, const wchar_t *s, size_t n)
{
    wchar_t *r = d;
    while (n && *s) {
        *d++ = *s++;
        n--;
    }
    while (n--)
        *d++ = 0;
    return r;
}

wchar_t *wcscat(wchar_t *d, const wchar_t *s)
{
    wcscpy(d + wcslen(d), s);
    return d;
}

wchar_t *wcsncat(wchar_t *d, const wchar_t *s, size_t n)
{
    wchar_t *p = d + wcslen(d);
    while (n-- && *s)
        *p++ = *s++;
    *p = 0;
    return d;
}

int wcscmp(const wchar_t *a, const wchar_t *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a < *b ? -1 : *a > *b ? 1 : 0;
}

int wcsncmp(const wchar_t *a, const wchar_t *b, size_t n)
{
    for (; n; n--, a++, b++) {
        if (*a != *b)
            return *a - *b;
        if (!*a)
            return 0;
    }
    return 0;
}

wchar_t *wcschr(const wchar_t *s, wchar_t c)
{
    for (;; s++) {
        if (*s == c)
            return (wchar_t *)s;
        if (!*s)
            return NULL;
    }
}

wchar_t *wcsrchr(const wchar_t *s, wchar_t c)
{
    const wchar_t *r = NULL;
    for (;; s++) {
        if (*s == c)
            r = s;
        if (!*s)
            return (wchar_t *)r;
    }
}

wchar_t *wcsstr(const wchar_t *h, const wchar_t *n)
{
    if (!*n)
        return (wchar_t *)h;
    size_t ln = wcslen(n);
    for (; *h; h++)
        if (*h == *n && !wcsncmp(h, n, ln))
            return (wchar_t *)h;
    return NULL;
}

size_t wcsspn(const wchar_t *s, const wchar_t *set)
{
    size_t n = 0;
    while (s[n] && wcschr(set, s[n]))
        n++;
    return n;
}

size_t wcscspn(const wchar_t *s, const wchar_t *set)
{
    size_t n = 0;
    while (s[n] && !wcschr(set, s[n]))
        n++;
    return n;
}

wchar_t *wcspbrk(const wchar_t *s, const wchar_t *set)
{
    s += wcscspn(s, set);
    return *s ? (wchar_t *)s : NULL;
}

wchar_t *wcstok(wchar_t *s, const wchar_t *delim)
{
    struct crt_thread *t = crt_td();
    wchar_t *p = s ? s : t->wcstok_next;
    if (!p)
        return NULL;
    p += wcsspn(p, delim);
    if (!*p) {
        t->wcstok_next = p;
        return NULL;
    }
    wchar_t *tok = p;
    p += wcscspn(p, delim);
    if (*p)
        *p++ = 0;
    t->wcstok_next = p;
    return tok;
}

int wcscoll(const wchar_t *a, const wchar_t *b) { return wcscmp(a, b); }
int _wcsicoll(const wchar_t *a, const wchar_t *b) { return _wcsicmp(a, b); }
int _wcsncoll(const wchar_t *a, const wchar_t *b, size_t n) { return wcsncmp(a, b, n); }
int _wcsnicoll(const wchar_t *a, const wchar_t *b, size_t n) { return _wcsnicmp(a, b, n); }

size_t wcsxfrm(wchar_t *d, const wchar_t *s, size_t n)
{
    size_t len = wcslen(s);
    if (n) {
        size_t k = len < n ? len + 1 : n;
        memcpy(d, s, k * sizeof(wchar_t));
    }
    return len;
}

int _wcsicmp(const wchar_t *a, const wchar_t *b)
{
    wint_t x, y;
    do {
        x = towlower(*a++);
        y = towlower(*b++);
    } while (x && x == y);
    return (int)x - (int)y;
}

int _wcsnicmp(const wchar_t *a, const wchar_t *b, size_t n)
{
    wint_t x = 0, y = 0;
    while (n--) {
        x = towlower(*a++);
        y = towlower(*b++);
        if (!x || x != y)
            break;
    }
    return (int)x - (int)y;
}

wchar_t *_wcsdup(const wchar_t *s)
{
    if (!s)
        return NULL;
    wchar_t *d = malloc((wcslen(s) + 1) * sizeof(wchar_t));
    if (d)
        wcscpy(d, s);
    return d;
}

wchar_t *_wcslwr(wchar_t *s)
{
    for (wchar_t *p = s; *p; p++)
        *p = towlower(*p);
    return s;
}

wchar_t *_wcsupr(wchar_t *s)
{
    for (wchar_t *p = s; *p; p++)
        *p = towupper(*p);
    return s;
}

wchar_t *_wcsrev(wchar_t *s)
{
    wchar_t *a = s, *b = s + wcslen(s);
    while (a < --b) {
        wchar_t t = *a;
        *a++ = *b;
        *b = t;
    }
    return s;
}

wchar_t *_wcsset(wchar_t *s, wchar_t c)
{
    for (wchar_t *p = s; *p; p++)
        *p = c;
    return s;
}

wchar_t *_wcsnset(wchar_t *s, wchar_t c, size_t n)
{
    for (wchar_t *p = s; *p && n; p++, n--)
        *p = c;
    return s;
}

/* ------------------------------------------------------------------ errors */
char *_sys_errlist[] = {
    "No error",
    "Operation not permitted",
    "No such file or directory",
    "No such process",
    "Interrupted function call",
    "Input/output error",
    "No such device or address",
    "Arg list too long",
    "Exec format error",
    "Bad file descriptor",
    "No child processes",
    "Resource temporarily unavailable",
    "Not enough space",
    "Permission denied",
    "Bad address",
    "Unknown error",
    "Resource device",
    "File exists",
    "Improper link",
    "No such device",
    "Not a directory",
    "Is a directory",
    "Invalid argument",
    "Too many open files in system",
    "Too many open files",
    "Inappropriate I/O control operation",
    "Unknown error",
    "File too large",
    "No space left on device",
    "Invalid seek",
    "Read-only file system",
    "Too many links",
    "Broken pipe",
    "Domain error",
    "Result too large",
    "Unknown error",
    "Resource deadlock avoided",
    "Unknown error",
    "Filename too long",
    "No locks available",
    "Function not implemented",
    "Directory not empty",
    "Illegal byte sequence",
    "Unknown error",
};
int _sys_nerr = 43;

static const char *errtext(int e)
{
    if (e < 0 || e > _sys_nerr)
        e = _sys_nerr;
    return _sys_errlist[e];
}

char *strerror(int e)
{
    char *b = crt_td()->strerror_buf;
    strncpy(b, errtext(e), 159);
    b[159] = 0;
    return b;
}

char *_strerror(const char *prefix)
{
    char *b = crt_td()->strerror_buf;
    if (prefix && *prefix)
        crt_snprintf(b, 160, "%.94s: %s\n", prefix, errtext(errno));
    else
        crt_snprintf(b, 160, "%s\n", errtext(errno));
    return b;
}

int _write(int fd, const void *buf, unsigned n);

void perror(const char *s)
{
    const char *m = errtext(errno);
    if (s && *s) {
        _write(2, s, strlen(s));
        _write(2, ": ", 2);
    }
    _write(2, m, strlen(m));
    _write(2, "\n", 1);
}

wchar_t *_wcserror(int e)
{
    static wchar_t buf[160];
    const char *m = errtext(e);
    int i = 0;
    for (; m[i] && i < 159; i++)
        buf[i] = (unsigned char)m[i];
    buf[i] = 0;
    return buf;
}

void _wperror(const wchar_t *s)
{
    if (s && *s) {
        char *a = crt_w2a_alloc(s);
        if (a) {
            _write(2, a, strlen(a));
            _write(2, ": ", 2);
            free(a);
        }
    }
    const char *m = errtext(errno);
    _write(2, m, strlen(m));
    _write(2, "\n", 1);
}
