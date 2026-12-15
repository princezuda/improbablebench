/* HTML for Infinity Web: bytes -> UTF-16 (UTF-8, Windows-1252 / Latin-1),
 * a forgiving tokenizer and a tree builder for real-world tag soup
 * (implied end tags for p, li, dt/dd, table parts and options, misnested
 * end tags closing back to their opener, stray end tags ignored), entity
 * decoding, and a small CSS subset (display, colours, alignment, weight,
 * style, decoration) from style attributes and <style> blocks with simple
 * selectors. */
#include "web.h"

/* ------------------------------------------------------------------ arena */
struct arena {
    struct arena *next;
    int used, size;
    char data[1];
};

void *arena_alloc(doc *d, int n)
{
    n = (n + 7) & ~7;
    struct arena *a = d->arena;
    if (!a || a->used + n > a->size) {
        int size = n > 60000 ? n : 60000;
        struct arena *na = xalloc(sizeof *na + size);
        na->size = size;
        na->next = a;
        d->arena = na;
        a = na;
    }
    void *p = a->data + a->used;
    a->used += n;
    memset(p, 0, n);
    return p;
}

char *arena_strdup(doc *d, const char *s)
{
    int n = slen(s);
    char *p = arena_alloc(d, n + 1);
    memcpy(p, s, n + 1);
    return p;
}

void html_free(doc *d)
{
    if (!d)
        return;
    struct arena *a = d->arena;
    while (a) {
        struct arena *n = a->next;
        xfree(a);
        a = n;
    }
    xfree(d);
}

/* ------------------------------------------------------------------ tags */
static const char *const tagnames[T_COUNT] = {
    [T_TEXT] = "#text", [T_DOC] = "#document", [T_UNKNOWN] = "#unknown",
    [T_A] = "a", [T_ABBR] = "abbr", [T_ADDRESS] = "address", [T_AREA] = "area", [T_ARTICLE] = "article",
    [T_ASIDE] = "aside", [T_B] = "b", [T_BASE] = "base", [T_BASEFONT] = "basefont", [T_BIG] = "big",
    [T_BLOCKQUOTE] = "blockquote", [T_BODY] = "body", [T_BR] = "br", [T_BUTTON] = "button", [T_CAPTION] = "caption",
    [T_CENTER] = "center", [T_CITE] = "cite", [T_CODE] = "code", [T_COL] = "col", [T_COLGROUP] = "colgroup",
    [T_DD] = "dd", [T_DEL] = "del", [T_DETAILS] = "details", [T_DFN] = "dfn", [T_DIR] = "dir", [T_DIV] = "div",
    [T_DL] = "dl", [T_DT] = "dt", [T_EM] = "em", [T_EMBED] = "embed", [T_FIELDSET] = "fieldset",
    [T_FIGCAPTION] = "figcaption", [T_FIGURE] = "figure", [T_FONT] = "font", [T_FOOTER] = "footer",
    [T_FORM] = "form", [T_FRAME] = "frame", [T_FRAMESET] = "frameset", [T_H1] = "h1", [T_H2] = "h2", [T_H3] = "h3",
    [T_H4] = "h4", [T_H5] = "h5", [T_H6] = "h6", [T_HEAD] = "head", [T_HEADER] = "header", [T_HR] = "hr",
    [T_HTML] = "html", [T_I] = "i", [T_IFRAME] = "iframe", [T_IMG] = "img", [T_INPUT] = "input", [T_INS] = "ins",
    [T_KBD] = "kbd", [T_LABEL] = "label", [T_LEGEND] = "legend", [T_LI] = "li", [T_LINK] = "link",
    [T_MAIN] = "main", [T_MAP] = "map", [T_MARK] = "mark", [T_MENU] = "menu", [T_META] = "meta", [T_NAV] = "nav",
    [T_NOBR] = "nobr", [T_NOFRAMES] = "noframes", [T_NOSCRIPT] = "noscript", [T_OBJECT] = "object", [T_OL] = "ol",
    [T_OPTGROUP] = "optgroup", [T_OPTION] = "option", [T_P] = "p", [T_PARAM] = "param", [T_PICTURE] = "picture",
    [T_PRE] = "pre", [T_Q] = "q", [T_S] = "s", [T_SAMP] = "samp", [T_SCRIPT] = "script", [T_SECTION] = "section",
    [T_SELECT] = "select", [T_SMALL] = "small", [T_SOURCE] = "source", [T_SPAN] = "span", [T_STRIKE] = "strike",
    [T_STRONG] = "strong", [T_STYLE] = "style", [T_SUB] = "sub", [T_SUMMARY] = "summary", [T_SUP] = "sup",
    [T_SVG] = "svg", [T_TABLE] = "table", [T_TBODY] = "tbody", [T_TD] = "td", [T_TEMPLATE] = "template",
    [T_TEXTAREA] = "textarea", [T_TFOOT] = "tfoot", [T_TH] = "th", [T_THEAD] = "thead", [T_TIME] = "time",
    [T_TITLE] = "title", [T_TR] = "tr", [T_TRACK] = "track", [T_TT] = "tt", [T_U] = "u", [T_UL] = "ul",
    [T_VAR] = "var", [T_VIDEO] = "video", [T_AUDIO] = "audio", [T_WBR] = "wbr", [T_XMP] = "xmp",
    [T_LISTING] = "listing", [T_PLAINTEXT] = "plaintext", [T_CANVAS] = "canvas", [T_NOEMBED] = "noembed",
    [T_MARQUEE] = "marquee", [T_BLINK] = "blink", [T_ISINDEX] = "isindex",
};

int tag_of(const char *name)
{
    for (int i = T_A; i < T_COUNT; i++)
        if (tagnames[i] && sieq(name, tagnames[i]))
            return i;
    return T_UNKNOWN;
}

const char *tag_name(int tag) { return tag > 0 && tag < T_COUNT && tagnames[tag] ? tagnames[tag] : "?"; }

static int is_void(int t)
{
    switch (t) {
    case T_AREA: case T_BASE: case T_BASEFONT: case T_BR: case T_COL: case T_EMBED: case T_FRAME: case T_HR:
    case T_IMG: case T_INPUT: case T_LINK: case T_META: case T_PARAM: case T_SOURCE: case T_TRACK: case T_WBR:
    case T_ISINDEX:
        return 1;
    }
    return 0;
}

/* elements that end an open <p> */
static int closes_p(int t)
{
    switch (t) {
    case T_ADDRESS: case T_ARTICLE: case T_ASIDE: case T_BLOCKQUOTE: case T_CENTER: case T_DETAILS: case T_DIR:
    case T_DIV: case T_DL: case T_FIELDSET: case T_FIGCAPTION: case T_FIGURE: case T_FOOTER: case T_FORM:
    case T_H1: case T_H2: case T_H3: case T_H4: case T_H5: case T_H6: case T_HEADER: case T_HR: case T_MAIN:
    case T_MENU: case T_NAV: case T_OL: case T_P: case T_PRE: case T_SECTION: case T_TABLE: case T_UL:
    case T_LISTING: case T_XMP: case T_PLAINTEXT: case T_DD: case T_DT: case T_LI:
        return 1;
    }
    return 0;
}

static int is_heading(int t) { return t >= T_H1 && t <= T_H6; }

/* ------------------------------------------------------------------ character sets */
static const u16 cp1252_hi[32] = {
    0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0xFFFD,
    0x017D, 0xFFFD, 0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A,
    0x0153, 0xFFFD, 0x017E, 0x0178,
};

u8 uni_to_1252(u32 c)
{
    if (c < 0x80 || (c >= 0xA0 && c <= 0xFF))
        return (u8)c;
    for (int i = 0; i < 32; i++)
        if (cp1252_hi[i] == c && c != 0xFFFD)
            return (u8)(0x80 + i);
    return 0;
}

/* code page 437, 0x80-0xFF, then the glyphs the ROM draws for 0x01-0x1F */
static const u16 cp437_hi[128] = {
    0xC7, 0xFC, 0xE9, 0xE2, 0xE4, 0xE0, 0xE5, 0xE7, 0xEA, 0xEB, 0xE8, 0xEF, 0xEE, 0xEC, 0xC4, 0xC5,
    0xC9, 0xE6, 0xC6, 0xF4, 0xF6, 0xF2, 0xFB, 0xF9, 0xFF, 0xD6, 0xDC, 0xA2, 0xA3, 0xA5, 0x20A7, 0x192,
    0xE1, 0xED, 0xF3, 0xFA, 0xF1, 0xD1, 0xAA, 0xBA, 0xBF, 0x2310, 0xAC, 0xBD, 0xBC, 0xA1, 0xAB, 0xBB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556, 0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C,
    0x255B, 0x2510, 0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F, 0x255A, 0x2554, 0x2569, 0x2566,
    0x2560, 0x2550, 0x256C, 0x2567, 0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B, 0x256A, 0x2518,
    0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580, 0x3B1, 0xDF, 0x393, 0x3C0, 0x3A3, 0x3C3, 0xB5, 0x3C4, 0x3A6,
    0x398, 0x3A9, 0x3B4, 0x221E, 0x3C6, 0x3B5, 0x2229, 0x2261, 0xB1, 0x2265, 0x2264, 0x2320, 0x2321, 0xF7, 0x2248,
    0xB0, 0x2219, 0xB7, 0x221A, 0x207F, 0xB2, 0x25A0, 0xA0,
};
static const u16 cp437_lo[32] = {
    0, 0x263A, 0x263B, 0x2665, 0x2666, 0x2663, 0x2660, 0x2022, 0x25D8, 0x25CB, 0x25D9, 0x2642, 0x2640, 0x266A,
    0x266B, 0x263C, 0x25BA, 0x25C4, 0x2195, 0x203C, 0xB6, 0xA7, 0x25AC, 0x21A8, 0x2191, 0x2193, 0x2192, 0x2190,
    0x221F, 0x2194, 0x25B2, 0x25BC,
};

u8 uni_to_437(u32 c)
{
    if (c == 0x3B2)
        return 0xE1;    /* beta looks like the sharp s the ROM has */
    if (c == 0x2211)
        return 0xE4;    /* n-ary sum -> capital sigma */
    if (c == 0x25B6)
        return 0x10;
    if (c == 0x25C0)
        return 0x11;
    for (int i = 0; i < 128; i++)
        if (cp437_hi[i] == c)
            return (u8)(0x80 + i);
    for (int i = 1; i < 32; i++)
        if (cp437_lo[i] == c)
            return (u8)i;
    return 0;
}

int utf16_to_ansi(const u16 *s, int n, char *out, int max)
{
    int o = 0;
    for (int i = 0; i < n && o < max - 1; i++) {
        u8 b = uni_to_1252(s[i]);
        out[o++] = b ? (char)b : '?';
    }
    out[o] = 0;
    return o;
}

/* is this valid UTF-8 with at least one multi-byte sequence? */
static int looks_utf8(const u8 *p, int n)
{
    int multi = 0;
    for (int i = 0; i < n;) {
        u8 c = p[i];
        if (c < 0x80) {
            i++;
            continue;
        }
        int k = c >= 0xF0 && c < 0xF5 ? 3 : c >= 0xE0 ? 2 : c >= 0xC2 && c < 0xE0 ? 1 : -1;
        if (k < 0 || c >= 0xF5)
            return 0;
        if (i + k >= n)
            return multi;       /* cut at the end of the sample */
        for (int j = 1; j <= k; j++)
            if ((p[i + j] & 0xC0) != 0x80)
                return 0;
        multi = 1;
        i += k + 1;
    }
    return multi;
}

static const char *sniff_meta_charset(const u8 *p, int n, char *out, int max)
{
    out[0] = 0;
    int lim = n < 4096 ? n : 4096;
    for (int i = 0; i + 8 < lim; i++) {
        if (sineq((const char *)p + i, "charset", 7)) {
            int j = i + 7;
            while (j < lim && (p[j] == ' ' || p[j] == '=' || p[j] == '"' || p[j] == '\''))
                j++;
            int k = 0;
            while (j < lim && k < max - 1 && (((p[j] | 32) >= 'a' && (p[j] | 32) <= 'z') ||
                                              (p[j] >= '0' && p[j] <= '9') || p[j] == '-' || p[j] == '_'))
                out[k++] = (char)p[j++];
            out[k] = 0;
            if (k)
                return out;
        }
    }
    return out;
}

/* decode into UTF-16; code points above the BMP become U+FFFD */
static u16 *decode(doc *d, const u8 *p, int n, const char *hint, int *outlen)
{
    char cs[32];
    scpy(cs, hint ? hint : "", sizeof cs);
    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) {
        scpy(cs, "utf-8", sizeof cs);
        p += 3;
        n -= 3;
    }
    if (!cs[0])
        sniff_meta_charset(p, n, cs, sizeof cs);
    int utf8;
    if (sineq(cs, "utf-8", 5) || sieq(cs, "utf8"))
        utf8 = 1;
    else if (cs[0] && (sistr(cs, "8859") || sistr(cs, "1252") || sistr(cs, "latin") || sistr(cs, "ascii")))
        utf8 = 0;
    else
        utf8 = looks_utf8(p, n);
    scpy(d->charset, utf8 ? "UTF-8" : "Windows-1252", sizeof d->charset);
    u16 *out = xalloc((size_t)(n + 1) * 2);
    int o = 0;
    for (int i = 0; i < n;) {
        u32 c = p[i];
        if (!utf8 || c < 0x80) {
            if (!utf8 && c >= 0x80 && c < 0xA0)
                c = cp1252_hi[c - 0x80];
            out[o++] = (u16)c;
            i++;
            continue;
        }
        int k = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (!k) {
            out[o++] = 0xFFFD;
            i++;
            continue;
        }
        u32 v = c & (0x3F >> k);
        int bad = 0;
        for (int j = 1; j <= k; j++) {
            if (i + j >= n || (p[i + j] & 0xC0) != 0x80) {
                bad = 1;
                break;
            }
            v = v << 6 | (p[i + j] & 0x3F);
        }
        if (bad) {
            out[o++] = 0xFFFD;
            i++;
            continue;
        }
        out[o++] = v > 0xFFFF ? 0xFFFD : (u16)v;
        i += k + 1;
    }
    out[o] = 0;
    *outlen = o;
    return out;
}

/* ------------------------------------------------------------------ entities */
static const struct { const char *name; u16 code; } entities[] = {
    { "quot", 34 }, { "amp", 38 }, { "lt", 60 }, { "gt", 62 }, { "apos", 39 },
    { "nbsp", 160 }, { "iexcl", 161 }, { "cent", 162 }, { "pound", 163 }, { "curren", 164 }, { "yen", 165 },
    { "brvbar", 166 }, { "sect", 167 }, { "uml", 168 }, { "copy", 169 }, { "ordf", 170 }, { "laquo", 171 },
    { "not", 172 }, { "shy", 173 }, { "reg", 174 }, { "macr", 175 }, { "deg", 176 }, { "plusmn", 177 },
    { "sup2", 178 }, { "sup3", 179 }, { "acute", 180 }, { "micro", 181 }, { "para", 182 }, { "middot", 183 },
    { "cedil", 184 }, { "sup1", 185 }, { "ordm", 186 }, { "raquo", 187 }, { "frac14", 188 }, { "frac12", 189 },
    { "frac34", 190 }, { "iquest", 191 }, { "Agrave", 192 }, { "Aacute", 193 }, { "Acirc", 194 }, { "Atilde", 195 },
    { "Auml", 196 }, { "Aring", 197 }, { "AElig", 198 }, { "Ccedil", 199 }, { "Egrave", 200 }, { "Eacute", 201 },
    { "Ecirc", 202 }, { "Euml", 203 }, { "Igrave", 204 }, { "Iacute", 205 }, { "Icirc", 206 }, { "Iuml", 207 },
    { "ETH", 208 }, { "Ntilde", 209 }, { "Ograve", 210 }, { "Oacute", 211 }, { "Ocirc", 212 }, { "Otilde", 213 },
    { "Ouml", 214 }, { "times", 215 }, { "Oslash", 216 }, { "Ugrave", 217 }, { "Uacute", 218 }, { "Ucirc", 219 },
    { "Uuml", 220 }, { "Yacute", 221 }, { "THORN", 222 }, { "szlig", 223 }, { "agrave", 224 }, { "aacute", 225 },
    { "acirc", 226 }, { "atilde", 227 }, { "auml", 228 }, { "aring", 229 }, { "aelig", 230 }, { "ccedil", 231 },
    { "egrave", 232 }, { "eacute", 233 }, { "ecirc", 234 }, { "euml", 235 }, { "igrave", 236 }, { "iacute", 237 },
    { "icirc", 238 }, { "iuml", 239 }, { "eth", 240 }, { "ntilde", 241 }, { "ograve", 242 }, { "oacute", 243 },
    { "ocirc", 244 }, { "otilde", 245 }, { "ouml", 246 }, { "divide", 247 }, { "oslash", 248 }, { "ugrave", 249 },
    { "uacute", 250 }, { "ucirc", 251 }, { "uuml", 252 }, { "yacute", 253 }, { "thorn", 254 }, { "yuml", 255 },
    { "OElig", 338 }, { "oelig", 339 }, { "Scaron", 352 }, { "scaron", 353 }, { "Yuml", 376 }, { "fnof", 402 },
    { "circ", 710 }, { "tilde", 732 }, { "Alpha", 913 }, { "Beta", 914 }, { "Gamma", 915 }, { "Delta", 916 },
    { "Epsilon", 917 }, { "Zeta", 918 }, { "Eta", 919 }, { "Theta", 920 }, { "Iota", 921 }, { "Kappa", 922 },
    { "Lambda", 923 }, { "Mu", 924 }, { "Nu", 925 }, { "Xi", 926 }, { "Omicron", 927 }, { "Pi", 928 }, { "Rho", 929 },
    { "Sigma", 931 }, { "Tau", 932 }, { "Upsilon", 933 }, { "Phi", 934 }, { "Chi", 935 }, { "Psi", 936 },
    { "Omega", 937 }, { "alpha", 945 }, { "beta", 946 }, { "gamma", 947 }, { "delta", 948 }, { "epsilon", 949 },
    { "zeta", 950 }, { "eta", 951 }, { "theta", 952 }, { "iota", 953 }, { "kappa", 954 }, { "lambda", 955 },
    { "mu", 956 }, { "nu", 957 }, { "xi", 958 }, { "omicron", 959 }, { "pi", 960 }, { "rho", 961 }, { "sigmaf", 962 },
    { "sigma", 963 }, { "tau", 964 }, { "upsilon", 965 }, { "phi", 966 }, { "chi", 967 }, { "psi", 968 },
    { "omega", 969 }, { "ensp", 8194 }, { "emsp", 8195 }, { "thinsp", 8201 }, { "zwnj", 8204 }, { "zwj", 8205 },
    { "lrm", 8206 }, { "rlm", 8207 }, { "ndash", 8211 }, { "mdash", 8212 }, { "lsquo", 8216 }, { "rsquo", 8217 },
    { "sbquo", 8218 }, { "ldquo", 8220 }, { "rdquo", 8221 }, { "bdquo", 8222 }, { "dagger", 8224 },
    { "Dagger", 8225 }, { "bull", 8226 }, { "hellip", 8230 }, { "permil", 8240 }, { "prime", 8242 },
    { "Prime", 8243 }, { "lsaquo", 8249 }, { "rsaquo", 8250 }, { "oline", 8254 }, { "frasl", 8260 },
    { "euro", 8364 }, { "trade", 8482 }, { "larr", 8592 }, { "uarr", 8593 }, { "rarr", 8594 }, { "darr", 8595 },
    { "harr", 8596 }, { "crarr", 8629 }, { "lArr", 8656 }, { "uArr", 8657 }, { "rArr", 8658 }, { "dArr", 8659 },
    { "hArr", 8660 }, { "forall", 8704 }, { "part", 8706 }, { "exist", 8707 }, { "empty", 8709 }, { "nabla", 8711 },
    { "isin", 8712 }, { "notin", 8713 }, { "ni", 8715 }, { "prod", 8719 }, { "sum", 8721 }, { "minus", 8722 },
    { "lowast", 8727 }, { "radic", 8730 }, { "prop", 8733 }, { "infin", 8734 }, { "ang", 8736 }, { "and", 8743 },
    { "or", 8744 }, { "cap", 8745 }, { "cup", 8746 }, { "int", 8747 }, { "there4", 8756 }, { "sim", 8764 },
    { "cong", 8773 }, { "asymp", 8776 }, { "ne", 8800 }, { "equiv", 8801 }, { "le", 8804 }, { "ge", 8805 },
    { "sub", 8834 }, { "sup", 8835 }, { "nsub", 8836 }, { "sube", 8838 }, { "supe", 8839 }, { "oplus", 8853 },
    { "otimes", 8855 }, { "perp", 8869 }, { "sdot", 8901 }, { "lceil", 8968 }, { "rceil", 8969 },
    { "lfloor", 8970 }, { "rfloor", 8971 }, { "lang", 9001 }, { "rang", 9002 }, { "loz", 9674 },
    { "spades", 9824 }, { "clubs", 9827 }, { "hearts", 9829 }, { "diams", 9830 }, { "check", 10003 },
    { "hyphen", 8208 }, { "dash", 8208 }, { "star", 9734 }, { "starf", 9733 }, { "rarrow", 8594 },
};

/* s points after '&'; returns the code point and the characters used, 0 if not an entity */
static int entity(const u16 *s, int n, u32 *out)
{
    if (n > 0 && s[0] == '#') {
        int i = 1, hex = 0;
        u32 v = 0;
        if (i < n && (s[i] == 'x' || s[i] == 'X')) {
            hex = 1;
            i++;
        }
        int start = i;
        for (; i < n && i < start + 8; i++) {
            u32 c = s[i];
            int d = c >= '0' && c <= '9' ? (int)c - '0' : hex && (c | 32) >= 'a' && (c | 32) <= 'f' ? (int)(c | 32) - 'a' + 10 : -1;
            if (d < 0)
                break;
            v = v * (hex ? 16 : 10) + d;
        }
        if (i == start)
            return 0;
        if (i < n && s[i] == ';')
            i++;
        if (v >= 0x80 && v < 0xA0)
            v = cp1252_hi[v - 0x80];     /* the Windows-1252 numbers pages really use */
        if (!v || v > 0x10FFFF)
            v = 0xFFFD;
        *out = v;
        return i;
    }
    char name[12];
    int k = 0;
    while (k < n && k < 10 && (((s[k] | 32) >= 'a' && (s[k] | 32) <= 'z') || (s[k] >= '0' && s[k] <= '9')))
        name[k] = (char)s[k], k++;
    name[k] = 0;
    if (!k)
        return 0;
    /* exact name with a semicolon, or one of the legacy names without */
    for (int len = k; len >= 2; len--) {
        name[len] = 0;
        int semi = len < n && s[len] == ';';
        for (unsigned e = 0; e < sizeof entities / sizeof entities[0]; e++) {
            const char *en = entities[e].name;
            int el = slen(en);
            if (el != len)
                continue;
            int eq = 1;
            for (int j = 0; j < el; j++)
                if (en[j] != name[j]) {
                    eq = 0;
                    break;
                }
            if (!eq)
                continue;
            if (!semi && !(entities[e].code < 256))
                continue;       /* only the Latin-1 names work without ';' */
            *out = entities[e].code;
            return len + semi;
        }
        if (semi)
            break;
    }
    return 0;
}

/* ------------------------------------------------------------------ CSS subset */
typedef struct rule {
    int tag;                /* 0 = any */
    char cls[48], id[48];
    cssprops props;
    int order;
} rule;

typedef struct parser {
    doc *d;
    const u16 *s;
    int n, i;
    node *stack[512];
    int depth;
    rule *rules;
    int nrules, caprules;
    int in_head;
    int plaintext;
} parser;

static const struct { const char *name; COLORREF c; } colors[] = {
    { "black", 0x000000 }, { "silver", 0xC0C0C0 }, { "gray", 0x808080 }, { "grey", 0x808080 }, { "white", 0xFFFFFF },
    { "maroon", 0x000080 }, { "red", 0x0000FF }, { "purple", 0x800080 }, { "fuchsia", 0xFF00FF },
    { "magenta", 0xFF00FF }, { "green", 0x008000 }, { "lime", 0x00FF00 }, { "olive", 0x008080 },
    { "yellow", 0x00FFFF }, { "navy", 0x800000 }, { "blue", 0xFF0000 }, { "teal", 0x808000 }, { "aqua", 0xFFFF00 },
    { "cyan", 0xFFFF00 }, { "orange", 0x00A5FF }, { "brown", 0x2A2AA5 }, { "pink", 0xCBC0FF }, { "gold", 0x00D7FF },
    { "darkblue", 0x8B0000 }, { "darkred", 0x00008B }, { "darkgreen", 0x006400 }, { "darkgray", 0xA9A9A9 },
    { "darkgrey", 0xA9A9A9 }, { "lightgray", 0xD3D3D3 }, { "lightgrey", 0xD3D3D3 }, { "lightblue", 0xE6D8AD },
    { "lightgreen", 0x90EE90 }, { "lightyellow", 0xE0FFFF }, { "beige", 0xDCF5F5 }, { "ivory", 0xF0FFFF },
    { "whitesmoke", 0xF5F5F5 }, { "gainsboro", 0xDCDCDC }, { "darkorange", 0x008CFF }, { "crimson", 0x3C14DC },
    { "indigo", 0x82004B }, { "violet", 0xEE82EE }, { "tan", 0x8CB4D2 }, { "khaki", 0x8CE6F0 },
    { "steelblue", 0xB48246 }, { "skyblue", 0xEBCE87 }, { "royalblue", 0xE16941 }, { "midnightblue", 0x701919 },
    { "dimgray", 0x696969 }, { "slategray", 0x908070 }, { "coral", 0x507FFF }, { "salmon", 0x7280FA },
    { "tomato", 0x4763FF }, { "firebrick", 0x2222B2 }, { "forestgreen", 0x228B22 }, { "seagreen", 0x578B2E },
    { "wheat", 0xB3DEF5 }, { "linen", 0xE6F0FA }, { "aliceblue", 0xFFF8F0 }, { "lavender", 0xFAE6E6 },
    { "transparent", 0xFFFFFFFF },
};

static int hexd(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c |= 32;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

COLORREF parse_color(const char *s, int *ok)
{
    *ok = 0;
    while (*s == ' ')
        s++;
    if (!*s)
        return 0;
    if (sineq(s, "rgb", 3)) {
        const char *p = s + 3;
        if (*p == 'a' || *p == 'A')
            p++;
        if (*p != '(')
            return 0;
        int v[3] = { 0, 0, 0 };
        for (int k = 0; k < 3; k++) {
            while (*p && !(*p >= '0' && *p <= '9'))
                p++;
            while (*p >= '0' && *p <= '9')
                v[k] = v[k] * 10 + (*p++ - '0');
            if (*p == '%')
                v[k] = v[k] * 255 / 100;
            if (v[k] > 255)
                v[k] = 255;
        }
        *ok = 1;
        return RGB(v[0], v[1], v[2]);
    }
    const char *h = *s == '#' ? s + 1 : s;
    int n = 0;
    while (hexd((u8)h[n]) >= 0)
        n++;
    if ((n == 6 || n == 3) && (*s == '#' || n == 6) && (h[n] == 0 || h[n] == ' ' || h[n] == ';' || h[n] == '!')) {
        int r, g, b;
        if (n == 6) {
            r = hexd(h[0]) * 16 + hexd(h[1]);
            g = hexd(h[2]) * 16 + hexd(h[3]);
            b = hexd(h[4]) * 16 + hexd(h[5]);
        } else {
            r = hexd(h[0]) * 17;
            g = hexd(h[1]) * 17;
            b = hexd(h[2]) * 17;
        }
        *ok = 1;
        return RGB(r, g, b);
    }
    char name[32];
    int k = 0;
    while (k < 31 && s[k] && s[k] != ' ' && s[k] != ';' && s[k] != '!')
        name[k] = s[k], k++;
    name[k] = 0;
    for (unsigned i = 0; i < sizeof colors / sizeof colors[0]; i++)
        if (sieq(name, colors[i].name)) {
            if (colors[i].c == 0xFFFFFFFF)
                return 0;
            *ok = 1;
            return colors[i].c;
        }
    return 0;
}

/* declarations "a: b; c: d" into props */
static void parse_decls(const char *s, int n, cssprops *pr)
{
    int i = 0;
    while (i < n) {
        while (i < n && (s[i] == ' ' || s[i] == ';' || s[i] == '\n' || s[i] == '\r' || s[i] == '\t'))
            i++;
        char key[32], val[128];
        int k = 0;
        while (i < n && s[i] != ':' && s[i] != ';' && k < 31)
            key[k++] = (char)(s[i] >= 'A' && s[i] <= 'Z' ? s[i] + 32 : s[i]), i++;
        while (k && key[k - 1] == ' ')
            k--;
        key[k] = 0;
        while (i < n && s[i] != ':' && s[i] != ';')
            i++;
        if (i >= n || s[i] != ':') {
            i++;
            continue;
        }
        i++;
        while (i < n && s[i] == ' ')
            i++;
        int v = 0;
        while (i < n && s[i] != ';' && v < 127)
            val[v++] = s[i++];
        while (i < n && s[i] != ';')
            i++;
        while (v && (val[v - 1] == ' ' || val[v - 1] == '\n' || val[v - 1] == '\r'))
            v--;
        val[v] = 0;
        int ok;
        if (!slen(key))
            continue;
        if (sieq(key, "display")) {
            if (sineq(val, "none", 4))
                pr->display_none = 1;
            else if (sineq(val, "block", 5) || sineq(val, "flex", 4) || sineq(val, "grid", 4) ||
                     sineq(val, "list-item", 9) || sineq(val, "table", 5)) {
                pr->display_none = 0;
                pr->display_block = 1;
            } else if (sineq(val, "inline", 6)) {
                pr->display_none = 0;
                pr->display_inline = 1;
            }
        } else if (sieq(key, "visibility") && sineq(val, "hidden", 6))
            pr->display_none = 1;
        else if (sieq(key, "color")) {
            COLORREF c = parse_color(val, &ok);
            if (ok) {
                pr->color = c;
                pr->has_color = 1;
            }
        } else if (sieq(key, "background-color") || sieq(key, "background")) {
            /* the first colour-looking word */
            const char *p = val;
            while (*p) {
                COLORREF c = parse_color(p, &ok);
                if (ok) {
                    pr->bg = c;
                    pr->has_bg = 1;
                    break;
                }
                if (sineq(p, "url(", 4)) {
                    while (*p && *p != ')')
                        p++;
                }
                while (*p && *p != ' ')
                    p++;
                while (*p == ' ')
                    p++;
            }
        } else if (sieq(key, "text-align")) {
            pr->align = sineq(val, "center", 6) ? 2 : sineq(val, "right", 5) ? 3 : sineq(val, "left", 4) ? 1 : 0;
        } else if (sieq(key, "font-weight")) {
            if (sineq(val, "bold", 4) || (val[0] >= '6' && val[0] <= '9' && val[1] == '0'))
                pr->bold = 1;
            else if (sineq(val, "normal", 6))
                pr->bold = 2;
        } else if (sieq(key, "font-style")) {
            pr->italic = sineq(val, "italic", 6) || sineq(val, "oblique", 7) ? 1 : 2;
        } else if (sieq(key, "text-decoration") || sieq(key, "text-decoration-line")) {
            if (sistr(val, "underline"))
                pr->underline = 1;
            else if (sineq(val, "none", 4))
                pr->nounder = 1;
        } else if (sieq(key, "white-space")) {
            if (sineq(val, "pre", 3))
                pr->whitespace_pre = 1;
        } else if (sieq(key, "font-size")) {
            int num = 0;
            const char *p = val;
            while (*p >= '0' && *p <= '9')
                num = num * 10 + (*p++ - '0');
            if (*p == '.')
                while (*++p >= '0' && *p <= '9')
                    ;
            if (num) {
                int px = sineq(p, "px", 2) ? num : sineq(p, "pt", 2) ? num * 4 / 3 : sineq(p, "em", 2) ? num * 13
                       : *p == '%' ? num * 13 / 100 : 0;
                if (px) {
                    pr->fontsize = px;
                    pr->has_fontsize = 1;
                }
            } else if (sineq(val, "small", 5) || sineq(val, "x-small", 7)) {
                pr->fontsize = 11;
                pr->has_fontsize = 1;
            } else if (sineq(val, "large", 5) || sineq(val, "x-large", 7)) {
                pr->fontsize = sineq(val, "x-", 2) ? 24 : 18;
                pr->has_fontsize = 1;
            }
        }
    }
}

static void merge_props(cssprops *d, const cssprops *s)
{
    if (s->has_color) {
        d->has_color = 1;
        d->color = s->color;
    }
    if (s->has_bg) {
        d->has_bg = 1;
        d->bg = s->bg;
    }
    if (s->display_none)
        d->display_none = 1;
    if (s->display_block) {
        d->display_block = 1;
        d->display_none = 0;
    }
    if (s->display_inline) {
        d->display_inline = 1;
        d->display_none = 0;
    }
    if (s->bold)
        d->bold = s->bold;
    if (s->italic)
        d->italic = s->italic;
    if (s->underline)
        d->underline = 1;
    if (s->nounder)
        d->nounder = 1;
    if (s->align)
        d->align = s->align;
    if (s->whitespace_pre)
        d->whitespace_pre = 1;
    if (s->has_fontsize) {
        d->has_fontsize = 1;
        d->fontsize = s->fontsize;
    }
}

/* one <style> block: "sel, sel { decls }" with simple selectors only */
static void parse_stylesheet(parser *p, const char *css, int n)
{
    int i = 0;
    while (i < n) {
        /* comments */
        if (i + 1 < n && css[i] == '/' && css[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(css[i] == '*' && css[i + 1] == '/'))
                i++;
            i += 2;
            continue;
        }
        if (css[i] == '@') {
            /* skip at-rules: to ';' or a whole balanced block */
            while (i < n && css[i] != ';' && css[i] != '{')
                i++;
            if (i < n && css[i] == '{') {
                int depth = 0;
                for (; i < n; i++) {
                    if (css[i] == '{')
                        depth++;
                    else if (css[i] == '}' && --depth == 0) {
                        i++;
                        break;
                    }
                }
            } else
                i++;
            continue;
        }
        int ss = i;
        while (i < n && css[i] != '{')
            i++;
        if (i >= n)
            break;
        int se = i++;
        int ds = i;
        while (i < n && css[i] != '}')
            i++;
        int de = i++;
        cssprops pr;
        memset(&pr, 0, sizeof pr);
        parse_decls(css + ds, de - ds, &pr);
        /* each selector of the list */
        int a = ss;
        while (a < se) {
            int b = a;
            while (b < se && css[b] != ',')
                b++;
            char sel[128];
            int k = 0;
            for (int c = a; c < b && k < 127; c++)
                if (!(k == 0 && (css[c] == ' ' || css[c] == '\n' || css[c] == '\r' || css[c] == '\t')))
                    sel[k++] = css[c];
            while (k && (sel[k - 1] == ' ' || sel[k - 1] == '\n' || sel[k - 1] == '\r' || sel[k - 1] == '\t'))
                k--;
            sel[k] = 0;
            a = b + 1;
            /* simple: [tag][.class][#id] without combinators or pseudo-classes */
            int simple = k > 0;
            for (int c = 0; c < k; c++)
                if (sel[c] == ' ' || sel[c] == '>' || sel[c] == '+' || sel[c] == '~' || sel[c] == ':' ||
                    sel[c] == '[' || sel[c] == '*')
                    simple = 0;
            if (!simple)
                continue;
            rule r;
            memset(&r, 0, sizeof r);
            char tag[32];
            int c = 0, t = 0;
            while (c < k && sel[c] != '.' && sel[c] != '#' && t < 31)
                tag[t++] = sel[c++];
            tag[t] = 0;
            if (t) {
                r.tag = tag_of(tag);
                if (r.tag == T_UNKNOWN)
                    continue;
            }
            while (c < k) {
                char kind = sel[c++];
                char *dst = kind == '.' ? r.cls : r.id;
                int m = 0;
                while (c < k && sel[c] != '.' && sel[c] != '#' && m < 47)
                    dst[m++] = sel[c++];
                dst[m] = 0;
            }
            r.props = pr;
            if (p->nrules == p->caprules) {
                int nc = p->caprules ? p->caprules * 2 : 64;
                rule *nr = xalloc(nc * sizeof *nr);
                if (p->rules)
                    memcpy(nr, p->rules, p->nrules * sizeof *nr);
                xfree(p->rules);
                p->rules = nr;
                p->caprules = nc;
            }
            p->rules[p->nrules++] = r;
        }
    }
}

static int has_class(const char *list, const char *cls)
{
    int cl = slen(cls);
    const char *p = list;
    while (*p) {
        while (*p == ' ')
            p++;
        const char *e = p;
        while (*e && *e != ' ')
            e++;
        if (e - p == cl && sineq(p, cls, cl))
            return 1;
        p = e;
    }
    return 0;
}

static void apply_css(parser *p, node *n)
{
    for (node *c = n->first; c; c = c->next) {
        if (c->tag == T_TEXT)
            continue;
        const char *cls = node_attr(c, "class"), *id = node_attr(c, "id");
        for (int i = 0; i < p->nrules; i++) {
            rule *r = &p->rules[i];
            if (r->tag && r->tag != c->tag)
                continue;
            if (r->cls[0] && (!cls || !has_class(cls, r->cls)))
                continue;
            if (r->id[0] && (!id || !sieq(id, r->id)))
                continue;
            if (!r->tag && !r->cls[0] && !r->id[0])
                continue;
            merge_props(&c->css, &r->props);
        }
        const char *st = node_attr(c, "style");
        if (st) {
            cssprops pr;
            memset(&pr, 0, sizeof pr);
            parse_decls(st, slen(st), &pr);
            merge_props(&c->css, &pr);
        }
        if (node_attr(c, "hidden"))
            c->css.display_none = 1;
        const char *ah = node_attr(c, "aria-hidden");
        (void)ah;
        apply_css(p, c);
    }
}

/* ------------------------------------------------------------------ the tree */
const char *node_attr(const node *n, const char *name)
{
    for (int i = 0; i < n->nattrs; i++)
        if (sieq(n->attrs[i].name, name))
            return n->attrs[i].value;
    return NULL;
}

static node *new_node(parser *p, int tag)
{
    node *n = arena_alloc(p->d, sizeof *n);
    n->tag = tag;
    n->minw = n->maxw = -1;
    n->img = -1;
    return n;
}

static void append(node *parent, node *n)
{
    n->parent = parent;
    if (parent->last)
        parent->last->next = n;
    else
        parent->first = n;
    parent->last = n;
}

static node *cur(parser *p) { return p->stack[p->depth - 1]; }

static void pop_to(parser *p, int idx)     /* pops stack[idx] and above */
{
    if (idx >= 1)
        p->depth = idx;
}

static int find_open(parser *p, int tag, const int *stops)
{
    for (int i = p->depth - 1; i >= 1; i--) {
        int t = p->stack[i]->tag;
        if (t == tag)
            return i;
        for (const int *s = stops; s && *s; s++)
            if (t == *s)
                return -1;
    }
    return -1;
}

static const int p_stops[] = { T_TABLE, T_TD, T_TH, T_CAPTION, T_BUTTON, T_OBJECT, T_MARQUEE, 0 };
static const int li_stops[] = { T_UL, T_OL, T_MENU, T_DIR, T_TABLE, T_TD, T_TH, 0 };
static const int dd_stops[] = { T_DL, T_TABLE, T_TD, T_TH, 0 };
static const int tr_stops[] = { T_TABLE, 0 };
static const int td_stops[] = { T_TR, T_TABLE, 0 };
static const int any_stops[] = { T_TABLE, T_TD, T_TH, 0 };

static void close_p(parser *p)
{
    int i = find_open(p, T_P, p_stops);
    if (i > 0)
        pop_to(p, i);
}

static void text_node(parser *p, const u16 *s, int n)
{
    if (!n)
        return;
    node *c = cur(p);
    int allws = 1;
    for (int i = 0; i < n; i++)
        if (s[i] != ' ' && s[i] != '\n' && s[i] != '\r' && s[i] != '\t' && s[i] != '\f')
            allws = 0;
    if (allws && (c->tag == T_TABLE || c->tag == T_TR || c->tag == T_TBODY || c->tag == T_THEAD ||
                  c->tag == T_TFOOT || c->tag == T_UL || c->tag == T_OL || c->tag == T_DL || c->tag == T_SELECT ||
                  c->tag == T_DOC || c->tag == T_FRAMESET))
        return;
    if (c->tag == T_TITLE) {
        int l = slen(p->d->title);
        char tmp[256];
        utf16_to_ansi(s, n, tmp, sizeof tmp);
        scpy(p->d->title + l, tmp, sizeof p->d->title - l);
        return;
    }
    node *last = c->last;
    if (last && last->tag == T_TEXT) {
        /* coalesce */
        u16 *t = arena_alloc(p->d, (last->textlen + n) * 2 + 2);
        memcpy(t, last->text, last->textlen * 2);
        memcpy(t + last->textlen, s, n * 2);
        last->text = t;
        last->textlen += n;
        return;
    }
    node *t = new_node(p, T_TEXT);
    t->text = arena_alloc(p->d, n * 2 + 2);
    memcpy(t->text, s, n * 2);
    t->textlen = n;
    append(c, t);
}

static void push(parser *p, node *n)
{
    append(cur(p), n);
    if (p->depth < (int)(sizeof p->stack / sizeof p->stack[0]))
        p->stack[p->depth++] = n;
}

static void start_tag(parser *p, int tag, attr *attrs, int nattrs, int selfclose)
{
    doc *d = p->d;
    if (tag == T_HTML || tag == T_HEAD)
        return;
    if (tag == T_BODY) {
        for (int i = 0; i < nattrs; i++) {
            int ok;
            COLORREF c = parse_color(attrs[i].value, &ok);
            if (!ok)
                continue;
            if (sieq(attrs[i].name, "bgcolor"))
                d->bg = c, d->has_bg = 1;
            else if (sieq(attrs[i].name, "text"))
                d->fg = c, d->has_fg = 1;
            else if (sieq(attrs[i].name, "link"))
                d->link = c, d->has_link = 1;
            else if (sieq(attrs[i].name, "vlink"))
                d->vlink = c, d->has_vlink = 1;
        }
        for (int i = 0; i < nattrs; i++)
            if (sieq(attrs[i].name, "style")) {
                cssprops pr;
                memset(&pr, 0, sizeof pr);
                parse_decls(attrs[i].value, slen(attrs[i].value), &pr);
                if (pr.has_bg)
                    d->bg = pr.bg, d->has_bg = 1;
                if (pr.has_color)
                    d->fg = pr.color, d->has_fg = 1;
            }
        return;
    }
    if (tag == T_BASE) {
        for (int i = 0; i < nattrs; i++)
            if (sieq(attrs[i].name, "href") && !d->base[0]) {
                char b[URL_MAX];
                url_resolve(d->base, attrs[i].value, b, sizeof b);
                scpy(d->base, b, sizeof d->base);
            }
        return;
    }
    if (tag == T_META) {
        const char *he = NULL, *content = NULL;
        for (int i = 0; i < nattrs; i++) {
            if (sieq(attrs[i].name, "http-equiv"))
                he = attrs[i].value;
            if (sieq(attrs[i].name, "content"))
                content = attrs[i].value;
        }
        if (he && content && sieq(he, "refresh")) {
            int secs = 0;
            const char *c = content;
            while (*c >= '0' && *c <= '9')
                secs = secs * 10 + (*c++ - '0');
            const char *u = sistr(c, "url=");
            d->refresh_secs = secs;
            if (u) {
                u += 4;
                while (*u == '\'' || *u == '"' || *u == ' ')
                    u++;
                char tmp[URL_MAX];
                scpy(tmp, u, sizeof tmp);
                int l = slen(tmp);
                while (l && (tmp[l - 1] == '\'' || tmp[l - 1] == '"' || tmp[l - 1] == ' '))
                    tmp[--l] = 0;
                url_resolve(d->base, tmp, d->refresh_url, sizeof d->refresh_url);
            }
        }
        return;
    }
    if (tag == T_LINK || tag == T_COL || tag == T_PARAM || tag == T_SOURCE || tag == T_TRACK)
        return;
    /* implied end tags */
    if (closes_p(tag))
        close_p(p);
    if (tag == T_LI) {
        int i = find_open(p, T_LI, li_stops);
        if (i > 0)
            pop_to(p, i);
    } else if (tag == T_DT || tag == T_DD) {
        int i = find_open(p, T_DD, dd_stops), j = find_open(p, T_DT, dd_stops);
        if (j > i)
            i = j;
        if (i > 0)
            pop_to(p, i);
    } else if (tag == T_OPTION || tag == T_OPTGROUP) {
        if (cur(p)->tag == T_OPTION)
            pop_to(p, p->depth - 1);
    } else if (tag == T_TR) {
        int i = find_open(p, T_TR, tr_stops);
        if (i > 0)
            pop_to(p, i);
        else {
            /* close cells / sections back to the table */
            int t = find_open(p, T_TABLE, NULL);
            if (t > 0) {
                int s = p->depth - 1;
                while (s > t && p->stack[s]->tag != T_TBODY && p->stack[s]->tag != T_THEAD &&
                       p->stack[s]->tag != T_TFOOT)
                    s--;
                pop_to(p, s + 1);
            }
        }
    } else if (tag == T_TD || tag == T_TH) {
        int i = find_open(p, T_TD, td_stops), j = find_open(p, T_TH, td_stops);
        if (j > i)
            i = j;
        if (i > 0)
            pop_to(p, i);
        /* a cell with no row: make one */
        int tr = find_open(p, T_TR, tr_stops);
        if (tr < 0 && find_open(p, T_TABLE, NULL) > 0) {
            int t = find_open(p, T_TABLE, NULL);
            int s = p->depth - 1;
            while (s > t && p->stack[s]->tag != T_TBODY && p->stack[s]->tag != T_THEAD && p->stack[s]->tag != T_TFOOT)
                s--;
            pop_to(p, s + 1);
            push(p, new_node(p, T_TR));
        } else if (tr > 0)
            pop_to(p, tr + 1);
    } else if (tag == T_THEAD || tag == T_TBODY || tag == T_TFOOT || tag == T_CAPTION || tag == T_COLGROUP) {
        int t = find_open(p, T_TABLE, NULL);
        if (t > 0)
            pop_to(p, t + 1);
    } else if (tag == T_A) {
        int i = find_open(p, T_A, any_stops);
        if (i > 0)
            pop_to(p, i);
    } else if (is_heading(tag)) {
        if (is_heading(cur(p)->tag))
            pop_to(p, p->depth - 1);
    } else if (tag == T_NOBR) {
        int i = find_open(p, T_NOBR, any_stops);
        if (i > 0)
            pop_to(p, i);
    }
    node *n = new_node(p, tag);
    n->attrs = attrs;
    n->nattrs = nattrs;
    if (is_void(tag) || selfclose) {
        append(cur(p), n);
        return;
    }
    push(p, n);
}

static void end_tag(parser *p, int tag)
{
    if (tag == T_HTML || tag == T_BODY || tag == T_HEAD || tag == T_UNKNOWN)
        return;
    if (tag == T_BR) {
        start_tag(p, T_BR, NULL, 0, 1);
        return;
    }
    if (tag == T_P && find_open(p, T_P, p_stops) < 0) {
        start_tag(p, T_P, NULL, 0, 1);     /* a stray </p> makes an empty paragraph */
        return;
    }
    const int *stops = NULL;
    if (tag != T_TABLE && tag != T_TD && tag != T_TH && tag != T_TR && tag != T_TBODY && tag != T_THEAD &&
        tag != T_TFOOT && tag != T_CAPTION)
        stops = any_stops;
    if (tag == T_TD || tag == T_TH || tag == T_TR)
        stops = tr_stops;
    int i = find_open(p, tag, stops);
    if (i > 0)
        pop_to(p, i);
}

/* ------------------------------------------------------------------ tokenizer */
static int is_space(u32 c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f'; }
static int is_alpha(u32 c) { return (c | 32) >= 'a' && (c | 32) <= 'z'; }

/* decode entities in s[0..n) into out; returns the length */
static int decode_entities(const u16 *s, int n, u16 *out, int attr_mode)
{
    int o = 0;
    for (int i = 0; i < n;) {
        if (s[i] == '&') {
            u32 v;
            int k = entity(s + i + 1, n - i - 1, &v);
            /* in attributes, "&name=" is left alone (URL query strings) */
            if (k && !(attr_mode && s[i + k] != ';' && i + 1 + k < n && (s[i + 1 + k] == '=' || is_alpha(s[i + 1 + k])))) {
                out[o++] = v > 0xFFFF ? 0xFFFD : (u16)v;
                i += 1 + k;
                continue;
            }
        }
        out[o++] = s[i] == 0 ? 0xFFFD : s[i];
        i++;
    }
    return o;
}

static char *attr_value(parser *p, const u16 *s, int n)
{
    u16 *tmp = xalloc((n + 1) * 2);
    int m = decode_entities(s, n, tmp, 1);
    char *out = arena_alloc(p->d, m + 1);
    for (int i = 0; i < m; i++) {
        u8 b = uni_to_1252(tmp[i]);
        out[i] = b ? (char)b : '?';
    }
    out[m] = 0;
    xfree(tmp);
    return out;
}

/* case-insensitive search for "</name" from i */
static int find_close(parser *p, int i, const char *name)
{
    int nl = slen(name);
    for (; i + 2 + nl <= p->n; i++) {
        if (p->s[i] != '<' || p->s[i + 1] != '/')
            continue;
        int k = 0;
        while (k < nl && (p->s[i + 2 + k] | 32) == (u16)name[k])
            k++;
        if (k == nl && (i + 2 + nl == p->n || !is_alpha(p->s[i + 2 + nl])))
            return i;
    }
    return p->n;
}

static void tokenize(parser *p)
{
    const u16 *s = p->s;
    int n = p->n, i = 0;
    u16 *tbuf = xalloc((n + 1) * 2);
    while (i < n) {
        if (s[i] != '<') {
            int st = i;
            while (i < n && s[i] != '<')
                i++;
            int m = decode_entities(s + st, i - st, tbuf, 0);
            text_node(p, tbuf, m);
            continue;
        }
        /* '<' */
        if (i + 3 < n && s[i + 1] == '!' && s[i + 2] == '-' && s[i + 3] == '-') {
            int j = i + 4;
            while (j + 2 < n && !(s[j] == '-' && s[j + 1] == '-' && s[j + 2] == '>'))
                j++;
            i = j + 2 < n ? j + 3 : n;
            continue;
        }
        if (i + 1 < n && (s[i + 1] == '!' || s[i + 1] == '?')) {
            /* doctype, CDATA or processing instruction */
            if (i + 8 < n && s[i + 2] == '[' && s[i + 3] == 'C') {
                int j = i + 9;
                int st = j;
                while (j + 2 < n && !(s[j] == ']' && s[j + 1] == ']' && s[j + 2] == '>'))
                    j++;
                text_node(p, s + st, j - st);
                i = j + 3;
                continue;
            }
            while (i < n && s[i] != '>')
                i++;
            i++;
            continue;
        }
        int endtag = i + 1 < n && s[i + 1] == '/';
        int j = i + 1 + endtag;
        if (j >= n || !is_alpha(s[j])) {
            if (endtag) {
                /* "</ >" or "</3" : skip as a bogus comment */
                while (i < n && s[i] != '>')
                    i++;
                i++;
                continue;
            }
            text_node(p, s + i, 1);     /* a literal '<' */
            i++;
            continue;
        }
        char name[32];
        int k = 0;
        while (j < n && !is_space(s[j]) && s[j] != '>' && s[j] != '/') {
            if (k < 31)
                name[k++] = (char)(s[j] >= 'A' && s[j] <= 'Z' ? s[j] + 32 : s[j] < 128 ? s[j] : '?');
            j++;
        }
        name[k] = 0;
        int tag = tag_of(name);
        /* attributes */
        attr tmp[64];
        int na = 0, selfclose = 0;
        for (;;) {
            while (j < n && (is_space(s[j]) || (s[j] == '/' && !(j + 1 < n && s[j + 1] == '>'))))
                j++;
            if (j >= n)
                break;
            if (s[j] == '>') {
                j++;
                break;
            }
            if (s[j] == '/' && j + 1 < n && s[j + 1] == '>') {
                selfclose = 1;
                j += 2;
                break;
            }
            int ns = j;
            while (j < n && !is_space(s[j]) && s[j] != '>' && s[j] != '=' && !(s[j] == '/' && j + 1 < n && s[j + 1] == '>'))
                j++;
            if (j == ns)
                j++;    /* e.g. a stray '=' */
            char an[40];
            int al = 0;
            for (int q = ns; q < j && al < 39; q++)
                an[al++] = (char)(s[q] >= 'A' && s[q] <= 'Z' ? s[q] + 32 : s[q] < 128 ? s[q] : '?');
            an[al] = 0;
            while (j < n && is_space(s[j]))
                j++;
            const u16 *vs = NULL;
            int vl = 0;
            if (j < n && s[j] == '=') {
                j++;
                while (j < n && is_space(s[j]))
                    j++;
                if (j < n && (s[j] == '"' || s[j] == '\'')) {
                    u16 q = s[j++];
                    vs = s + j;
                    while (j < n && s[j] != q)
                        j++;
                    vl = (int)(s + j - vs);
                    if (j < n)
                        j++;
                } else {
                    vs = s + j;
                    while (j < n && !is_space(s[j]) && s[j] != '>')
                        j++;
                    vl = (int)(s + j - vs);
                }
            }
            if (!endtag && na < 64 && al) {
                int dup = 0;
                for (int q = 0; q < na; q++)
                    if (sieq(tmp[q].name, an))
                        dup = 1;
                if (!dup) {
                    tmp[na].name = arena_strdup(p->d, an);
                    tmp[na].value = vs ? attr_value(p, vs, vl) : arena_strdup(p->d, "");
                    na++;
                }
            }
        }
        i = j;
        if (endtag) {
            end_tag(p, tag);
            continue;
        }
        attr *attrs = NULL;
        if (na) {
            attrs = arena_alloc(p->d, na * sizeof *attrs);
            memcpy(attrs, tmp, na * sizeof *attrs);
        }
        /* raw text elements */
        if (tag == T_SCRIPT || tag == T_STYLE || tag == T_TEXTAREA || tag == T_TITLE || tag == T_XMP ||
            tag == T_PLAINTEXT || tag == T_NOEMBED) {
            int close = tag == T_PLAINTEXT ? n : find_close(p, i, name);
            if (tag == T_STYLE) {
                int len = close - i;
                char *css = xalloc(len + 1);
                for (int q = 0; q < len; q++)
                    css[q] = s[i + q] < 128 ? (char)s[i + q] : ' ';
                parse_stylesheet(p, css, len);
                xfree(css);
            } else if (tag == T_TITLE) {
                if (!p->d->title[0]) {
                    int m = decode_entities(s + i, close - i, tbuf, 0);
                    char t[256];
                    utf16_to_ansi(tbuf, m, t, sizeof t);
                    /* collapse white space */
                    int o = 0, sp = 1;
                    for (int q = 0; t[q]; q++) {
                        int w = t[q] == ' ' || t[q] == '\n' || t[q] == '\r' || t[q] == '\t';
                        if (w) {
                            if (!sp)
                                p->d->title[o++] = ' ';
                            sp = 1;
                        } else {
                            p->d->title[o++] = t[q];
                            sp = 0;
                        }
                    }
                    while (o && p->d->title[o - 1] == ' ')
                        o--;
                    p->d->title[o] = 0;
                }
            } else if (tag == T_TEXTAREA || tag == T_XMP || tag == T_PLAINTEXT) {
                start_tag(p, tag == T_TEXTAREA ? T_TEXTAREA : T_PRE, attrs, na, 0);
                if (tag == T_TEXTAREA) {
                    int m = decode_entities(s + i, close - i, tbuf, 0);
                    text_node(p, tbuf, m);
                } else
                    text_node(p, s + i, close - i);
                end_tag(p, tag == T_TEXTAREA ? T_TEXTAREA : T_PRE);
            }
            /* script and noembed content is dropped */
            i = close;
            if (i < n) {
                while (i < n && s[i] != '>')
                    i++;
                i++;
            }
            continue;
        }
        start_tag(p, tag, attrs, na, selfclose && tag != T_UNKNOWN && tag != T_DIV && tag != T_SPAN &&
                                         tag != T_A && tag != T_P && tag != T_TD && tag != T_LI);
    }
    xfree(tbuf);
}

doc *html_parse(const u8 *data, int len, const char *charset_hint, const char *base_url, int plain_text)
{
    doc *d = xalloc(sizeof *d);
    scpy(d->base, base_url ? base_url : "", sizeof d->base);
    parser *p = xalloc(sizeof *p);
    p->d = d;
    int n;
    u16 *s = decode(d, data, len, charset_hint, &n);
    p->s = s;
    p->n = n;
    d->root = new_node(p, T_DOC);
    p->stack[0] = d->root;
    p->depth = 1;
    if (plain_text) {
        node *pre = new_node(p, T_PRE);
        push(p, pre);
        text_node(p, s, n);
    } else
        tokenize(p);
    apply_css(p, d->root);
    xfree(s);
    xfree(p->rules);
    xfree(p);
    return d;
}
