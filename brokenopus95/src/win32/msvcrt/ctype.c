/* Character classification: the _ctype/_pctype tables (their bit values are
 * compiled into programs through the is* macros), the wide classification
 * table, case mapping, and the single-byte code page subset of the _mbs*
 * multibyte functions. */
#include "crt.h"

#define C_ _CONTROL
#define S_ (_SPACE | _CONTROL)
#define B_ (_SPACE | _BLANK)
#define P_ _PUNCT
#define D_ (_DIGIT | _HEX)
#define UX (_UPPER | _HEX | 0x100)
#define U_ (_UPPER | 0x100)
#define LX (_LOWER | _HEX | 0x100)
#define L_ (_LOWER | 0x100)

/* index 0 is EOF; entry c+1 describes character c */
unsigned short _ctype[257] = {
    0,
    C_, C_, C_, C_, C_, C_, C_, C_, C_, S_, S_, S_, S_, S_, C_, C_,
    C_, C_, C_, C_, C_, C_, C_, C_, C_, C_, C_, C_, C_, C_, C_, C_,
    B_, P_, P_, P_, P_, P_, P_, P_, P_, P_, P_, P_, P_, P_, P_, P_,
    D_, D_, D_, D_, D_, D_, D_, D_, D_, D_, P_, P_, P_, P_, P_, P_,
    P_, UX, UX, UX, UX, UX, UX, U_, U_, U_, U_, U_, U_, U_, U_, U_,
    U_, U_, U_, U_, U_, U_, U_, U_, U_, U_, U_, P_, P_, P_, P_, P_,
    P_, LX, LX, LX, LX, LX, LX, L_, L_, L_, L_, L_, L_, L_, L_, L_,
    L_, L_, L_, L_, L_, L_, L_, L_, L_, L_, L_, P_, P_, P_, P_, C_,
    /* 0x80-0xFF: nothing in the C locale */
};

unsigned short *_pctype = _ctype + 1;

/* wide table for U+0000..U+00FF (Latin-1) */
static unsigned short wctype_tab[257];
unsigned short *_pwctype = wctype_tab + 1;
unsigned short *_wctype = wctype_tab;

int __mb_cur_max = 1;
unsigned int crt_codepage;
unsigned char _mbctype[257];
unsigned char _mbcasemap[257];

static void init_wctype(void)
{
    if (wctype_tab[1 + 'A'])
        return;
    for (int c = 0; c < 128; c++)
        wctype_tab[c + 1] = _ctype[c + 1];
    for (int c = 0x80; c < 0x100; c++) {
        unsigned short v;
        if (c < 0xA0)
            v = _CONTROL;
        else if (c == 0xA0)
            v = _SPACE | _BLANK;
        else if (c == 0xAA || c == 0xB5 || c == 0xBA)
            v = _LOWER | 0x100;
        else if (c < 0xC0 || c == 0xD7 || c == 0xF7)
            v = _PUNCT;
        else if (c < 0xDF)
            v = _UPPER | 0x100;
        else
            v = _LOWER | 0x100;
        wctype_tab[c + 1] = v;
    }
}

unsigned short *__pctype_func(void) { return _pctype; }
unsigned short *__pwctype_func(void) { init_wctype(); return _pwctype; }
unsigned short *__p__pctype(void) { return _pctype; }
unsigned short **__p__pctype_ptr(void) { return &_pctype; }
unsigned short *__p__pwctype(void) { init_wctype(); return _pwctype; }
unsigned char *__p__mbctype(void) { return _mbctype; }
unsigned char *__p__mbcasemap(void) { return _mbcasemap; }

static inline int cls(int c, int mask)
{
    if (c < -1 || c > 255)
        return 0;
    return _ctype[c + 1] & mask;
}

int _isctype(int c, int mask) { return cls(c, mask); }
int isalpha(int c) { return cls(c, _ALPHA); }
int isupper(int c) { return cls(c, _UPPER); }
int islower(int c) { return cls(c, _LOWER); }
int isdigit(int c) { return cls(c, _DIGIT); }
int isxdigit(int c) { return cls(c, _HEX); }
int isspace(int c) { return cls(c, _SPACE); }
int ispunct(int c) { return cls(c, _PUNCT); }
int isalnum(int c) { return cls(c, _ALPHA | _DIGIT); }
int isprint(int c) { return cls(c, _BLANK | _PUNCT | _ALPHA | _DIGIT); }
int isgraph(int c) { return cls(c, _PUNCT | _ALPHA | _DIGIT); }
int iscntrl(int c) { return cls(c, _CONTROL); }
int isblank(int c) { return c == ' ' || c == '\t' ? _BLANK : 0; }
int __isascii(int c) { return (unsigned)c < 0x80; }
int __toascii(int c) { return c & 0x7F; }
int __iscsymf(int c) { return isalpha(c) || c == '_'; }
int __iscsym(int c) { return isalnum(c) || c == '_'; }
int isleadbyte(int c) { return 0; }

int toupper(int c) { return (c >= 'a' && c <= 'z') ? c - 32 : c; }
int tolower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
int _toupper(int c) { return c - 'a' + 'A'; }
int _tolower(int c) { return c - 'A' + 'a'; }

/* ------------------------------------------------------------------ wide */
int iswctype(wint_t c, wctype_t mask)
{
    if (c == WEOF)
        return 0;
    if (c < 256) {
        init_wctype();
        return wctype_tab[c + 1] & mask;
    }
    WORD t = 0;
    wchar_t ch = c;
    if (!GetStringTypeW(1 /* CT_CTYPE1 */, &ch, 1, &t))
        return 0;
    return t & mask;
}

int is_wctype(wint_t c, wctype_t mask) { return iswctype(c, mask); }
int iswalpha(wint_t c) { return iswctype(c, _ALPHA); }
int iswupper(wint_t c) { return iswctype(c, _UPPER); }
int iswlower(wint_t c) { return iswctype(c, _LOWER); }
int iswdigit(wint_t c) { return iswctype(c, _DIGIT); }
int iswxdigit(wint_t c) { return iswctype(c, _HEX); }
int iswspace(wint_t c) { return iswctype(c, _SPACE); }
int iswpunct(wint_t c) { return iswctype(c, _PUNCT); }
int iswalnum(wint_t c) { return iswctype(c, _ALPHA | _DIGIT); }
int iswprint(wint_t c) { return iswctype(c, _BLANK | _PUNCT | _ALPHA | _DIGIT); }
int iswgraph(wint_t c) { return iswctype(c, _PUNCT | _ALPHA | _DIGIT); }
int iswcntrl(wint_t c) { return iswctype(c, _CONTROL); }
int iswascii(wint_t c) { return c < 0x80; }
int __iswcsymf(wint_t c) { return iswalpha(c) || c == '_'; }
int __iswcsym(wint_t c) { return iswalnum(c) || c == '_'; }

wint_t towupper(wint_t c)
{
    if (c >= 'a' && c <= 'z')
        return c - 32;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7)
        return c - 32;
    if (c == 0xFF)
        return 0x178;
    return c;
}

wint_t towlower(wint_t c)
{
    if (c >= 'A' && c <= 'Z')
        return c + 32;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7)
        return c + 32;
    if (c == 0x178)
        return 0xFF;
    return c;
}

wctype_t wctype(const char *name)
{
    static const struct { const char *n; wctype_t m; } t[] = {
        { "alnum", _ALPHA | _DIGIT }, { "alpha", _ALPHA }, { "cntrl", _CONTROL }, { "digit", _DIGIT },
        { "graph", _PUNCT | _ALPHA | _DIGIT }, { "lower", _LOWER }, { "print", _BLANK | _PUNCT | _ALPHA | _DIGIT },
        { "punct", _PUNCT }, { "space", _SPACE }, { "upper", _UPPER }, { "xdigit", _HEX }, { "blank", _BLANK },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(name, t[i].n))
            return t[i].m;
    return 0;
}

/* ------------------------------------------------------------------ multibyte (single byte code page) */
int mblen(const char *s, size_t n)
{
    if (!s || !n)
        return 0;
    return *s ? 1 : 0;
}

int mbtowc(wchar_t *w, const char *s, size_t n)
{
    if (!s)
        return 0;
    if (!n)
        return -1;
    if (w)
        *w = (unsigned char)*s;
    return *s ? 1 : 0;
}

int wctomb(char *s, wchar_t w)
{
    if (!s)
        return 0;
    if (w > 255) {
        errno = EILSEQ;
        return -1;
    }
    *s = (char)w;
    return 1;
}

size_t mbstowcs(wchar_t *w, const char *s, size_t n)
{
    size_t i = 0;
    if (!w)
        return strlen(s);
    for (; i < n; i++) {
        w[i] = (unsigned char)s[i];
        if (!s[i])
            break;
    }
    return i;
}

size_t wcstombs(char *s, const wchar_t *w, size_t n)
{
    size_t i = 0;
    if (!s) {
        for (; w[i]; i++)
            if (w[i] > 255) {
                errno = EILSEQ;
                return (size_t)-1;
            }
        return i;
    }
    for (; i < n; i++) {
        if (w[i] > 255) {
            errno = EILSEQ;
            return (size_t)-1;
        }
        s[i] = (char)w[i];
        if (!w[i])
            break;
    }
    return i;
}

wint_t btowc(int c) { return (c == EOF || c < 0 || c > 255) ? WEOF : (wint_t)c; }
int wctob(wint_t c) { return c < 256 ? (int)c : EOF; }
size_t mbrlen(const char *s, size_t n, void *st) { return s && n ? (*s ? 1 : 0) : 0; }
size_t mbrtowc(wchar_t *w, const char *s, size_t n, void *st)
{
    if (!s)
        return 0;
    if (!n)
        return (size_t)-2;
    if (w)
        *w = (unsigned char)*s;
    return *s ? 1 : 0;
}
size_t wcrtomb(char *s, wchar_t w, void *st)
{
    if (!s)
        return 1;
    if (w > 255) {
        errno = EILSEQ;
        return (size_t)-1;
    }
    *s = (char)w;
    return 1;
}

int _getmbcp(void) { return crt_codepage; }
int _setmbcp(int cp)
{
    crt_codepage = cp == -3 || cp == -4 || cp == -2 ? 0 : cp;
    return 0;
}

typedef unsigned char uchar;

int _ismbblead(unsigned int c) { return 0; }
int _ismbbtrail(unsigned int c) { return 0; }
int _ismbslead(const uchar *s, const uchar *p) { return 0; }
int _ismbstrail(const uchar *s, const uchar *p) { return 0; }
int _ismbbkana(unsigned int c) { return 0; }
int _ismbcalpha(unsigned int c) { return c < 256 && isalpha(c); }
int _ismbcdigit(unsigned int c) { return c < 256 && isdigit(c); }
int _ismbcspace(unsigned int c) { return c < 256 && isspace(c); }
int _ismbclower(unsigned int c) { return c < 256 && islower(c); }
int _ismbcupper(unsigned int c) { return c < 256 && isupper(c); }
int _ismbcprint(unsigned int c) { return c < 256 && isprint(c); }
int _ismbcpunct(unsigned int c) { return c < 256 && ispunct(c); }
int _ismbcalnum(unsigned int c) { return c < 256 && isalnum(c); }
int _ismbcgraph(unsigned int c) { return c < 256 && isgraph(c); }
int _ismbcsymbol(unsigned int c) { return 0; }
int _ismbclegal(unsigned int c) { return 0; }
int _ismbbalpha(unsigned int c) { return isalpha(c & 0xFF); }
int _ismbbalnum(unsigned int c) { return isalnum(c & 0xFF); }
int _ismbbprint(unsigned int c) { return isprint(c & 0xFF); }
int _ismbbpunct(unsigned int c) { return ispunct(c & 0xFF); }
int _ismbbgraph(unsigned int c) { return isgraph(c & 0xFF); }
unsigned int _mbctolower(unsigned int c) { return c < 256 ? (unsigned)tolower(c) : c; }
unsigned int _mbctoupper(unsigned int c) { return c < 256 ? (unsigned)toupper(c) : c; }
unsigned int _mbbtombc(unsigned int c) { return c; }
unsigned int _mbctombb(unsigned int c) { return c; }
int _mbbtype(uchar c, int type) { return 0; }
int _mbsbtype(const uchar *s, size_t n) { return 0; }
size_t _mbclen(const uchar *s) { return 1; }
void _mbccpy(uchar *d, const uchar *s) { *d = *s; }

uchar *_mbscpy(uchar *d, const uchar *s) { return (uchar *)strcpy((char *)d, (const char *)s); }
uchar *_mbscat(uchar *d, const uchar *s) { return (uchar *)strcat((char *)d, (const char *)s); }
size_t _mbslen(const uchar *s) { return strlen((const char *)s); }
size_t _mbstrlen(const char *s) { return strlen(s); }
int _mbscmp(const uchar *a, const uchar *b) { return strcmp((const char *)a, (const char *)b); }
int _mbsicmp(const uchar *a, const uchar *b) { return _stricmp((const char *)a, (const char *)b); }
int _mbscoll(const uchar *a, const uchar *b) { return strcmp((const char *)a, (const char *)b); }
int _mbsicoll(const uchar *a, const uchar *b) { return _stricmp((const char *)a, (const char *)b); }
int _mbsncmp(const uchar *a, const uchar *b, size_t n) { return strncmp((const char *)a, (const char *)b, n); }
int _mbsnbcmp(const uchar *a, const uchar *b, size_t n) { return strncmp((const char *)a, (const char *)b, n); }
int _mbsnicmp(const uchar *a, const uchar *b, size_t n) { return _strnicmp((const char *)a, (const char *)b, n); }
int _mbsnbicmp(const uchar *a, const uchar *b, size_t n) { return _strnicmp((const char *)a, (const char *)b, n); }
int _mbsncoll(const uchar *a, const uchar *b, size_t n) { return strncmp((const char *)a, (const char *)b, n); }
int _mbsnbcoll(const uchar *a, const uchar *b, size_t n) { return strncmp((const char *)a, (const char *)b, n); }
int _mbsnicoll(const uchar *a, const uchar *b, size_t n) { return _strnicmp((const char *)a, (const char *)b, n); }
int _mbsnbicoll(const uchar *a, const uchar *b, size_t n) { return _strnicmp((const char *)a, (const char *)b, n); }
uchar *_mbschr(const uchar *s, unsigned int c) { return (uchar *)strchr((const char *)s, c); }
uchar *_mbsrchr(const uchar *s, unsigned int c) { return (uchar *)strrchr((const char *)s, c); }
uchar *_mbsstr(const uchar *a, const uchar *b) { return (uchar *)strstr((const char *)a, (const char *)b); }
uchar *_mbsdup(const uchar *s) { return (uchar *)_strdup((const char *)s); }
uchar *_mbslwr(uchar *s) { return (uchar *)_strlwr((char *)s); }
uchar *_mbsupr(uchar *s) { return (uchar *)_strupr((char *)s); }
uchar *_mbsrev(uchar *s) { return (uchar *)_strrev((char *)s); }
uchar *_mbsinc(const uchar *s) { return (uchar *)s + 1; }
uchar *_mbsninc(const uchar *s, size_t n) { return s ? (uchar *)s + strnlen_i((const char *)s, n) : NULL; }
uchar *_mbsdec(const uchar *start, const uchar *p) { return p > start ? (uchar *)p - 1 : NULL; }
unsigned int _mbsnextc(const uchar *s) { return *s; }
size_t _mbsnbcnt(const uchar *s, size_t n) { return strnlen_i((const char *)s, n); }
size_t _mbsnccnt(const uchar *s, size_t n) { return strnlen_i((const char *)s, n); }
uchar *_mbsncpy(uchar *d, const uchar *s, size_t n) { return (uchar *)strncpy((char *)d, (const char *)s, n); }
uchar *_mbsnbcpy(uchar *d, const uchar *s, size_t n) { return (uchar *)strncpy((char *)d, (const char *)s, n); }
char *strncat(char *d, const char *s, size_t n);
uchar *_mbsncat(uchar *d, const uchar *s, size_t n) { return (uchar *)strncat((char *)d, (const char *)s, n); }
uchar *_mbsnbcat(uchar *d, const uchar *s, size_t n) { return (uchar *)strncat((char *)d, (const char *)s, n); }
size_t strspn(const char *, const char *);
size_t strcspn(const char *, const char *);
char *strpbrk(const char *, const char *);
char *strtok(char *, const char *);
size_t _mbsspn(const uchar *s, const uchar *set) { return strspn((const char *)s, (const char *)set); }
size_t _mbscspn(const uchar *s, const uchar *set) { return strcspn((const char *)s, (const char *)set); }
uchar *_mbsspnp(const uchar *s, const uchar *set)
{
    s += strspn((const char *)s, (const char *)set);
    return *s ? (uchar *)s : NULL;
}
uchar *_mbspbrk(const uchar *s, const uchar *set) { return (uchar *)strpbrk((const char *)s, (const char *)set); }
uchar *_mbstok(uchar *s, const uchar *d) { return (uchar *)strtok((char *)s, (const char *)d); }
uchar *_mbsset(uchar *s, unsigned int c) { return (uchar *)_strset((char *)s, c); }
uchar *_mbsnset(uchar *s, unsigned int c, size_t n) { return (uchar *)_strnset((char *)s, c, n); }
uchar *_mbsnbset(uchar *s, unsigned int c, size_t n) { return (uchar *)_strnset((char *)s, c, n); }
unsigned int _mbcjistojms(unsigned int c) { return 0; }
unsigned int _mbcjmstojis(unsigned int c) { return 0; }
unsigned int _mbctohira(unsigned int c) { return c; }
unsigned int _mbctokata(unsigned int c) { return c; }

size_t strnlen_i(const char *s, size_t n)
{
    size_t i = 0;
    while (i < n && s[i])
        i++;
    return i;
}
