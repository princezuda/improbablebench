/* URL handling for Infinity Web: resolving references against a base
 * (RFC 3986 section 5, with dot-segment removal), turning what the user
 * typed into a URL, and file:// URLs <-> local paths. Also the small
 * string and memory helpers the other files share. */
#include "web.h"

void *xalloc(size_t n)
{
    void *p = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1);
    if (!p) {
        MessageBoxA(NULL, "Out of memory.", "Infinity Web", MB_ICONSTOP);
        ExitProcess(1);
    }
    return p;
}

void xfree(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}

int slen(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

char *xstrdup(const char *s)
{
    int n = slen(s);
    char *d = xalloc(n + 1);
    memcpy(d, s, n + 1);
    return d;
}

void scpy(char *d, const char *s, int n)
{
    int i = 0;
    if (n <= 0)
        return;
    for (; s[i] && i < n - 1; i++)
        d[i] = s[i];
    d[i] = 0;
}

static int lc(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int strncmp_(const char *a, const char *b, int n)
{
    for (int i = 0; i < n; i++) {
        if (a[i] != b[i])
            return (u8)a[i] - (u8)b[i];
        if (!a[i])
            return 0;
    }
    return 0;
}
static int strcmp_(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return (u8)*a - (u8)*b;
}

int sieq(const char *a, const char *b)
{
    while (*a && lc((u8)*a) == lc((u8)*b))
        a++, b++;
    return !*a && !*b;
}

int sineq(const char *a, const char *b, int n)
{
    for (int i = 0; i < n; i++) {
        if (lc((u8)a[i]) != lc((u8)b[i]))
            return 0;
        if (!a[i])
            return 1;
    }
    return 1;
}

const char *sistr(const char *h, const char *n)
{
    int nl = slen(n);
    for (; *h; h++)
        if (sineq(h, n, nl))
            return h;
    return NULL;
}

/* scheme length if s starts with "scheme:", else 0 */
static int scheme_len(const char *s)
{
    int i = 0;
    if (!((s[0] | 32) >= 'a' && (s[0] | 32) <= 'z'))
        return 0;
    while (((s[i] | 32) >= 'a' && (s[i] | 32) <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '+' ||
           s[i] == '-' || s[i] == '.')
        i++;
    return s[i] == ':' && i > 1 ? i : 0;    /* one letter is a drive, not a scheme */
}

/* split into scheme://authority, path, rest (?query#frag) */
struct parts {
    char pre[URL_MAX];      /* "scheme://authority" or "scheme:" */
    char path[URL_MAX];
    char query[URL_MAX];    /* with its '?' */
    char frag[URL_MAX];     /* with its '#' */
    int hier;               /* has "//" */
};

static void split(const char *u, struct parts *p)
{
    memset(p, 0, sizeof *p);
    int sl = scheme_len(u), i = sl ? sl + 1 : 0;
    if (u[i] == '/' && u[i + 1] == '/') {
        p->hier = 1;
        i += 2;
        while (u[i] && u[i] != '/' && u[i] != '?' && u[i] != '#')
            i++;
    }
    int n = i < URL_MAX ? i : URL_MAX - 1;
    memcpy(p->pre, u, n);
    p->pre[n] = 0;
    int ps = i;
    while (u[i] && u[i] != '?' && u[i] != '#')
        i++;
    n = i - ps < URL_MAX ? i - ps : URL_MAX - 1;
    memcpy(p->path, u + ps, n);
    p->path[n] = 0;
    if (u[i] == '?') {
        int qs = i;
        while (u[i] && u[i] != '#')
            i++;
        n = i - qs < URL_MAX ? i - qs : URL_MAX - 1;
        memcpy(p->query, u + qs, n);
        p->query[n] = 0;
    }
    if (u[i] == '#')
        scpy(p->frag, u + i, URL_MAX);
}

/* RFC 3986 5.2.4 */
static void remove_dots(char *path)
{
    char out[URL_MAX];
    int o = 0;
    const char *in = path;
    while (*in) {
        if (!strncmp_(in, "../", 3))
            in += 3;
        else if (!strncmp_(in, "./", 2))
            in += 2;
        else if (!strncmp_(in, "/./", 3))
            in += 2;
        else if (!strcmp_(in, "/."))
            in = "/";
        else if (!strncmp_(in, "/../", 4) || !strcmp_(in, "/..")) {
            in += 3;
            if (!*in)
                in = "/";
            while (o > 0 && out[o - 1] != '/')
                o--;
            if (o > 0)
                o--;
        } else if (!strcmp_(in, ".") || !strcmp_(in, ".."))
            in += slen(in);
        else {
            if (*in == '/' && o < URL_MAX - 1)
                out[o++] = *in++;
            while (*in && *in != '/' && o < URL_MAX - 1)
                out[o++] = *in++;
        }
    }
    out[o] = 0;
    memcpy(path, out, o + 1);
}

void url_resolve(const char *base, const char *rel, char *out, int max)
{
    /* trim spaces and control characters around the reference */
    char r[URL_MAX];
    while (*rel == ' ' || *rel == '\t' || *rel == '\r' || *rel == '\n')
        rel++;
    int n = 0;
    for (const char *p = rel; *p && n < URL_MAX - 1; p++)
        if (*p != '\r' && *p != '\n' && *p != '\t')
            r[n++] = *p == '\\' ? '/' : *p;
    while (n && r[n - 1] == ' ')
        n--;
    r[n] = 0;
    if (scheme_len(r)) {
        struct parts p;
        split(r, &p);
        if (p.hier)
            remove_dots(p.path);
        if (p.hier && !p.path[0] && !sineq(r, "file:", 5))
            scpy(p.path, "/", sizeof p.path);
        rtl_snprintf(out, max, "%s%s%s%s", p.pre, p.path, p.query, p.frag);
        return;
    }
    struct parts b, t;
    split(base, &b);
    memset(&t, 0, sizeof t);
    if (r[0] == '/' && r[1] == '/') {
        /* network-path reference: keep the scheme */
        int sl = scheme_len(base);
        char sch[16];
        scpy(sch, base, sl + 2 < 16 ? sl + 2 : 16);
        split(r, &t);
        remove_dots(t.path);
        rtl_snprintf(out, max, "%s%s%s%s%s", sch, t.pre, t.path[0] ? t.path : "/", t.query, t.frag);
        return;
    }
    split(r, &t);
    if (!r[0]) {
        rtl_snprintf(out, max, "%s%s%s", b.pre, b.path, b.query);
        return;
    }
    char path[URL_MAX];
    const char *query = t.query;
    if (!t.path[0]) {
        scpy(path, b.path, sizeof path);
        if (!t.query[0])
            query = b.query;
    } else if (t.path[0] == '/') {
        scpy(path, t.path, sizeof path);
    } else {
        /* merge with the base's directory */
        int dir = 0;
        for (int i = 0; b.path[i]; i++)
            if (b.path[i] == '/')
                dir = i + 1;
        if (!b.path[0] && b.hier) {
            path[0] = '/';
            dir = 0;
            scpy(path + 1, t.path, sizeof path - 1);
        } else {
            memcpy(path, b.path, dir);
            scpy(path + dir, t.path, sizeof path - dir);
        }
    }
    remove_dots(path);
    rtl_snprintf(out, max, "%s%s%s%s", b.pre, path, query, t.frag);
}

int url_is_file(const char *url) { return sineq(url, "file:", 5); }

static int hexv(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c |= 32;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

int url_to_path(const char *url, char *path, int max)
{
    if (!url_is_file(url))
        return 0;
    const char *p = url + 5;
    while (*p == '/')
        p++;
    /* file:///C:/x or file://localhost/C:/x */
    if (sineq(p, "localhost/", 10))
        p += 10;
    int n = 0;
    for (; *p && *p != '?' && *p != '#' && n < max - 1; p++) {
        int c = *p;
        if (c == '%' && hexv(p[1]) >= 0 && hexv(p[2]) >= 0) {
            c = hexv(p[1]) * 16 + hexv(p[2]);
            p += 2;
        } else if (c == '|' && n == 1)
            c = ':';
        path[n++] = c == '/' ? '\\' : (char)c;
    }
    path[n] = 0;
    return n > 0;
}

void url_from_input(const char *text, char *out, int max)
{
    while (*text == ' ')
        text++;
    char t[URL_MAX];
    scpy(t, text, sizeof t);
    int n = slen(t);
    while (n && (t[n - 1] == ' ' || t[n - 1] == '\r' || t[n - 1] == '\n'))
        t[--n] = 0;
    /* a drive path: C:\x or C:/x */
    if (((t[0] | 32) >= 'a' && (t[0] | 32) <= 'z') && t[1] == ':' && (t[2] == '\\' || t[2] == '/')) {
        int o = rtl_snprintf(out, max, "file:///");
        for (int i = 0; t[i] && o < max - 4; i++) {
            char c = t[i] == '\\' ? '/' : t[i];
            if (c == ' ') {
                out[o++] = '%';
                out[o++] = '2';
                out[o++] = '0';
            } else
                out[o++] = c;
        }
        out[o] = 0;
        return;
    }
    if (t[0] == '\\' || t[0] == '/') {
        rtl_snprintf(out, max, "file:///C:%s", t);
        for (char *p = out; *p; p++)
            if (*p == '\\')
                *p = '/';
        return;
    }
    if (sineq(t, "about:", 6) || sineq(t, "view-source:", 12)) {
        scpy(out, t, max);
        return;
    }
    if (scheme_len(t)) {
        url_resolve(t, "", out, max);
        if (!sineq(out, "file:", 5)) {
            /* make sure "http://host" has a path */
            url_resolve(t, t, out, max);
        }
        return;
    }
    char tmp[URL_MAX];
    rtl_snprintf(tmp, sizeof tmp, "http://%s", t);
    url_resolve(tmp, tmp, out, max);
}

void url_strip_fragment(const char *url, char *out, int max, const char **frag)
{
    int i = 0;
    while (url[i] && url[i] != '#' && i < max - 1) {
        out[i] = url[i];
        i++;
    }
    out[i] = 0;
    if (frag)
        *frag = url[i] == '#' ? url + i + 1 : NULL;
}

const char *url_host(const char *url, char *host, int max)
{
    host[0] = 0;
    int sl = scheme_len(url);
    const char *p = url + (sl ? sl + 1 : 0);
    if (p[0] != '/' || p[1] != '/')
        return host;
    p += 2;
    const char *at = p;
    for (const char *q = p; *q && *q != '/'; q++)
        if (*q == '@')
            at = q + 1;
    p = at;
    int n = 0;
    while (p[n] && p[n] != '/' && p[n] != ':' && p[n] != '?' && p[n] != '#' && n < max - 1) {
        host[n] = p[n];
        n++;
    }
    host[n] = 0;
    return host;
}
