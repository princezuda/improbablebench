/* Path and string helpers, written once for both character widths.
 * Included twice by pathstr.c: TCH is char or WCHAR, F(name) appends A or W,
 * TS("x") makes a literal of the right width, WIDE is 0 or 1.
 * SHELL32 compiles the same file (its Win95 exports StrChr, PathIsRoot...). */

typedef TCH *F(PT);
typedef const TCH *F(PCT);
#define PT F(PT)
#define PCT F(PCT)

static int F(tlen)(PCT s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}
static void F(tcpy)(PT d, PCT s)
{
    while ((*d++ = *s++))
        ;
}
static void F(tmove)(PT d, PCT s)
{
    int n = F(tlen)(s) + 1;
    if (d < s)
        for (int i = 0; i < n; i++)
            d[i] = s[i];
    else
        for (int i = n - 1; i >= 0; i--)
            d[i] = s[i];
}
static unsigned F(tup)(unsigned c)
{
    if (c >= 'a' && c <= 'z')
        return c - 32;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7)
        return c - 32;
    return c;
}
#define TU(c) F(tup)((unsigned)(WIDE ? (unsigned)(c) : (unsigned)(unsigned char)(c)))
#define TC(c) (WIDE ? (unsigned)(c) : (unsigned)(unsigned char)(c))

static int F(tcmpn)(PCT a, PCT b, int n, BOOL ci)
{
    for (; n != 0; n--, a++, b++) {
        unsigned x = ci ? TU(*a) : TC(*a), y = ci ? TU(*b) : TC(*b);
        if (x != y)
            return x < y ? -1 : 1;
        if (!x)
            return 0;
    }
    return 0;
}

/* ================================================================== strings */
PT WINAPI F(StrChr)(PCT s, UINT c)
{
    if (!s)
        return NULL;
    for (; *s; s++)
        if (TC(*s) == (c & (WIDE ? 0xFFFF : 0xFF)))
            return (PT)s;
    return NULL;
}
PT WINAPI F(StrChrI)(PCT s, UINT c)
{
    if (!s)
        return NULL;
    unsigned u = F(tup)(c & (WIDE ? 0xFFFF : 0xFF));
    for (; *s; s++)
        if (TU(*s) == u)
            return (PT)s;
    return NULL;
}
PT WINAPI F(StrRChr)(PCT s, PCT end, UINT c)
{
    PCT r = NULL;
    if (!s)
        return NULL;
    if (!end)
        end = s + F(tlen)(s);
    for (; s < end && *s; s++)
        if (TC(*s) == (c & (WIDE ? 0xFFFF : 0xFF)))
            r = s;
    return (PT)r;
}
PT WINAPI F(StrRChrI)(PCT s, PCT end, UINT c)
{
    PCT r = NULL;
    if (!s)
        return NULL;
    if (!end)
        end = s + F(tlen)(s);
    unsigned u = F(tup)(c & (WIDE ? 0xFFFF : 0xFF));
    for (; s < end && *s; s++)
        if (TU(*s) == u)
            r = s;
    return (PT)r;
}
static PT F(strstr_x)(PCT s, PCT f, BOOL ci)
{
    if (!s || !f)
        return NULL;
    int n = F(tlen)(f);
    for (; *s; s++)
        if (!F(tcmpn)(s, f, n, ci))
            return (PT)s;
    return NULL;
}
PT WINAPI F(StrStr)(PCT s, PCT f) { return F(strstr_x)(s, f, FALSE); }
PT WINAPI F(StrStrI)(PCT s, PCT f) { return F(strstr_x)(s, f, TRUE); }
PT WINAPI F(StrRStrI)(PCT s, PCT end, PCT f)
{
    if (!s || !f)
        return NULL;
    int n = F(tlen)(f);
    if (!end)
        end = s + F(tlen)(s);
    PCT r = NULL;
    for (PCT p = s; p < end && *p; p++)
        if (!F(tcmpn)(p, f, n, TRUE))
            r = p;
    return (PT)r;
}
int WINAPI F(StrCmpN)(PCT a, PCT b, int n) { return F(tcmpn)(a, b, n, FALSE); }
int WINAPI F(StrCmpNI)(PCT a, PCT b, int n) { return F(tcmpn)(a, b, n, TRUE); }
int WINAPI F(StrCmpI)(PCT a, PCT b) { return F(tcmpn)(a, b, -1, TRUE); }
int WINAPI F(StrCmp)(PCT a, PCT b) { return F(tcmpn)(a, b, -1, FALSE); }
int WINAPI F(ChrCmpI)(TCH a, TCH b) { return TU(a) == TU(b) ? 0 : 1; }
BOOL WINAPI F(StrIsIntlEqual)(BOOL cs, PCT a, PCT b, int n) { return !F(tcmpn)(a, b, n, !cs); }
BOOL WINAPI F(IntlStrEqWorker)(BOOL cs, PCT a, PCT b, int n) { return !F(tcmpn)(a, b, n, !cs); }

PT WINAPI F(StrCpyN)(PT d, PCT s, int n)
{
    if (!d || n <= 0)
        return d;
    int i = 0;
    if (s)
        for (; i < n - 1 && s[i]; i++)
            d[i] = s[i];
    d[i] = 0;
    return d;
}
PT WINAPI F(StrCpy)(PT d, PCT s)
{
    F(tcpy)(d, s);
    return d;
}
PT WINAPI F(StrCat)(PT d, PCT s)
{
    F(tcpy)(d + F(tlen)(d), s);
    return d;
}
PT WINAPI F(StrNCat)(PT d, PCT s, int n)
{
    PT e = d + F(tlen)(d);
    F(StrCpyN)(e, s, n);
    return d;
}
PT WINAPI F(StrCatBuff)(PT d, PCT s, int size)
{
    int l = F(tlen)(d);
    if (l < size)
        F(StrCpyN)(d + l, s, size - l);
    return d;
}
PT WINAPI F(StrDup)(PCT s)
{
    int n = s ? F(tlen)(s) : 0;
    PT r = LocalAlloc(LMEM_FIXED, (n + 1) * sizeof(TCH));
    if (r) {
        if (s)
            F(tcpy)(r, s);
        else
            r[0] = 0;
    }
    return r;
}
int WINAPI F(StrSpn)(PCT s, PCT set)
{
    int i = 0;
    while (s[i] && F(StrChr)(set, TC(s[i])))
        i++;
    return i;
}
int WINAPI F(StrCSpn)(PCT s, PCT set)
{
    int i = 0;
    while (s[i] && !F(StrChr)(set, TC(s[i])))
        i++;
    return i;
}
int WINAPI F(StrCSpnI)(PCT s, PCT set)
{
    int i = 0;
    while (s[i] && !F(StrChrI)(set, TC(s[i])))
        i++;
    return i;
}
PT WINAPI F(StrPBrk)(PCT s, PCT set)
{
    for (; s && *s; s++)
        if (F(StrChr)(set, TC(*s)))
            return (PT)s;
    return NULL;
}

BOOL WINAPI F(StrToIntEx)(PCT s, DWORD flags, int *out)
{
    if (!s || !out)
        return FALSE;
    while (*s == ' ' || *s == '\t')
        s++;
    int neg = 0;
    if (*s == '-' || *s == '+')
        neg = *s++ == '-';
    unsigned v = 0;
    int any = 0;
    if ((flags & 1) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        for (;; s++) {
            unsigned c = TC(*s), d;
            if (c >= '0' && c <= '9')
                d = c - '0';
            else if (c >= 'a' && c <= 'f')
                d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F')
                d = c - 'A' + 10;
            else
                break;
            v = v * 16 + d;
            any = 1;
        }
    } else
        for (; *s >= '0' && *s <= '9'; s++) {
            v = v * 10 + (*s - '0');
            any = 1;
        }
    *out = neg ? -(int)v : (int)v;
    return any;
}
int WINAPI F(StrToInt)(PCT s)
{
    int v = 0;
    F(StrToIntEx)(s, 0, &v);
    return v;
}
BOOL WINAPI F(StrTrim)(PT s, PCT trim)
{
    if (!s || !trim)
        return FALSE;
    int n = F(tlen)(s), a = 0;
    while (a < n && F(StrChr)(trim, TC(s[a])))
        a++;
    int b = n;
    while (b > a && F(StrChr)(trim, TC(s[b - 1])))
        b--;
    if (a == 0 && b == n)
        return FALSE;
    for (int i = 0; i < b - a; i++)
        s[i] = s[a + i];
    s[b - a] = 0;
    return TRUE;
}

static void F(put_u64)(PT out, unsigned long long v)
{
    TCH t[24];
    int n = 0;
    do {
        t[n++] = (TCH)('0' + (int)(v % 10));
        v /= 10;
    } while (v);
    while (n)
        *out++ = t[--n];
    *out = 0;
}
static void F(put_str)(PT out, const char *s)
{
    while ((*out++ = (TCH)(unsigned char)*s++))
        ;
}
/* "532 bytes", "1.30 KB", "12.3 MB", "123 GB": three significant digits, truncated */
static PT F(format_size)(long long v, PT buf, UINT n)
{
    static const char *units[] = { "KB", "MB", "GB", "TB", "PB", "EB" };
    TCH tmp[40];
    unsigned long long u = v < 0 ? 0 : (unsigned long long)v;
    if (u < 1024) {
        F(put_u64)(tmp, u);
        F(put_str)(tmp + F(tlen)(tmp), " bytes");
    } else {
        int k = 0;
        /* value in hundredths of the unit */
        unsigned long long h = u * 100 / 1024;
        while (h >= 102400 && k < 5) {
            h /= 1024;
            k++;
        }
        unsigned long long whole = h / 100, frac = h % 100;
        F(put_u64)(tmp, whole);
        PT e = tmp + F(tlen)(tmp);
        if (whole < 10) {
            *e++ = '.';
            *e++ = (TCH)('0' + (int)(frac / 10));
            *e++ = (TCH)('0' + (int)(frac % 10));
        } else if (whole < 100) {
            *e++ = '.';
            *e++ = (TCH)('0' + (int)(frac / 10));
        }
        *e++ = ' ';
        F(put_str)(e, units[k]);
    }
    return F(StrCpyN)(buf, tmp, n);
}
PT WINAPI F(StrFormatByteSize64)(LONGLONG v, PT buf, UINT n) { return F(format_size)(v, buf, n); }
PT WINAPI F(StrFormatKBSize)(LONGLONG v, PT buf, UINT n)
{
    unsigned long long kb = ((unsigned long long)(v < 0 ? 0 : v) + 1023) / 1024;
    TCH digits[24], tmp[40];
    F(put_u64)(digits, kb);
    int l = F(tlen)(digits), o = 0;
    for (int i = 0; i < l; i++) {
        if (i && (l - i) % 3 == 0)
            tmp[o++] = ',';
        tmp[o++] = digits[i];
    }
    F(put_str)(tmp + o, " KB");
    return F(StrCpyN)(buf, tmp, n);
}
int WINAPI F(StrFromTimeInterval)(PT out, UINT n, DWORD ms, int digits)
{
    TCH tmp[64];
    DWORD s = (ms + 500) / 1000, h = s / 3600, m = (s / 60) % 60;
    s %= 60;
    PT p = tmp;
    if (h) {
        F(put_u64)(p, h);
        p += F(tlen)(p);
        F(put_str)(p, " hr ");
        p += 4;
    }
    if (m || h) {
        F(put_u64)(p, m);
        p += F(tlen)(p);
        F(put_str)(p, " min ");
        p += 5;
    }
    F(put_u64)(p, s);
    p += F(tlen)(p);
    F(put_str)(p, " sec");
    F(StrCpyN)(out, tmp, n);
    return F(tlen)(out);
}

/* ================================================================== paths */
#define ISSEP(c) ((c) == '\\' || (c) == '/')

PT WINAPI F(PathFindFileName)(PCT p)
{
    PCT r = p;
    if (!p)
        return NULL;
    for (; *p; p++)
        if ((*p == '\\' || *p == ':' || *p == '/') && p[1] && p[1] != '\\' && p[1] != '/')
            r = p + 1;
    return (PT)r;
}
PT WINAPI F(PathFindExtension)(PCT p)
{
    if (!p)
        return NULL;
    PCT dot = NULL;
    for (; *p; p++) {
        if (*p == '\\' || *p == ' ' || *p == '/')
            dot = NULL;
        else if (*p == '.')
            dot = p;
    }
    return (PT)(dot ? dot : p);
}
PT WINAPI F(PathGetArgs)(PCT p)
{
    if (!p)
        return NULL;
    BOOL q = FALSE;
    for (; *p; p++) {
        if (*p == '"')
            q = !q;
        else if (*p == ' ' && !q)
            return (PT)(p + 1);
    }
    return (PT)p;
}
void WINAPI F(PathRemoveArgs)(PT p)
{
    if (!p)
        return;
    PT a = F(PathGetArgs)(p);
    if (*a)
        a[-1] = 0;
    else if (a > p && a[-1] == ' ')
        a[-1] = 0;
}
int WINAPI F(PathGetDriveNumber)(PCT p)
{
    if (!p || !p[0] || p[1] != ':')
        return -1;
    unsigned c = TU(p[0]);
    return (c >= 'A' && c <= 'Z') ? (int)(c - 'A') : -1;
}
BOOL WINAPI F(PathIsUNC)(PCT p) { return p && p[0] == '\\' && p[1] == '\\'; }
BOOL WINAPI F(PathIsUNCServer)(PCT p)
{
    return F(PathIsUNC)(p) && !F(StrChr)(p + 2, '\\');
}
BOOL WINAPI F(PathIsUNCServerShare)(PCT p)
{
    if (!F(PathIsUNC)(p))
        return FALSE;
    PT s = F(StrChr)(p + 2, '\\');
    return s && s[1] && !F(StrChr)(s + 1, '\\');
}
BOOL WINAPI F(PathIsRelative)(PCT p)
{
    if (!p || !*p)
        return TRUE;
    if (p[0] == '\\')
        return FALSE;
    if (p[1] == ':')
        return FALSE;
    return TRUE;
}
BOOL WINAPI F(PathIsRoot)(PCT p)
{
    if (!p || !*p)
        return FALSE;
    if (p[0] == '\\' && !p[1])
        return TRUE;
    if (p[1] == ':' && p[2] == '\\' && !p[3])
        return TRUE;
    if (F(PathIsUNC)(p)) {
        int seps = 0;
        for (PCT q = p + 2; *q; q++)
            if (*q == '\\') {
                seps++;
                if (seps > 1 || q[1] == 0)
                    return seps == 1 && q[1] == 0;
            }
        return seps <= 1;
    }
    return FALSE;
}
PT WINAPI F(PathSkipRoot)(PCT p)
{
    if (!p)
        return NULL;
    if (F(PathIsUNC)(p)) {
        PCT s = p + 2;
        int n = 0;
        for (; *s; s++)
            if (*s == '\\' && ++n == 2)
                return (PT)(s + 1);
        return NULL;
    }
    if (p[0] && p[1] == ':' && p[2] == '\\')
        return (PT)(p + 3);
    if (p[0] == '\\')
        return (PT)(p + 1);
    return NULL;
}
BOOL WINAPI F(PathStripToRoot)(PT p)
{
    if (!p)
        return FALSE;
    PT s = F(PathSkipRoot)(p);
    if (s) {
        *s = 0;
        return TRUE;
    }
    if (p[0] && p[1] == ':') {
        p[2] = 0;
        return TRUE;
    }
    return FALSE;
}
PT WINAPI F(PathBuildRoot)(PT out, int drive)
{
    if (out && drive >= 0 && drive < 26) {
        out[0] = (TCH)('A' + drive);
        out[1] = ':';
        out[2] = '\\';
        out[3] = 0;
    }
    return out;
}
PT WINAPI F(PathAddBackslash)(PT p)
{
    if (!p)
        return NULL;
    int n = F(tlen)(p);
    if (n >= MAX_PATH - 1)
        return NULL;
    if (n && p[n - 1] != '\\') {
        p[n++] = '\\';
        p[n] = 0;
    }
    return p + n;
}
PT WINAPI F(PathRemoveBackslash)(PT p)
{
    if (!p)
        return NULL;
    int n = F(tlen)(p);
    if (n && p[n - 1] == '\\' && !F(PathIsRoot)(p)) {
        p[n - 1] = 0;
        return p + n - 1;
    }
    return n ? p + n - 1 : p;
}
BOOL WINAPI F(PathRemoveFileSpec)(PT p)
{
    if (!p || !*p)
        return FALSE;
    PT start = p, last = NULL;
    if (p[0] && p[1] == ':')
        start = p + 2;
    if (F(PathIsUNC)(p))
        start = p + 2;
    else if (*start == '\\')
        start++;
    for (PT q = start; *q; q++)
        if (*q == '\\')
            last = q;
    if (last) {
        *last = 0;
        return TRUE;
    }
    if (*start) {
        *start = 0;
        return TRUE;
    }
    if (start > p && start[-1] == '\\' && start - 1 > p && p[1] != ':') {
        /* "\\" alone stays */
    }
    return FALSE;
}
void WINAPI F(PathStripPath)(PT p)
{
    if (!p)
        return;
    PT f = F(PathFindFileName)(p);
    if (f != p)
        F(tmove)(p, f);
}
void WINAPI F(PathRemoveExtension)(PT p)
{
    if (p)
        *F(PathFindExtension)(p) = 0;
}
BOOL WINAPI F(PathAddExtension)(PT p, PCT ext)
{
    if (!p)
        return FALSE;
    if (*F(PathFindExtension)(p))
        return FALSE;
    if (!ext || !*ext)
        ext = TS(".exe");
    if (F(tlen)(p) + F(tlen)(ext) >= MAX_PATH)
        return FALSE;
    F(tcpy)(p + F(tlen)(p), ext);
    return TRUE;
}
BOOL WINAPI F(PathRenameExtension)(PT p, PCT ext)
{
    if (!p || !ext)
        return FALSE;
    PT e = F(PathFindExtension)(p);
    if ((e - p) + F(tlen)(ext) >= MAX_PATH)
        return FALSE;
    F(tcpy)(e, ext);
    return TRUE;
}
void WINAPI F(PathRemoveBlanks)(PT p)
{
    if (!p)
        return;
    PT s = p;
    while (*s == ' ')
        s++;
    if (s != p)
        F(tmove)(p, s);
    int n = F(tlen)(p);
    while (n && p[n - 1] == ' ')
        p[--n] = 0;
}
void WINAPI F(PathQuoteSpaces)(PT p)
{
    if (!p)
        return;
    int n = F(tlen)(p);
    if (!F(StrChr)(p, ' ') || n + 3 > MAX_PATH || p[0] == '"')
        return;
    for (int i = n; i >= 0; i--)
        p[i + 1] = p[i];
    p[0] = '"';
    p[n + 1] = '"';
    p[n + 2] = 0;
}
void WINAPI F(PathUnquoteSpaces)(PT p)
{
    if (!p)
        return;
    int n = F(tlen)(p);
    if (n >= 2 && p[0] == '"' && p[n - 1] == '"') {
        p[n - 1] = 0;
        F(tmove)(p, p + 1);
    }
}

/* collapse "." and ".." components; the root (C:\, \\server\share\, \) is kept */
BOOL WINAPI F(PathCanonicalize)(PT out, PCT in)
{
    if (!out || !in) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    TCH buf[MAX_PATH * 2];
    int o = 0;
    PCT s = in;
    if (!*s) {
        out[0] = '\\';
        out[1] = 0;
        return TRUE;
    }
    /* copy the root */
    if (s[0] && s[1] == ':') {
        buf[o++] = s[0];
        buf[o++] = ':';
        s += 2;
        if (*s == '\\')
            buf[o++] = *s++;
    } else if (s[0] == '\\' && s[1] == '\\') {
        buf[o++] = '\\';
        buf[o++] = '\\';
        s += 2;
        for (int part = 0; part < 2 && *s; part++) {
            while (*s && *s != '\\')
                buf[o++] = *s++;
            if (*s == '\\')
                buf[o++] = *s++;
        }
    } else if (s[0] == '\\')
        buf[o++] = *s++;
    int root = o;
    while (*s) {
        PCT e = s;
        while (*e && *e != '\\')
            e++;
        int len = (int)(e - s);
        BOOL trailing = *e == '\\';
        if (len == 1 && s[0] == '.') {
            /* skip */
        } else if (len == 2 && s[0] == '.' && s[1] == '.') {
            /* drop the previous component */
            if (o > root) {
                int k = o;
                if (buf[k - 1] == '\\')
                    k--;
                while (k > root && buf[k - 1] != '\\')
                    k--;
                o = k;
            }
        } else {
            if (o + len + 2 >= (int)(sizeof buf / sizeof buf[0]))
                return FALSE;
            for (int i = 0; i < len; i++)
                buf[o++] = s[i];
            if (trailing)
                buf[o++] = '\\';
        }
        s = trailing ? e + 1 : e;
    }
    /* a component removed after "x\.." leaves no trailing separator unless the input had one */
    int inlen = F(tlen)(in);
    BOOL want_trail = inlen && in[inlen - 1] == '\\';
    if (o > root && buf[o - 1] == '\\' && !want_trail)
        o--;
    if (o == 0) {
        buf[o++] = '\\';
    }
    buf[o] = 0;
    if (o >= MAX_PATH) {
        SetLastError(ERROR_FILENAME_EXCED_RANGE);
        return FALSE;
    }
    F(tcpy)(out, buf);
    return TRUE;
}

PT WINAPI F(PathCombine)(PT out, PCT dir, PCT file)
{
    if (!out || (!dir && !file))
        return NULL;
    TCH tmp[MAX_PATH * 2];
    if (!file || !*file) {
        F(StrCpyN)(tmp, dir, MAX_PATH * 2);
    } else if (!dir || !*dir || !F(PathIsRelative)(file)) {
        if (dir && *dir && file[0] == '\\' && file[1] != '\\') {
            /* "\x" is relative to the root of dir */
            F(StrCpyN)(tmp, dir, MAX_PATH);
            F(PathStripToRoot)(tmp);
            int l = F(tlen)(tmp);
            if (l && tmp[l - 1] == '\\')
                tmp[--l] = 0;
            F(StrCpyN)(tmp + l, file, MAX_PATH);
        } else
            F(StrCpyN)(tmp, file, MAX_PATH * 2);
    } else {
        F(StrCpyN)(tmp, dir, MAX_PATH);
        int l = F(tlen)(tmp);
        if (l && tmp[l - 1] != '\\')
            tmp[l++] = '\\';
        F(StrCpyN)(tmp + l, file, MAX_PATH * 2 - l);
    }
    if (!F(PathCanonicalize)(out, tmp)) {
        out[0] = 0;
        return NULL;
    }
    return out;
}
BOOL WINAPI F(PathAppend)(PT p, PCT more)
{
    if (!p || !more)
        return FALSE;
    while (*more == '\\' && !(more[1] == '\\'))
        more++;
    TCH tmp[MAX_PATH];
    if (!F(PathCombine)(tmp, p, more))
        return FALSE;
    F(tcpy)(p, tmp);
    return TRUE;
}

static BOOL F(match1)(PCT f, PCT fend, PCT m, PCT mend)
{
    while (m < mend) {
        if (*m == '*') {
            m++;
            while (m < mend && *m == '*')
                m++;
            if (m == mend)
                return TRUE;
            for (PCT t = f; t <= fend; t++)
                if (F(match1)(t, fend, m, mend))
                    return TRUE;
            return FALSE;
        }
        if (f == fend)
            return FALSE;
        if (*m != '?' && TU(*m) != TU(*f))
            return FALSE;
        m++;
        f++;
    }
    return f == fend;
}
BOOL WINAPI F(PathMatchSpec)(PCT file, PCT spec)
{
    if (!file || !spec)
        return FALSE;
    int fl = F(tlen)(file);
    while (*spec) {
        while (*spec == ' ' || *spec == ';')
            spec++;
        PCT e = spec;
        while (*e && *e != ';')
            e++;
        PCT t = e;
        while (t > spec && t[-1] == ' ')
            t--;
        if (t - spec == 3 && spec[0] == '*' && spec[1] == '.' && spec[2] == '*')
            return TRUE;
        if (t > spec && F(match1)(file, file + fl, spec, t))
            return TRUE;
        spec = e;
    }
    return FALSE;
}
PT WINAPI F(PathFindNextComponent)(PCT p)
{
    if (!p || !*p)
        return NULL;
    while (*p && *p != '\\')
        p++;
    return (PT)(*p ? p + 1 : p);
}
int WINAPI F(PathCommonPrefix)(PCT a, PCT b, PT out)
{
    int i = 0, last = 0;
    if (!a || !b)
        return 0;
    for (;; i++) {
        BOOL enda = !a[i] || a[i] == '\\', endb = !b[i] || b[i] == '\\';
        if (enda && endb)
            last = i;
        if (!a[i] || !b[i] || TU(a[i]) != TU(b[i]))
            break;
    }
    if (a[0] && a[1] == ':' && last == 2 && a[2] == '\\' && b[2] == '\\')
        last = 3;
    if (out) {
        for (int k = 0; k < last; k++)
            out[k] = a[k];
        out[last] = 0;
    }
    return last;
}
BOOL WINAPI F(PathIsPrefix)(PCT pre, PCT p)
{
    return pre && p && F(PathCommonPrefix)(pre, p, NULL) == F(tlen)(pre);
}
BOOL WINAPI F(PathIsSameRoot)(PCT a, PCT b)
{
    TCH x[MAX_PATH], y[MAX_PATH];
    F(StrCpyN)(x, a, MAX_PATH);
    F(StrCpyN)(y, b, MAX_PATH);
    F(PathStripToRoot)(x);
    F(PathStripToRoot)(y);
    return x[0] && !F(StrCmpI)(x, y);
}
BOOL WINAPI F(PathIsFileSpec)(PCT p)
{
    for (; p && *p; p++)
        if (*p == '\\' || *p == ':')
            return FALSE;
    return TRUE;
}
BOOL WINAPI F(PathIsURL)(PCT p)
{
    if (!p)
        return FALSE;
    int i = 0;
    while ((p[i] >= 'a' && p[i] <= 'z') || (p[i] >= 'A' && p[i] <= 'Z') || (p[i] >= '0' && p[i] <= '9') ||
           p[i] == '+' || p[i] == '-' || p[i] == '.')
        i++;
    return i > 1 && p[i] == ':';
}
BOOL WINAPI F(PathIsNetworkPath)(PCT p) { return F(PathIsUNC)(p); }
BOOL WINAPI F(PathMakePretty)(PT p)
{
    if (!p)
        return FALSE;
    for (PT q = p; *q; q++)
        if (TC(*q) >= 'a' && TC(*q) <= 'z')
            return FALSE;
    for (PT q = p; *q; q++)
        if (*q >= 'A' && *q <= 'Z')
            *q += 32;
    return TRUE;
}
UINT WINAPI F(PathGetCharType)(TCH c)
{
    unsigned u = TC(c);
    if (u < ' ' || u == '"' || u == '<' || u == '>' || u == '|')
        return 0; /* GCT_INVALID */
    if (u == '*' || u == '?')
        return 1; /* GCT_WILD */
    if (u == '\\' || u == ':')
        return 8; /* GCT_SEPARATOR */
    if (u == ' ' || u == ';' || u == ',' || u == '+' || u == '=' || u == '[' || u == ']' || u == '/')
        return 4; /* GCT_LFNCHAR */
    return 4 | 2; /* GCT_LFNCHAR | GCT_SHORTCHAR */
}

#if WIDE
#define K_ATTR GetFileAttributesW
#define K_FIND_DATA WIN32_FIND_DATAW
#define K_FINDFIRST FindFirstFileW
#define K_FINDNEXT FindNextFileW
#define K_FULLPATH GetFullPathNameW
#define K_SEARCH SearchPathW
#else
#define K_ATTR GetFileAttributesA
#define K_FIND_DATA WIN32_FIND_DATAA
#define K_FINDFIRST FindFirstFileA
#define K_FINDNEXT FindNextFileA
#define K_FULLPATH GetFullPathNameA
#define K_SEARCH SearchPathA
#endif

BOOL WINAPI F(PathFileExists)(PCT p)
{
    if (!p || !*p)
        return FALSE;
    UINT old = SetErrorMode(SEM_FAILCRITICALERRORS);
    DWORD a = K_ATTR(p);
    SetErrorMode(old);
    return a != INVALID_FILE_ATTRIBUTES;
}
BOOL WINAPI F(PathIsDirectory)(PCT p)
{
    if (!p || !*p)
        return FALSE;
    DWORD a = K_ATTR(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
BOOL WINAPI F(PathIsDirectoryEmpty)(PCT p)
{
    TCH pat[MAX_PATH + 4];
    K_FIND_DATA fd;
    if (!F(PathIsDirectory)(p))
        return FALSE;
    F(StrCpyN)(pat, p, MAX_PATH);
    F(PathAppend)(pat, TS("*.*"));
    HANDLE h = K_FINDFIRST(pat, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return TRUE;
    BOOL empty = TRUE;
    do {
        PCT n = fd.cFileName;
        if (!(n[0] == '.' && (!n[1] || (n[1] == '.' && !n[2])))) {
            empty = FALSE;
            break;
        }
    } while (K_FINDNEXT(h, &fd));
    FindClose(h);
    return empty;
}
BOOL WINAPI F(PathSearchAndQualify)(PCT p, PT out, UINT n)
{
    TCH tmp[MAX_PATH];
    if (F(PathIsFileSpec)(p) && K_SEARCH(NULL, p, NULL, MAX_PATH, tmp, NULL)) {
        F(StrCpyN)(out, tmp, n);
        return TRUE;
    }
    return K_FULLPATH(p, n, out, NULL) != 0;
}
BOOL WINAPI F(PathFindOnPath)(PT p, PCT *dirs)
{
    TCH tmp[MAX_PATH];
    if (dirs)
        for (; *dirs; dirs++) {
            if (!F(PathCombine)(tmp, *dirs, p))
                continue;
            if (F(PathFileExists)(tmp)) {
                F(tcpy)(p, tmp);
                return TRUE;
            }
        }
    if (K_SEARCH(NULL, p, NULL, MAX_PATH, tmp, NULL)) {
        F(tcpy)(p, tmp);
        return TRUE;
    }
    return FALSE;
}
/* "C:\a\b\c" relative to "C:\a\x" -> "..\b\c" */
BOOL WINAPI F(PathRelativePathTo)(PT out, PCT from, DWORD afrom, PCT to, DWORD ato)
{
    TCH f[MAX_PATH], t[MAX_PATH];
    if (!out || !from || !to)
        return FALSE;
    out[0] = 0;
    F(StrCpyN)(f, from, MAX_PATH);
    F(StrCpyN)(t, to, MAX_PATH);
    if (!(afrom & FILE_ATTRIBUTE_DIRECTORY))
        F(PathRemoveFileSpec)(f);
    if (!F(PathIsSameRoot)(f, t))
        return FALSE;
    int c = F(PathCommonPrefix)(f, t, NULL);
    PCT rest = f + c;
    int o = 0;
    if (*rest == '\\')
        rest++;
    if (*rest) {
        out[o++] = '.';
        out[o++] = '.';
        for (; *rest; rest++)
            if (*rest == '\\' && rest[1]) {
                out[o++] = '\\';
                out[o++] = '.';
                out[o++] = '.';
            }
    } else
        out[o++] = '.';
    PCT tr = t + c;
    if (*tr && *tr != '\\')
        out[o++] = '\\';
    F(tcpy)(out + o, tr);
    return TRUE;
}
/* "C:\very\long\path\file.txt" -> "C:\very\...\file.txt" within max characters */
BOOL WINAPI F(PathCompactPathEx)(PT out, PCT src, UINT max, DWORD flags)
{
    if (!out || !src || !max)
        return FALSE;
    int n = F(tlen)(src);
    if ((UINT)n < max) {
        F(tcpy)(out, src);
        return TRUE;
    }
    PCT file = F(PathFindFileName)(src);
    int fl = F(tlen)(file);
    if ((UINT)fl + 3 >= max) {
        /* only part of the file name fits */
        int keep = (int)max - 4;
        if (keep < 0)
            keep = 0;
        for (int i = 0; i < keep; i++)
            out[i] = file[i];
        F(tcpy)(out + keep, TS("..."));
        out[max - 1] = 0;
        return TRUE;
    }
    int head = (int)max - 1 - fl - 4;
    if (head < 0)
        head = 0;
    for (int i = 0; i < head; i++)
        out[i] = src[i];
    F(tcpy)(out + head, TS("...\\"));
    F(tcpy)(out + head + 4, file);
    return TRUE;
}
#undef K_ATTR
#undef K_FIND_DATA
#undef K_FINDFIRST
#undef K_FINDNEXT
#undef K_FULLPATH
#undef K_SEARCH

/* ================================================================== formatter */
int WINAPI F(wvnsprintf)(PT out, int limit, PCT fmt, va_list ap)
{
    int o = 0;
    if (!out || limit <= 0)
        return -1;
#define PUT(c)                                                                                                       \
    do {                                                                                                             \
        if (o < limit - 1)                                                                                           \
            out[o] = (TCH)(c);                                                                                       \
        o++;                                                                                                         \
    } while (0)
    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            PUT(*fmt);
            continue;
        }
        fmt++;
        int left = 0, zero = 0, width = 0, prec = -1, lng = 0, hsz = 0, hash = 0;
        for (;; fmt++) {
            if (*fmt == '-')
                left = 1;
            else if (*fmt == '0')
                zero = 1;
            else if (*fmt == '#')
                hash = 1;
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
        for (;; fmt++) {
            if (*fmt == 'l' || *fmt == 'w')
                lng = 1;
            else if (*fmt == 'h')
                hsz = 1;
            else if (*fmt == 'I' && fmt[1] == '6' && fmt[2] == '4') {
                lng = 2;
                fmt += 2;
            } else
                break;
        }
        TCH num[32];
        int nl = 0, neg = 0;
        switch (*fmt) {
        case 'c':
        case 'C': {
            int c = va_arg(ap, int);
            for (int i = 1; i < width && !left; i++)
                PUT(' ');
            PUT(c);
            for (int i = 1; i < width && left; i++)
                PUT(' ');
            continue;
        }
        case 's':
        case 'S': {
            /* %s is the native width, %S the other; %ls wide, %hs narrow */
            int wide = (*fmt == 's') ? WIDE : !WIDE;
            if (lng)
                wide = 1;
            if (hsz)
                wide = 0;
            const void *s = va_arg(ap, const void *);
            if (!s)
                s = wide ? (const void *)L"(null)" : (const void *)"(null)";
            int l = 0;
            if (wide)
                while (((const WCHAR *)s)[l] && (prec < 0 || l < prec))
                    l++;
            else
                while (((const char *)s)[l] && (prec < 0 || l < prec))
                    l++;
            for (int i = l; i < width && !left; i++)
                PUT(' ');
            for (int i = 0; i < l; i++)
                PUT(wide ? ((const WCHAR *)s)[i] : (unsigned char)((const char *)s)[i]);
            for (int i = l; i < width && left; i++)
                PUT(' ');
            continue;
        }
        case 'd':
        case 'i':
        case 'u':
        case 'x':
        case 'X':
        case 'o':
        case 'p': {
            unsigned long long v;
            int base = 10;
            if (*fmt == 'd' || *fmt == 'i') {
                long long sv = lng == 2 ? va_arg(ap, long long) : (long long)va_arg(ap, int);
                if (hsz)
                    sv = (short)sv;
                neg = sv < 0;
                v = neg ? (unsigned long long)(-sv) : (unsigned long long)sv;
            } else {
                v = lng == 2 ? va_arg(ap, unsigned long long) : (unsigned long long)va_arg(ap, unsigned);
                if (hsz)
                    v = (unsigned short)v;
                base = (*fmt == 'o') ? 8 : (*fmt == 'u') ? 10 : 16;
                if (*fmt == 'p') {
                    width = 8;
                    zero = 1;
                }
            }
            const char *dig = (*fmt == 'x') ? "0123456789abcdef" : "0123456789ABCDEF";
            do {
                num[nl++] = (TCH)dig[v % base];
                v /= base;
            } while (v);
            while (nl < prec)
                num[nl++] = '0';
            int total = nl + neg + ((hash && base == 16) ? 2 : 0);
            if (!left && !zero)
                for (int i = total; i < width; i++)
                    PUT(' ');
            if (neg)
                PUT('-');
            if (hash && base == 16) {
                PUT('0');
                PUT(*fmt == 'X' ? 'X' : 'x');
            }
            if (!left && zero)
                for (int i = total; i < width; i++)
                    PUT('0');
            while (nl)
                PUT(num[--nl]);
            if (left)
                for (int i = total; i < width; i++)
                    PUT(' ');
            continue;
        }
        case '%':
            PUT('%');
            continue;
        default:
            if (!*fmt)
                fmt--;
            else
                PUT(*fmt);
            continue;
        }
    }
#undef PUT
    if (o < limit) {
        out[o] = 0;
        return o;
    }
    out[limit - 1] = 0;
    return -1;
}

#undef PT
#undef PCT
#undef TU
#undef TC
#undef ISSEP
