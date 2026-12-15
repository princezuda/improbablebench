/* Strings, code pages (1252 ANSI, 437 OEM) and locale information. */
#include "k32.h"

/* code page 437 upper half -> Unicode */
static const WCHAR cp437[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7, 0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC,
    0x00C4, 0x00C5, 0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9, 0x00FF, 0x00D6, 0x00DC, 0x00A2,
    0x00A3, 0x00A5, 0x20A7, 0x0192, 0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA, 0x00BF, 0x2310,
    0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB, 0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556,
    0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510, 0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C,
    0x255E, 0x255F, 0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567, 0x2568, 0x2564, 0x2565, 0x2559,
    0x2558, 0x2552, 0x2553, 0x256B, 0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580, 0x03B1, 0x00DF,
    0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4, 0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,
    0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248, 0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2,
    0x25A0, 0x00A0,
};

/* 1252: 0x80-0x9F differ from Latin-1 */
static const WCHAR cp1252_80[32] = {
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D,
    0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A,
    0x0153, 0x009D, 0x017E, 0x0178,
};

static WCHAR to_uni(UINT cp, u8 c)
{
    if (c < 128)
        return c;
    if (cp == 437 || cp == CP_OEMCP)
        return cp437[c - 128];
    if (c < 0xA0)
        return cp1252_80[c - 0x80];
    return c;
}

static int from_uni(UINT cp, WCHAR w)
{
    if (w < 128)
        return w;
    if (cp == 437 || cp == CP_OEMCP) {
        for (int i = 0; i < 128; i++)
            if (cp437[i] == w)
                return 128 + i;
        return -1;
    }
    if (w >= 0xA0 && w <= 0xFF)
        return w;
    for (int i = 0; i < 32; i++)
        if (cp1252_80[i] == w)
            return 0x80 + i;
    return -1;
}

int WINAPI MultiByteToWideChar(UINT cp, DWORD flags, LPCCH src, int n, LPWSTR dst, int cap)
{
    if (!src) {
        set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (n < 0)
        n = k_strlen(src) + 1;
    if (cp == CP_UTF8) {
        int out = 0;
        for (int i = 0; i < n;) {
            u32 c = (u8)src[i];
            int len = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
            if (i + len > n)
                len = n - i;
            if (len == 2) c = ((c & 0x1F) << 6) | (src[i + 1] & 0x3F);
            else if (len == 3) c = ((c & 0x0F) << 12) | ((src[i + 1] & 0x3F) << 6) | (src[i + 2] & 0x3F);
            else if (len == 4) c = '?';
            i += len;
            if (cap) {
                if (out >= cap) {
                    set_last_error(ERROR_INSUFFICIENT_BUFFER);
                    return 0;
                }
                dst[out] = (WCHAR)c;
            }
            out++;
        }
        return out;
    }
    if (!cap)
        return n;
    if (cap < n) {
        set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    for (int i = 0; i < n; i++)
        dst[i] = to_uni(cp, (u8)src[i]);
    return n;
}

int WINAPI WideCharToMultiByte(UINT cp, DWORD flags, LPCWCH src, int n, LPSTR dst, int cap, LPCCH def, LPBOOL used)
{
    if (!src) {
        set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (n < 0)
        n = k_wcslen(src) + 1;
    if (used)
        *used = FALSE;
    if (cp == CP_UTF8) {
        int out = 0;
        for (int i = 0; i < n; i++) {
            u32 c = src[i];
            u8 b[3];
            int len;
            if (c < 0x80) { b[0] = c; len = 1; }
            else if (c < 0x800) { b[0] = 0xC0 | (c >> 6); b[1] = 0x80 | (c & 0x3F); len = 2; }
            else { b[0] = 0xE0 | (c >> 12); b[1] = 0x80 | ((c >> 6) & 0x3F); b[2] = 0x80 | (c & 0x3F); len = 3; }
            if (cap) {
                if (out + len > cap) {
                    set_last_error(ERROR_INSUFFICIENT_BUFFER);
                    return 0;
                }
                memcpy(dst + out, b, len);
            }
            out += len;
        }
        return out;
    }
    if (!cap)
        return n;
    if (cap < n) {
        set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    for (int i = 0; i < n; i++) {
        int c = from_uni(cp, src[i]);
        if (c < 0) {
            c = def ? *def : '?';
            if (used)
                *used = TRUE;
        }
        dst[i] = (char)c;
    }
    return n;
}

int k32_a2w(const char *a, WCHAR *w, int n) { return MultiByteToWideChar(CP_ACP, 0, a, -1, w, n); }
int k32_w2a(const WCHAR *w, char *a, int n)
{
    int r = WideCharToMultiByte(CP_ACP, 0, w, -1, a, n, NULL, NULL);
    if (!r && n) {
        /* truncate rather than fail */
        int i = 0;
        for (; i + 1 < n && w[i]; i++)
            a[i] = w[i] < 256 ? (char)w[i] : '?';
        a[i] = 0;
        return i + 1;
    }
    return r;
}

char *k32_w2a_alloc(const WCHAR *w)
{
    if (!w)
        return NULL;
    int n = k_wcslen(w) + 1;
    char *a = k32_alloc(n * 2);
    if (a)
        k32_w2a(w, a, n * 2);
    return a;
}

WCHAR *k32_a2w_alloc(const char *a)
{
    if (!a)
        return NULL;
    int n = k_strlen(a) + 1;
    WCHAR *w = k32_alloc(n * 2);
    if (w)
        k32_a2w(a, w, n);
    return w;
}

BOOL WINAPI IsValidCodePage(UINT cp) { return cp == 437 || cp == 1252 || cp == CP_UTF8 || cp == 850; }
UINT WINAPI GetACP(void) { return 1252; }
UINT WINAPI GetOEMCP(void) { return 437; }
BOOL WINAPI GetCPInfo(UINT cp, LPCPINFO ci)
{
    memset(ci, 0, sizeof *ci);
    ci->MaxCharSize = cp == CP_UTF8 ? 4 : 1;
    ci->DefaultChar[0] = '?';
    return TRUE;
}
BOOL WINAPI IsDBCSLeadByte(BYTE c) { return FALSE; }
BOOL WINAPI IsDBCSLeadByteEx(UINT cp, BYTE c) { return FALSE; }

/* ------------------------------------------------------------------ lstr */
int WINAPI lstrlenA(LPCSTR s) { return s ? k_strlen(s) : 0; }
int WINAPI lstrlenW(LPCWSTR s) { return s ? k_wcslen(s) : 0; }
LPSTR WINAPI lstrcpyA(LPSTR d, LPCSTR s)
{
    if (!d || !s)
        return NULL;
    k_strcpy(d, s);
    return d;
}
LPWSTR WINAPI lstrcpyW(LPWSTR d, LPCWSTR s)
{
    if (!d || !s)
        return NULL;
    int i = 0;
    while ((d[i] = s[i]))
        i++;
    return d;
}
LPSTR WINAPI lstrcpynA(LPSTR d, LPCSTR s, int n)
{
    if (!d || !s || n <= 0)
        return d;
    k_strncpy0(d, s, n);
    return d;
}
LPWSTR WINAPI lstrcpynW(LPWSTR d, LPCWSTR s, int n)
{
    if (!d || !s || n <= 0)
        return d;
    int i = 0;
    for (; i + 1 < n && s[i]; i++)
        d[i] = s[i];
    d[i] = 0;
    return d;
}
LPSTR WINAPI lstrcatA(LPSTR d, LPCSTR s)
{
    if (!d || !s)
        return d;
    k_strcpy(d + k_strlen(d), s);
    return d;
}
LPWSTR WINAPI lstrcatW(LPWSTR d, LPCWSTR s)
{
    if (!d || !s)
        return d;
    lstrcpyW(d + k_wcslen(d), s);
    return d;
}

/* collation close to Windows: case-insensitive compares ignore case first */
int WINAPI lstrcmpA(LPCSTR a, LPCSTR b)
{
    if (!a) a = "";
    if (!b) b = "";
    int r = k_stricmp(a, b);
    if (r)
        return r < 0 ? -1 : 1;
    while (*a && *a == *b)
        a++, b++;
    /* lower case sorts before upper case in the Windows collation */
    if (*a == *b)
        return 0;
    return ((u8)*a > (u8)*b) ? -1 : 1;
}
int WINAPI lstrcmpiA(LPCSTR a, LPCSTR b)
{
    if (!a) a = "";
    if (!b) b = "";
    int r = k_stricmp(a, b);
    return r < 0 ? -1 : r > 0 ? 1 : 0;
}
int WINAPI lstrcmpW(LPCWSTR a, LPCWSTR b)
{
    if (!a) a = L"";
    if (!b) b = L"";
    while (*a && *a == *b)
        a++, b++;
    return *a < *b ? -1 : *a > *b ? 1 : 0;
}
int WINAPI lstrcmpiW(LPCWSTR a, LPCWSTR b)
{
    if (!a) a = L"";
    if (!b) b = L"";
    for (;; a++, b++) {
        WCHAR x = *a < 128 ? k_toupper(*a) : *a, y = *b < 128 ? k_toupper(*b) : *b;
        if (x != y)
            return x < y ? -1 : 1;
        if (!x)
            return 0;
    }
}

int WINAPI CompareStringA(LCID lcid, DWORD flags, LPCSTR a, int na, LPCSTR b, int nb)
{
    if (na < 0) na = k_strlen(a);
    if (nb < 0) nb = k_strlen(b);
    int n = na < nb ? na : nb;
    for (int i = 0; i < n; i++) {
        int x = (u8)a[i], y = (u8)b[i];
        if (flags & NORM_IGNORECASE) {
            x = k_toupper(x);
            y = k_toupper(y);
        }
        if (x != y)
            return x < y ? CSTR_LESS_THAN : CSTR_GREATER_THAN;
    }
    return na < nb ? CSTR_LESS_THAN : na > nb ? CSTR_GREATER_THAN : CSTR_EQUAL;
}

int WINAPI CompareStringW(LCID lcid, DWORD flags, LPCWSTR a, int na, LPCWSTR b, int nb)
{
    if (na < 0) na = k_wcslen(a);
    if (nb < 0) nb = k_wcslen(b);
    int n = na < nb ? na : nb;
    for (int i = 0; i < n; i++) {
        int x = a[i], y = b[i];
        if ((flags & NORM_IGNORECASE) && x < 128 && y < 128) {
            x = k_toupper(x);
            y = k_toupper(y);
        }
        if (x != y)
            return x < y ? CSTR_LESS_THAN : CSTR_GREATER_THAN;
    }
    return na < nb ? CSTR_LESS_THAN : na > nb ? CSTR_GREATER_THAN : CSTR_EQUAL;
}

int WINAPI LCMapStringA(LCID lcid, DWORD flags, LPCSTR src, int n, LPSTR dst, int cap)
{
    if (n < 0)
        n = k_strlen(src) + 1;
    if (!cap)
        return n;
    if (cap < n) {
        set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    for (int i = 0; i < n; i++) {
        char c = src[i];
        if (flags & LCMAP_UPPERCASE)
            c = k_toupper((u8)c);
        else if (flags & LCMAP_LOWERCASE)
            c = k_tolower((u8)c);
        dst[i] = c;
    }
    return n;
}

int WINAPI LCMapStringW(LCID lcid, DWORD flags, LPCWSTR src, int n, LPWSTR dst, int cap)
{
    if (n < 0)
        n = k_wcslen(src) + 1;
    if (!cap)
        return n;
    if (cap < n) {
        set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    for (int i = 0; i < n; i++) {
        WCHAR c = src[i];
        if (c < 128) {
            if (flags & LCMAP_UPPERCASE)
                c = k_toupper(c);
            else if (flags & LCMAP_LOWERCASE)
                c = k_tolower(c);
        }
        dst[i] = c;
    }
    return n;
}

static WORD ctype1(int c)
{
    WORD t = 0;
    if (c >= 'A' && c <= 'Z') t |= C1_UPPER | C1_ALPHA;
    if (c >= 'a' && c <= 'z') t |= C1_LOWER | C1_ALPHA;
    if (c >= '0' && c <= '9') t |= C1_DIGIT;
    if (c == ' ' || (c >= 9 && c <= 13)) t |= C1_SPACE;
    if (c == ' ' || c == '\t') t |= C1_BLANK;
    if ((c >= 33 && c <= 47) || (c >= 58 && c <= 64) || (c >= 91 && c <= 96) || (c >= 123 && c <= 126)) t |= C1_PUNCT;
    if (c < 32 || c == 127) t |= C1_CNTRL;
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) t |= C1_XDIGIT;
    if (c >= 0xC0 && c <= 0xFF && c != 0xD7 && c != 0xF7) t |= C1_ALPHA | (c < 0xDF ? C1_UPPER : C1_LOWER);
    return t;
}

BOOL WINAPI GetStringTypeA(LCID l, DWORD type, LPCSTR s, int n, LPWORD out)
{
    if (n < 0)
        n = k_strlen(s) + 1;
    for (int i = 0; i < n; i++)
        out[i] = type == CT_CTYPE1 ? ctype1((u8)s[i]) : 0;
    return TRUE;
}
BOOL WINAPI GetStringTypeExA(LCID l, DWORD type, LPCSTR s, int n, LPWORD out) { return GetStringTypeA(l, type, s, n, out); }
BOOL WINAPI GetStringTypeW(DWORD type, LPCWSTR s, int n, LPWORD out)
{
    if (n < 0)
        n = k_wcslen(s) + 1;
    for (int i = 0; i < n; i++)
        out[i] = type == CT_CTYPE1 ? (s[i] < 256 ? ctype1(s[i]) : C1_ALPHA) : 0;
    return TRUE;
}

/* ------------------------------------------------------------------ locale */
LCID WINAPI GetUserDefaultLCID(void) { return 0x0409; }
LCID WINAPI GetSystemDefaultLCID(void) { return 0x0409; }
LANGID WINAPI GetUserDefaultLangID(void) { return 0x0409; }
LANGID WINAPI GetSystemDefaultLangID(void) { return 0x0409; }
LCID WINAPI GetThreadLocale(void) { return 0x0409; }
BOOL WINAPI SetThreadLocale(LCID l) { return TRUE; }
BOOL WINAPI IsValidLocale(LCID l, DWORD f) { return (l & 0x3FF) == 9; }

int WINAPI GetLocaleInfoA(LCID lcid, LCTYPE type, LPSTR buf, int n)
{
    const char *v;
    switch (type & ~LOCALE_NOUSEROVERRIDE) {
    case LOCALE_ILANGUAGE: v = "0409"; break;
    case LOCALE_SLANGUAGE: v = "English (United States)"; break;
    case LOCALE_SENGLANGUAGE: v = "English"; break;
    case LOCALE_SABBREVLANGNAME: v = "ENU"; break;
    case LOCALE_SNATIVELANGNAME: v = "English"; break;
    case LOCALE_ICOUNTRY: v = "1"; break;
    case LOCALE_SCOUNTRY: v = "United States"; break;
    case LOCALE_SENGCOUNTRY: v = "United States"; break;
    case LOCALE_SABBREVCTRYNAME: v = "USA"; break;
    case LOCALE_IDEFAULTLANGUAGE: v = "0409"; break;
    case LOCALE_IDEFAULTCOUNTRY: v = "1"; break;
    case LOCALE_IDEFAULTCODEPAGE: v = "437"; break;
    case LOCALE_IDEFAULTANSICODEPAGE: v = "1252"; break;
    case LOCALE_SLIST: v = ","; break;
    case LOCALE_IMEASURE: v = "1"; break;
    case LOCALE_SDECIMAL: v = "."; break;
    case LOCALE_STHOUSAND: v = ","; break;
    case LOCALE_SGROUPING: v = "3;0"; break;
    case LOCALE_IDIGITS: v = "2"; break;
    case LOCALE_ILZERO: v = "1"; break;
    case LOCALE_SNATIVEDIGITS: v = "0123456789"; break;
    case LOCALE_SCURRENCY: v = "$"; break;
    case LOCALE_SINTLSYMBOL: v = "USD"; break;
    case LOCALE_SMONDECIMALSEP: v = "."; break;
    case LOCALE_SMONTHOUSANDSEP: v = ","; break;
    case LOCALE_SMONGROUPING: v = "3;0"; break;
    case LOCALE_ICURRDIGITS: v = "2"; break;
    case LOCALE_IINTLCURRDIGITS: v = "2"; break;
    case LOCALE_ICURRENCY: v = "0"; break;
    case LOCALE_INEGCURR: v = "0"; break;
    case LOCALE_SDATE: v = "/"; break;
    case LOCALE_STIME: v = ":"; break;
    case LOCALE_SSHORTDATE: v = "M/d/yy"; break;
    case LOCALE_SLONGDATE: v = "dddd, MMMM dd, yyyy"; break;
    case LOCALE_STIMEFORMAT: v = "h:mm:ss tt"; break;
    case LOCALE_IDATE: v = "0"; break;
    case LOCALE_ILDATE: v = "0"; break;
    case LOCALE_ITIME: v = "0"; break;
    case LOCALE_ICENTURY: v = "0"; break;
    case LOCALE_ITLZERO: v = "0"; break;
    case LOCALE_IDAYLZERO: v = "0"; break;
    case LOCALE_IMONLZERO: v = "0"; break;
    case LOCALE_S1159: v = "AM"; break;
    case LOCALE_S2359: v = "PM"; break;
    case LOCALE_SDAYNAME1: v = "Monday"; break;
    case LOCALE_SDAYNAME2: v = "Tuesday"; break;
    case LOCALE_SDAYNAME3: v = "Wednesday"; break;
    case LOCALE_SDAYNAME4: v = "Thursday"; break;
    case LOCALE_SDAYNAME5: v = "Friday"; break;
    case LOCALE_SDAYNAME6: v = "Saturday"; break;
    case LOCALE_SDAYNAME7: v = "Sunday"; break;
    case LOCALE_SABBREVDAYNAME1: v = "Mon"; break;
    case LOCALE_SABBREVDAYNAME2: v = "Tue"; break;
    case LOCALE_SABBREVDAYNAME3: v = "Wed"; break;
    case LOCALE_SABBREVDAYNAME4: v = "Thu"; break;
    case LOCALE_SABBREVDAYNAME5: v = "Fri"; break;
    case LOCALE_SABBREVDAYNAME6: v = "Sat"; break;
    case LOCALE_SABBREVDAYNAME7: v = "Sun"; break;
    case LOCALE_SMONTHNAME1: v = "January"; break;
    case LOCALE_SMONTHNAME2: v = "February"; break;
    case LOCALE_SMONTHNAME3: v = "March"; break;
    case LOCALE_SMONTHNAME4: v = "April"; break;
    case LOCALE_SMONTHNAME5: v = "May"; break;
    case LOCALE_SMONTHNAME6: v = "June"; break;
    case LOCALE_SMONTHNAME7: v = "July"; break;
    case LOCALE_SMONTHNAME8: v = "August"; break;
    case LOCALE_SMONTHNAME9: v = "September"; break;
    case LOCALE_SMONTHNAME10: v = "October"; break;
    case LOCALE_SMONTHNAME11: v = "November"; break;
    case LOCALE_SMONTHNAME12: v = "December"; break;
    case LOCALE_SABBREVMONTHNAME1: v = "Jan"; break;
    case LOCALE_SABBREVMONTHNAME2: v = "Feb"; break;
    case LOCALE_SABBREVMONTHNAME3: v = "Mar"; break;
    case LOCALE_SABBREVMONTHNAME4: v = "Apr"; break;
    case LOCALE_SABBREVMONTHNAME5: v = "May"; break;
    case LOCALE_SABBREVMONTHNAME6: v = "Jun"; break;
    case LOCALE_SABBREVMONTHNAME7: v = "Jul"; break;
    case LOCALE_SABBREVMONTHNAME8: v = "Aug"; break;
    case LOCALE_SABBREVMONTHNAME9: v = "Sep"; break;
    case LOCALE_SABBREVMONTHNAME10: v = "Oct"; break;
    case LOCALE_SABBREVMONTHNAME11: v = "Nov"; break;
    case LOCALE_SABBREVMONTHNAME12: v = "Dec"; break;
    case LOCALE_IFIRSTDAYOFWEEK: v = "6"; break;
    case LOCALE_IFIRSTWEEKOFYEAR: v = "0"; break;
    case LOCALE_SNEGATIVESIGN: v = "-"; break;
    case LOCALE_SPOSITIVESIGN: v = ""; break;
    case LOCALE_INEGNUMBER: v = "1"; break;
    default:
        set_last_error(ERROR_INVALID_FLAGS);
        return 0;
    }
    int l = k_strlen(v) + 1;
    if (!n)
        return l;
    if (n < l) {
        set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    k_strcpy(buf, v);
    return l;
}

int WINAPI GetLocaleInfoW(LCID lcid, LCTYPE type, LPWSTR buf, int n)
{
    char tmp[128];
    int l = GetLocaleInfoA(lcid, type, tmp, sizeof tmp);
    if (!l)
        return 0;
    if (!n)
        return l;
    if (n < l)
        return 0;
    k32_a2w(tmp, buf, n);
    return l;
}

BOOL WINAPI SetLocaleInfoA(LCID l, LCTYPE t, LPCSTR v) { return TRUE; }

BOOL WINAPI EnumSystemLocalesA(LOCALE_ENUMPROCA f, DWORD fl)
{
    f("00000409");
    return TRUE;
}
BOOL WINAPI EnumSystemCodePagesA(CODEPAGE_ENUMPROCA f, DWORD fl)
{
    f("1252");
    f("437");
    return TRUE;
}

static const char *const dnames[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char *const mnames[12] = { "January", "February", "March", "April", "May", "June", "July",
                                        "August", "September", "October", "November", "December" };

int WINAPI GetDateFormatA(LCID l, DWORD flags, const SYSTEMTIME *st, LPCSTR fmt, LPSTR buf, int n)
{
    SYSTEMTIME now;
    if (!st) {
        GetLocalTime(&now);
        st = &now;
    }
    if (!fmt)
        fmt = (flags & DATE_LONGDATE) ? "dddd, MMMM dd, yyyy" : "M/d/yy";
    char out[128];
    int k = 0;
    for (const char *p = fmt; *p && k < 100;) {
        int run = 1;
        while (p[run] == p[0])
            run++;
        char tmp[32];
        tmp[0] = 0;
        if (*p == 'd') {
            if (run == 1) rtl_snprintf(tmp, sizeof tmp, "%d", st->wDay);
            else if (run == 2) rtl_snprintf(tmp, sizeof tmp, "%02d", st->wDay);
            else if (run == 3) rtl_snprintf(tmp, sizeof tmp, "%.3s", dnames[st->wDayOfWeek % 7]);
            else rtl_snprintf(tmp, sizeof tmp, "%s", dnames[st->wDayOfWeek % 7]);
        } else if (*p == 'M') {
            if (run == 1) rtl_snprintf(tmp, sizeof tmp, "%d", st->wMonth);
            else if (run == 2) rtl_snprintf(tmp, sizeof tmp, "%02d", st->wMonth);
            else if (run == 3) rtl_snprintf(tmp, sizeof tmp, "%.3s", mnames[(st->wMonth + 11) % 12]);
            else rtl_snprintf(tmp, sizeof tmp, "%s", mnames[(st->wMonth + 11) % 12]);
        } else if (*p == 'y') {
            if (run <= 2) rtl_snprintf(tmp, sizeof tmp, "%02d", st->wYear % 100);
            else rtl_snprintf(tmp, sizeof tmp, "%d", st->wYear);
        } else if (*p == '\'') {
            p++;
            while (*p && *p != '\'' && k < 100)
                out[k++] = *p++;
            if (*p)
                p++;
            continue;
        } else {
            for (int i = 0; i < run && k < 100; i++)
                out[k++] = *p;
            p += run;
            continue;
        }
        for (char *q = tmp; *q && k < 100; q++)
            out[k++] = *q;
        p += run;
    }
    out[k] = 0;
    if (!n)
        return k + 1;
    if (n < k + 1)
        return 0;
    k_strcpy(buf, out);
    return k + 1;
}

int WINAPI GetTimeFormatA(LCID l, DWORD flags, const SYSTEMTIME *st, LPCSTR fmt, LPSTR buf, int n)
{
    SYSTEMTIME now;
    if (!st) {
        GetLocalTime(&now);
        st = &now;
    }
    if (!fmt)
        fmt = (flags & TIME_NOSECONDS) ? "h:mm tt" : "h:mm:ss tt";
    char out[64];
    int k = 0;
    for (const char *p = fmt; *p && k < 50;) {
        int run = 1;
        while (p[run] == p[0])
            run++;
        char tmp[16];
        tmp[0] = 0;
        int h12 = st->wHour % 12 ? st->wHour % 12 : 12;
        if (*p == 'h') rtl_snprintf(tmp, sizeof tmp, run == 1 ? "%d" : "%02d", h12);
        else if (*p == 'H') rtl_snprintf(tmp, sizeof tmp, run == 1 ? "%d" : "%02d", st->wHour);
        else if (*p == 'm') rtl_snprintf(tmp, sizeof tmp, run == 1 ? "%d" : "%02d", st->wMinute);
        else if (*p == 's') rtl_snprintf(tmp, sizeof tmp, run == 1 ? "%d" : "%02d", st->wSecond);
        else if (*p == 't') rtl_snprintf(tmp, sizeof tmp, run == 1 ? "%c" : "%s", st->wHour < 12 ? 'A' : 'P'),
                            (run > 1 ? rtl_snprintf(tmp, sizeof tmp, "%s", st->wHour < 12 ? "AM" : "PM") : 0);
        else {
            for (int i = 0; i < run && k < 50; i++)
                out[k++] = *p;
            p += run;
            continue;
        }
        for (char *q = tmp; *q && k < 50; q++)
            out[k++] = *q;
        p += run;
    }
    out[k] = 0;
    if (!n)
        return k + 1;
    if (n < k + 1)
        return 0;
    k_strcpy(buf, out);
    return k + 1;
}

int WINAPI GetNumberFormatA(LCID l, DWORD f, LPCSTR v, const NUMBERFMTA *fmt, LPSTR buf, int n)
{
    int len = k_strlen(v);
    if (!n)
        return len + 1;
    if (n < len + 1)
        return 0;
    k_strcpy(buf, v);
    return len + 1;
}

int WINAPI GetCurrencyFormatA(LCID l, DWORD f, LPCSTR v, const CURRENCYFMTA *fmt, LPSTR buf, int n)
{
    char tmp[64];
    rtl_snprintf(tmp, sizeof tmp, "$%s", v);
    int len = k_strlen(tmp);
    if (!n)
        return len + 1;
    if (n < len + 1)
        return 0;
    k_strcpy(buf, tmp);
    return len + 1;
}
