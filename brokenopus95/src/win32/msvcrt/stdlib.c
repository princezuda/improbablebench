/* General utilities: sorting and searching, number conversions, the
 * pseudo-random generator, environment access. */
#include "crt.h"

typedef int(CDECL *cmpfn)(const void *, const void *);

/* ------------------------------------------------------------------ qsort */
/* Programs can observe the order qsort leaves equal elements in, so this
 * follows the partitioning scheme of the Visual C++ runtime of the era:
 * middle element as pivot moved to the front, a two-pointer partition, and
 * a max-selection sort for runs of eight or fewer elements. */
static void swap_elems(char *a, char *b, size_t w)
{
    if (a == b)
        return;
    while (w--) {
        char t = *a;
        *a++ = *b;
        *b++ = t;
    }
}

static void select_sort(char *lo, char *hi, size_t w, cmpfn cmp)
{
    while (hi > lo) {
        char *big = lo;
        for (char *p = lo + w; p <= hi; p += w)
            if (cmp(p, big) > 0)
                big = p;
        swap_elems(big, hi, w);
        hi -= w;
    }
}

static void sort_part(char *lo, char *hi, size_t w, cmpfn cmp)
{
    for (;;) {
        size_t count = (size_t)(hi - lo) / w + 1;
        if (count <= 8) {
            select_sort(lo, hi, w, cmp);
            return;
        }
        swap_elems(lo + (count / 2) * w, lo, w);
        char *up = lo, *down = hi + w;
        for (;;) {
            do
                up += w;
            while (up <= hi && cmp(up, lo) <= 0);
            do
                down -= w;
            while (down > lo && cmp(down, lo) >= 0);
            if (down < up)
                break;
            swap_elems(up, down, w);
        }
        swap_elems(lo, down, w);
        /* [lo, down - w] and [up, hi] remain; recurse into the smaller */
        if (down - w - lo >= hi - up) {
            if (up < hi)
                sort_part(up, hi, w, cmp);
            if (lo + w < down) {
                hi = down - w;
                continue;
            }
            return;
        }
        if (lo + w < down)
            sort_part(lo, down - w, w, cmp);
        if (up < hi) {
            lo = up;
            continue;
        }
        return;
    }
}

void qsort(void *base, size_t num, size_t width, cmpfn cmp)
{
    if (num < 2 || !width)
        return;
    sort_part(base, (char *)base + width * (num - 1), width, cmp);
}

void *bsearch(const void *key, const void *base, size_t num, size_t width, cmpfn cmp)
{
    const char *lo = base, *hi = (const char *)base + (num - 1) * width;
    if (!num)
        return NULL;
    while (lo <= hi) {
        size_t half = num / 2;
        if (half) {
            size_t k = (num & 1) ? half : half - 1;
            const char *mid = lo + k * width;
            int r = cmp(key, mid);
            if (!r)
                return (void *)mid;
            if (r < 0) {
                hi = mid - width;
                num = (num & 1) ? half : half - 1;
            } else {
                lo = mid + width;
                num = half;
            }
        } else if (num)
            return cmp(key, lo) ? NULL : (void *)lo;
        else
            break;
    }
    return NULL;
}

void *_lfind(const void *key, const void *base, unsigned *num, unsigned width, cmpfn cmp)
{
    const char *p = base;
    for (unsigned i = 0; i < *num; i++, p += width)
        if (!cmp(key, p))
            return (void *)p;
    return NULL;
}

void *_lsearch(const void *key, void *base, unsigned *num, unsigned width, cmpfn cmp)
{
    void *r = _lfind(key, base, num, width, cmp);
    if (r)
        return r;
    char *p = (char *)base + *num * width;
    memcpy(p, key, width);
    (*num)++;
    return p;
}

/* ------------------------------------------------------------------ integers from text */
typedef int (*chget)(const void *s, int i);
static int getn(const void *s, int i) { return ((const unsigned char *)s)[i]; }
static int getw(const void *s, int i) { return ((const wchar_t *)s)[i]; }

static int digit_val(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z')
        return c - 'A' + 10;
    return 99;
}

/* flags: 1 = unsigned result, 2 = 64-bit */
static u64 parse_int(const void *s, chget g, int *endi, int base, int flags, int *neg_out, int *ovf)
{
    int i = 0;
    *ovf = 0;
    while (1) {
        int c = g(s, i);
        if (c == ' ' || (c >= 9 && c <= 13))
            i++;
        else
            break;
    }
    int neg = 0;
    if (g(s, i) == '-' || g(s, i) == '+') {
        neg = g(s, i) == '-';
        i++;
    }
    if (base < 0 || base == 1 || base > 36) {
        *endi = 0;
        *neg_out = 0;
        return 0;
    }
    if (base == 0) {
        if (g(s, i) != '0')
            base = 10;
        else if (g(s, i + 1) == 'x' || g(s, i + 1) == 'X')
            base = 16;
        else
            base = 8;
    }
    if (base == 16 && g(s, i) == '0' && (g(s, i + 1) == 'x' || g(s, i + 1) == 'X'))
        i += 2;
    u64 limit = (flags & 2) ? UI64_MAX : 0xFFFFFFFFull;
    u64 v = 0;
    int any = 0;
    for (;; i++) {
        int d = digit_val(g(s, i));
        if (d >= base)
            break;
        any = 1;
        if (!*ovf) {
            if (v > (limit - d) / base)
                *ovf = 1;
            else
                v = v * base + d;
        }
    }
    if (!any) {
        *endi = 0;
        *neg_out = 0;
        return 0;
    }
    *endi = i;
    *neg_out = neg;
    if (!(flags & 1)) {
        /* signed range check */
        u64 maxpos = (flags & 2) ? (u64)I64_MAX : 0x7FFFFFFFull;
        if (!*ovf && ((!neg && v > maxpos) || (neg && v > maxpos + 1)))
            *ovf = 1;
    }
    return v;
}

static long strtol_g(const void *s, chget g, int *endi, int base)
{
    int neg, ovf;
    u64 v = parse_int(s, g, endi, base, 0, &neg, &ovf);
    if (ovf) {
        errno = ERANGE;
        return neg ? LONG_MIN : LONG_MAX;
    }
    return neg ? -(long)v : (long)v;
}

static unsigned long strtoul_g(const void *s, chget g, int *endi, int base)
{
    int neg, ovf;
    u64 v = parse_int(s, g, endi, base, 1, &neg, &ovf);
    if (ovf) {
        errno = ERANGE;
        return ULONG_MAX;
    }
    return neg ? (unsigned long)(-(long)v) : (unsigned long)v;
}

static s64 strtoi64_g(const void *s, chget g, int *endi, int base)
{
    int neg, ovf;
    u64 v = parse_int(s, g, endi, base, 2, &neg, &ovf);
    if (ovf) {
        errno = ERANGE;
        return neg ? I64_MIN : I64_MAX;
    }
    return neg ? -(s64)v : (s64)v;
}

static u64 strtoui64_g(const void *s, chget g, int *endi, int base)
{
    int neg, ovf;
    u64 v = parse_int(s, g, endi, base, 3, &neg, &ovf);
    if (ovf) {
        errno = ERANGE;
        return UI64_MAX;
    }
    return neg ? (u64)(-(s64)v) : v;
}

long strtol(const char *s, char **end, int base)
{
    int e;
    long r = strtol_g(s, getn, &e, base);
    if (end)
        *end = (char *)s + e;
    return r;
}

unsigned long strtoul(const char *s, char **end, int base)
{
    int e;
    unsigned long r = strtoul_g(s, getn, &e, base);
    if (end)
        *end = (char *)s + e;
    return r;
}

s64 _strtoi64(const char *s, char **end, int base)
{
    int e;
    s64 r = strtoi64_g(s, getn, &e, base);
    if (end)
        *end = (char *)s + e;
    return r;
}

u64 _strtoui64(const char *s, char **end, int base)
{
    int e;
    u64 r = strtoui64_g(s, getn, &e, base);
    if (end)
        *end = (char *)s + e;
    return r;
}

long wcstol(const wchar_t *s, wchar_t **end, int base)
{
    int e;
    long r = strtol_g(s, getw, &e, base);
    if (end)
        *end = (wchar_t *)s + e;
    return r;
}

unsigned long wcstoul(const wchar_t *s, wchar_t **end, int base)
{
    int e;
    unsigned long r = strtoul_g(s, getw, &e, base);
    if (end)
        *end = (wchar_t *)s + e;
    return r;
}

s64 _wcstoi64(const wchar_t *s, wchar_t **end, int base)
{
    int e;
    s64 r = strtoi64_g(s, getw, &e, base);
    if (end)
        *end = (wchar_t *)s + e;
    return r;
}

u64 _wcstoui64(const wchar_t *s, wchar_t **end, int base)
{
    int e;
    u64 r = strtoui64_g(s, getw, &e, base);
    if (end)
        *end = (wchar_t *)s + e;
    return r;
}

/* atol: no overflow detection, the value wraps */
static s64 ato_g(const void *s, chget g)
{
    int i = 0;
    while (1) {
        int c = g(s, i);
        if (c == ' ' || (c >= 9 && c <= 13))
            i++;
        else
            break;
    }
    int neg = 0;
    if (g(s, i) == '-' || g(s, i) == '+') {
        neg = g(s, i) == '-';
        i++;
    }
    u64 v = 0;
    for (;; i++) {
        int c = g(s, i);
        if (c < '0' || c > '9')
            break;
        v = v * 10 + (c - '0');
    }
    return neg ? -(s64)v : (s64)v;
}

long atol(const char *s) { return (long)ato_g(s, getn); }
int atoi(const char *s) { return (int)ato_g(s, getn); }
s64 _atoi64(const char *s) { return ato_g(s, getn); }
long _wtol(const wchar_t *s) { return (long)ato_g(s, getw); }
int _wtoi(const wchar_t *s) { return (int)ato_g(s, getw); }
s64 _wtoi64(const wchar_t *s) { return ato_g(s, getw); }

/* ------------------------------------------------------------------ integers to text */
static void utoa_any(u64 v, char *out, int radix)
{
    char tmp[70];
    int n = 0;
    if (radix < 2 || radix > 36) {
        out[0] = 0;
        return;
    }
    do {
        int d = (int)(v % radix);
        tmp[n++] = d < 10 ? '0' + d : 'a' + d - 10;
        v /= radix;
    } while (v);
    while (n)
        *out++ = tmp[--n];
    *out = 0;
}

static void widen(const char *a, wchar_t *w)
{
    while ((*w++ = (unsigned char)*a++))
        ;
}

char *_itoa(int v, char *buf, int radix)
{
    if (radix == 10 && v < 0) {
        buf[0] = '-';
        utoa_any((u64)(-(s64)v), buf + 1, 10);
    } else
        utoa_any((u32)v, buf, radix);
    return buf;
}

char *_ltoa(long v, char *buf, int radix) { return _itoa((int)v, buf, radix); }
char *_ultoa(unsigned long v, char *buf, int radix)
{
    utoa_any(v, buf, radix);
    return buf;
}

char *_i64toa(s64 v, char *buf, int radix)
{
    if (radix == 10 && v < 0) {
        buf[0] = '-';
        utoa_any((u64)(-v), buf + 1, 10);
    } else
        utoa_any((u64)v, buf, radix);
    return buf;
}

char *_ui64toa(u64 v, char *buf, int radix)
{
    utoa_any(v, buf, radix);
    return buf;
}

wchar_t *_itow(int v, wchar_t *buf, int radix)
{
    char t[70];
    _itoa(v, t, radix);
    widen(t, buf);
    return buf;
}

wchar_t *_ltow(long v, wchar_t *buf, int radix) { return _itow((int)v, buf, radix); }

wchar_t *_ultow(unsigned long v, wchar_t *buf, int radix)
{
    char t[70];
    utoa_any(v, t, radix);
    widen(t, buf);
    return buf;
}

wchar_t *_i64tow(s64 v, wchar_t *buf, int radix)
{
    char t[70];
    _i64toa(v, t, radix);
    widen(t, buf);
    return buf;
}

wchar_t *_ui64tow(u64 v, wchar_t *buf, int radix)
{
    char t[70];
    utoa_any(v, t, radix);
    widen(t, buf);
    return buf;
}

/* ------------------------------------------------------------------ arithmetic */
int abs(int v) { return v < 0 ? -v : v; }
long labs(long v) { return v < 0 ? -v : v; }
s64 _abs64(s64 v) { return v < 0 ? -v : v; }
s64 llabs(s64 v) { return v < 0 ? -v : v; }

/* div_t / ldiv_t come back in EDX:EAX (quotient in EAX) */
u64 div(int a, int b)
{
    int q = a / b, r = a % b;
    return ((u64)(u32)r << 32) | (u32)q;
}

u64 ldiv(long a, long b)
{
    long q = a / b, r = a % b;
    return ((u64)(u32)r << 32) | (u32)q;
}

unsigned int _rotl(unsigned int v, int s)
{
    s &= 31;
    return s ? (v << s) | (v >> (32 - s)) : v;
}
unsigned int _rotr(unsigned int v, int s)
{
    s &= 31;
    return s ? (v >> s) | (v << (32 - s)) : v;
}
unsigned long _lrotl(unsigned long v, int s) { return _rotl(v, s); }
unsigned long _lrotr(unsigned long v, int s) { return _rotr(v, s); }

/* ------------------------------------------------------------------ rand */
void srand(unsigned int seed) { crt_td()->holdrand = seed; }

int rand(void)
{
    struct crt_thread *t = crt_td();
    t->holdrand = t->holdrand * 214013u + 2531011u;
    return (int)((t->holdrand >> 16) & 0x7FFF);
}

/* ------------------------------------------------------------------ environment */
static int name_matches(const char *entry, const char *name, size_t len)
{
    return !_strnicmp(entry, name, len) && entry[len] == '=';
}

char *getenv(const char *name)
{
    if (!name || !_environ)
        return NULL;
    size_t len = strlen(name);
    if (!len)
        return NULL;
    EnterCriticalSection(&crt_lock_env);
    char *r = NULL;
    for (char **e = _environ; *e; e++)
        if (name_matches(*e, name, len)) {
            r = *e + len + 1;
            break;
        }
    LeaveCriticalSection(&crt_lock_env);
    return r;
}

static int wname_matches(const wchar_t *entry, const wchar_t *name, size_t len)
{
    return !_wcsnicmp(entry, name, len) && entry[len] == '=';
}

wchar_t *_wgetenv(const wchar_t *name)
{
    if (!name)
        return NULL;
    crt_build_wenviron();
    if (!_wenviron)
        return NULL;
    size_t len = wcslen(name);
    if (!len)
        return NULL;
    EnterCriticalSection(&crt_lock_env);
    wchar_t *r = NULL;
    for (wchar_t **e = _wenviron; *e; e++)
        if (wname_matches(*e, name, len)) {
            r = *e + len + 1;
            break;
        }
    LeaveCriticalSection(&crt_lock_env);
    return r;
}

static void wenv_update(const char *entry, size_t namelen, int remove)
{
    if (!_wenviron)
        return;
    wchar_t *w = crt_a2w_alloc(entry);
    if (!w)
        return;
    int n = 0;
    while (_wenviron[n])
        n++;
    for (int i = 0; i < n; i++)
        if (wname_matches(_wenviron[i], w, namelen)) {
            if (remove) {
                for (int k = i; k < n; k++)
                    _wenviron[k] = _wenviron[k + 1];
                free(w);
            } else
                _wenviron[i] = w;
            return;
        }
    if (remove) {
        free(w);
        return;
    }
    wchar_t **nv = realloc(_wenviron, (n + 2) * sizeof(wchar_t *));
    if (!nv) {
        free(w);
        return;
    }
    nv[n] = w;
    nv[n + 1] = NULL;
    _wenviron = nv;
}

int _putenv(const char *s)
{
    if (!s)
        return -1;
    const char *eq = strchr(s, '=');
    if (!eq || eq == s)
        return -1;
    size_t len = eq - s;
    int remove = eq[1] == 0;
    EnterCriticalSection(&crt_lock_env);
    int n = 0;
    while (_environ && _environ[n])
        n++;
    int found = -1;
    for (int i = 0; i < n; i++)
        if (name_matches(_environ[i], s, len)) {
            found = i;
            break;
        }
    int r = 0;
    if (remove) {
        if (found >= 0) {
            for (int k = found; k < n; k++)
                _environ[k] = _environ[k + 1];
        }
    } else {
        char *copy = _strdup(s);
        if (!copy)
            r = -1;
        else if (found >= 0)
            _environ[found] = copy;
        else {
            /* the startup array came from the heap; grow a private copy */
            char **nv = malloc((n + 2) * sizeof(char *));
            if (!nv) {
                free(copy);
                r = -1;
            } else {
                for (int i = 0; i < n; i++)
                    nv[i] = _environ[i];
                nv[n] = copy;
                nv[n + 1] = NULL;
                _environ = nv;
            }
        }
    }
    if (!r) {
        char name[260];
        size_t k = len < 259 ? len : 259;
        memcpy(name, s, k);
        name[k] = 0;
        SetEnvironmentVariableA(name, remove ? NULL : eq + 1);
        wenv_update(s, len, remove);
    }
    LeaveCriticalSection(&crt_lock_env);
    return r;
}

int _wputenv(const wchar_t *s)
{
    char *a = crt_w2a_alloc(s);
    if (!a)
        return -1;
    crt_build_wenviron();
    int r = _putenv(a);
    free(a);
    return r;
}

void _searchenv(const char *file, const char *var, char *out)
{
    char full[MAX_PATH];
    char *fp;
    out[0] = 0;
    if (GetFileAttributesA(file) != INVALID_FILE_ATTRIBUTES) {
        if (GetFullPathNameA(file, MAX_PATH, full, &fp))
            strcpy(out, full);
        return;
    }
    const char *path = getenv(var);
    if (!path)
        return;
    while (*path) {
        while (*path == ';')
            path++;
        if (!*path)
            break;
        char dir[MAX_PATH];
        int n = 0;
        while (*path && *path != ';' && n < MAX_PATH - 1) {
            if (*path != '"')
                dir[n++] = *path;
            path++;
        }
        dir[n] = 0;
        if (n && dir[n - 1] != '\\' && dir[n - 1] != '/' && n < MAX_PATH - 1)
            dir[n++] = '\\';
        dir[n] = 0;
        if (n + strlen(file) >= MAX_PATH)
            continue;
        strcpy(dir + n, file);
        if (GetFileAttributesA(dir) != INVALID_FILE_ATTRIBUTES) {
            if (GetFullPathNameA(dir, MAX_PATH, full, &fp))
                strcpy(out, full);
            else
                strcpy(out, dir);
            return;
        }
    }
    errno = ENOENT;
}

void _wsearchenv(const wchar_t *file, const wchar_t *var, wchar_t *out)
{
    char *f = crt_w2a_alloc(file), *v = crt_w2a_alloc(var);
    char o[MAX_PATH];
    o[0] = 0;
    if (f && v)
        _searchenv(f, v, o);
    int i = 0;
    for (; o[i]; i++)
        out[i] = (unsigned char)o[i];
    out[i] = 0;
    free(f);
    free(v);
}

/* ------------------------------------------------------------------ misc */
void _sleep(unsigned long ms) { Sleep(ms); }
int _getpid(void) { return (int)GetCurrentProcessId(); }

W32IMP BOOL WINAPI Beep(DWORD, DWORD);
void _beep(unsigned freq, unsigned dur) { Beep(freq, dur); }

unsigned short _byteswap_ushort(unsigned short v) { return (unsigned short)((v >> 8) | (v << 8)); }
unsigned long _byteswap_ulong(unsigned long v)
{
    return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24);
}
