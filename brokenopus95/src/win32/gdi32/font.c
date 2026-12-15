/* Fonts. The proportional UI face at 13 pixels and up is hand-drawn
 * (tools/fonts/sans13.txt, compiled by tools/mkfont.py). Other glyphs come from the machine's own VGA ROM (8x8, 8x14 and
 * 8x16 cells, fetched by the loader through INT 10h), turned into
 * proportional faces by trimming empty columns, and synthesised into bold,
 * italic and larger sizes. The OEM (code page 437) glyphs are mapped from
 * Windows ANSI (code page 1252) for text output. */
#include "gdi.h"

static u8 rom16[4096], rom14[3584], rom8[2048];
FONTFACE *font_system, *font_gui, *font_fixed, *font_oem;
#define MAXFACES 128
static FONTFACE *cache[MAXFACES];
static void face_free(FONTFACE *f);
static int ncache;
static struct {
    int cell, weight, italic, underline, strike, kind, oem;
} cache_key[MAXFACES];

/* Latin-1 upper half -> code page 437 glyph (0 = no direct equivalent) */
static const u8 latin1_to_437[96] = {
    0xFF, 0xAD, 0x9B, 0x9C, 0x0F, 0x9D, 0x7C, 0x15, 0x22, 0x63, 0xA6, 0xAE, 0xAA, 0x2D, 0x52, 0x2D,
    0xF8, 0xF1, 0xFD, 0x33, 0x27, 0xE6, 0x14, 0xFA, 0x2C, 0x31, 0xA7, 0xAF, 0xAC, 0xAB, 0x5F, 0xA8,
    0x41, 0x41, 0x41, 0x41, 0x8E, 0x8F, 0x92, 0x80, 0x45, 0x90, 0x45, 0x45, 0x49, 0x49, 0x49, 0x49,
    0x44, 0xA5, 0x4F, 0x4F, 0x4F, 0x4F, 0x99, 0x78, 0x4F, 0x55, 0x55, 0x55, 0x9A, 0x59, 0x54, 0xE1,
    0x85, 0xA0, 0x83, 0x61, 0x84, 0x86, 0x91, 0x87, 0x8A, 0x82, 0x88, 0x89, 0x8D, 0xA1, 0x8C, 0x8B,
    0x64, 0xA4, 0x95, 0xA2, 0x93, 0x6F, 0x94, 0xF6, 0x6F, 0x97, 0xA3, 0x96, 0x81, 0x79, 0x74, 0x98,
};
u8 ansi_to_oem[256];
static u8 a2o[256];

static void build_charmap(void)
{
    for (int i = 0; i < 256; i++)
        a2o[i] = i < 128 ? i : '?';
    for (int i = 0; i < 96; i++)
        a2o[0xA0 + i] = latin1_to_437[i];
    /* 0x80-0x9F in 1252 */
    a2o[0x80] = 'E';
    a2o[0x82] = ',';
    a2o[0x83] = 0x9F;
    a2o[0x84] = '"';
    a2o[0x85] = '.';
    a2o[0x8B] = '<';
    a2o[0x91] = '\'';
    a2o[0x92] = '\'';
    a2o[0x93] = '"';
    a2o[0x94] = '"';
    a2o[0x95] = 0x07;
    a2o[0x96] = '-';
    a2o[0x97] = '-';
    a2o[0x99] = 'T';
    a2o[0x9B] = '>';
    memcpy(ansi_to_oem, a2o, 256);
}

enum { K_PROP = 0, K_FIXED = 1, K_OEM = 2, K_SANS = 3 };

#include "sans13.h"
#define SANS_H 13
#define SANS_BASE 11            /* rows above the baseline */

static const u8 *rom_for(int cell, int *rh)
{
    if (cell <= 10) {
        *rh = 8;
        return rom8;
    }
    if (cell <= 15) {
        *rh = 14;
        return rom14;
    }
    *rh = 16;
    return rom16;
}

/* One glyph's source pixels: a grid sw x sh, and where its baseline is. */
typedef struct {
    int sw, sh, base;
    const u8 *rom;              /* ROM glyph rows (8 pixels each), or */
    const unsigned short *rows; /* hand-drawn rows (16 pixels each) */
    int shift;                  /* ROM: first used column */
} GSRC;

static inline int gsrc_px(const GSRC *g, int x, int y)
{
    if (x < 0 || y < 0 || x >= g->sw || y >= g->sh)
        return 0;
    if (g->rows)
        return (g->rows[y] >> (15 - x)) & 1;
    int sx = x + g->shift;
    return sx < 8 && (g->rom[y] & (0x80 >> sx));
}

/* the ROM cell's baseline: the row under the bottom of 'x' */
static int rom_baseline(const u8 *rom, int rh)
{
    int b = rh - 3;
    for (int y = 0; y < rh; y++)
        if (rom['x' * rh + y])
            b = y + 1;
    return b;
}

static void rom_source(GSRC *g, const u8 *rom, int rh, u8 code, BOOL prop)
{
    const u8 *gl = rom + code * rh;
    int left = 8, right = -1;
    for (int y = 0; y < rh; y++)
        for (int x = 0; x < 8; x++)
            if (gl[y] & (0x80 >> x)) {
                if (x < left) left = x;
                if (x > right) right = x;
            }
    g->rom = gl;
    g->rows = NULL;
    g->sh = rh;
    g->base = rom_baseline(rom, rh);
    if (!prop) {
        g->sw = 8;
        g->shift = 0;
    } else if (right < 0) {
        g->sw = rh >= 14 ? 3 : 2;       /* blank glyph: space-like */
        g->shift = 0;
    } else {
        g->sw = right - left + 1;
        g->shift = left;
    }
}

/* Build a face. K_SANS uses the hand-drawn 13-pixel face (falling back to
 * the ROM for the few characters it does not draw); everything else is
 * the ROM font. Cells above the source height are drawn by scaling. */
static FONTFACE *build_face(int cell, int weight, bool italic, bool underline, bool strike, int kind)
{
    FONTFACE *f = InfSharedZalloc(sizeof *f);
    int rh;
    const u8 *rom = rom_for(kind == K_SANS ? 14 : cell, &rh);
    int srch = kind == K_SANS ? SANS_H : rh;
    int srcbase = kind == K_SANS ? SANS_BASE : rom_baseline(rom, rh);
    BOOL scaled = cell > 20;
    int H = scaled ? cell : (cell < srch ? srch : cell);
    int num = scaled ? cell : 1, den = scaled ? srch : 1;
    int pad_top = scaled ? 0 : (H - srch) / 2;
    int ascent = pad_top + (srcbase * num + den / 2) / den;
    if (kind != K_SANS) {
        ascent = (H * 13 + 8) / 16;
        if (rh == 8 && cell <= 10)
            ascent = H - 1;
    }
    f->height = H;
    f->ascent = ascent;
    f->descent = H - ascent;
    f->weight = weight;
    f->italic = italic;
    f->underline = underline;
    f->strike = strike;
    f->fixed = kind == K_FIXED || kind == K_OEM;
    f->direct = kind == K_SANS;
    bool bold = weight >= 600;
    /* emboldening adds about half a scaled stroke: a whole one fills in small
     * counters (the loops of the infinity sign, e, a) at 1.5x */
    int boldpx = bold ? (scaled ? (num + den) / (2 * den) : 1) : 0;
    if (bold && boldpx < 1)
        boldpx = 1;
    int slant = italic ? (H / 4 > 0 ? H / 4 : 1) : 0;

    GSRC src[256];
    int adv[256], maxpix = 1;
    for (int ch = 0; ch < 256; ch++) {
        GSRC *g = &src[ch];
        if (kind == K_SANS && sans13[ch].w) {
            g->rows = sans13[ch].rows;
            g->rom = NULL;
            g->sw = sans13[ch].w;
            g->sh = SANS_H;
            g->base = SANS_BASE;
            g->shift = 0;
        } else if (kind == K_SANS) {
            rom_source(g, rom, rh, a2o[ch], TRUE);
        } else
            rom_source(g, rom, rh, ch, kind == K_PROP);
        int spacing = kind == K_PROP || kind == K_SANS ? 1 : 0;
        int w = ((g->sw + spacing) * num + den / 2) / den;
        if (w < 1)
            w = 1;
        adv[ch] = w + boldpx;
        if (adv[ch] > 255)
            adv[ch] = 255;
        int pix = (g->sw * num + den - 1) / den + boldpx + slant + 1;
        if (pix > maxpix)
            maxpix = pix;
    }
    int W = (maxpix + 31) / 32;
    f->words = W;
    f->glyphs = InfSharedZalloc(256 * H * W * 4);
    int maxw = 0, sumw = 0, nsum = 0;
    for (int ch = 0; ch < 256; ch++) {
        GSRC *g = &src[ch];
        f->widths[ch] = adv[ch];
        f->offs[ch] = ch * H * W;
        u32 *out = (u32 *)f->glyphs + ch * H * W;
        /* align the source baseline with the face's baseline */
        int yoff = srcbase - g->base;
        int outw = (g->sw * num + den - 1) / den;
        for (int y = 0; y < H; y++) {
            int sy = scaled ? (y * den) / num : y - pad_top;
            sy -= yoff;
            if (sy < 0 || sy >= g->sh)
                continue;
            int sl = slant ? (H - 1 - y) * slant / H : 0;
            for (int x = 0; x < outw; x++) {
                int sx = scaled ? (x * den) / num : x;
                if (!gsrc_px(g, sx, sy))
                    continue;
                for (int b = 0; b <= boldpx; b++) {
                    int ox = x + b + sl;
                    if (ox < W * 32)
                        out[y * W + ox / 32] |= 0x80000000u >> (ox & 31);
                }
            }
        }
        if (ch >= 'a' && ch <= 'z') {
            sumw += f->widths[ch];
            nsum++;
        }
        if (f->widths[ch] > maxw)
            maxw = f->widths[ch];
    }
    f->avgw = nsum ? (sumw + nsum / 2) / nsum : f->widths['x'];
    if (f->fixed)
        f->avgw = f->widths['x'];
    f->maxw = maxw;
    f->charset = kind == K_OEM ? OEM_CHARSET : ANSI_CHARSET;
    return f;
}

static int kind_for_face(const LOGFONTA *lf)
{
    const char *n = lf->lfFaceName;
    if (lf->lfCharSet == OEM_CHARSET || !lstrcmpiA(n, "Terminal"))
        return K_OEM;
    if (!lstrcmpiA(n, "Courier") || !lstrcmpiA(n, "Courier New") || !lstrcmpiA(n, "Fixedsys") ||
        !lstrcmpiA(n, "Lucida Console") || !lstrcmpiA(n, "Consolas") || !lstrcmpiA(n, "Infinity Mono") ||
        !lstrcmpiA(n, "FixedSys"))
        return K_FIXED;
    if (!n[0] && (lf->lfPitchAndFamily & 3) == FIXED_PITCH)
        return K_FIXED;
    if (!n[0] && (lf->lfPitchAndFamily & 0xF0) == FF_MODERN)
        return K_FIXED;
    return K_PROP;
}

FONTFACE *font_realize(const LOGFONTA *lf)
{
    int h = lf->lfHeight;
    int cell;
    if (h == 0)
        cell = !lstrcmpiA(lf->lfFaceName, "System") ? 16 : 13;
    else if (h < 0)
        cell = (-h * 6 + 2) / 5;     /* character height -> cell height (about 20% leading) */
    else
        cell = h;
    if (cell < 6)
        cell = 6;
    if (cell > 160)
        cell = 160;
    int kind = kind_for_face(lf);
    if (kind == K_PROP && cell >= 11 && lstrcmpiA(lf->lfFaceName, "System") && lstrcmpiA(lf->lfFaceName, "Small Fonts"))
        kind = K_SANS;
    /* snap small sizes to the ROM cells */
    if (kind == K_SANS) {
        if (cell < SANS_H)
            cell = SANS_H;
    } else if (cell <= 20) {
        if (cell <= 10)
            cell = 8;
        else if (cell <= 15)
            cell = 14;
        else
            cell = 16;
    }
    int weight = lf->lfWeight ? lf->lfWeight : 400;
    if (!lstrcmpiA(lf->lfFaceName, "System") && !lf->lfWeight)
        weight = 700;
    bool italic = lf->lfItalic != 0, ul = lf->lfUnderline != 0, st = lf->lfStrikeOut != 0;
    int wb = weight >= 600 ? 700 : 400;
    for (int i = 0; i < ncache; i++) {
        if (cache_key[i].cell == cell && cache_key[i].weight == wb && cache_key[i].italic == italic &&
            cache_key[i].underline == ul && cache_key[i].strike == st && cache_key[i].kind == kind) {
            return cache[i];
        }
    }
    FONTFACE *f = build_face(cell, wb, italic, ul, st, kind);
    lstrcpynA(f->face, lf->lfFaceName[0] ? lf->lfFaceName : (kind == K_PROP || kind == K_SANS ? "MS Sans Serif" : "Courier"),
              LF_FACESIZE);
    int slot = ncache < MAXFACES ? ncache : -1;
    if (slot < 0) {
        /* full: reuse the slot of a face no font refers to any more */
        for (int i = 0; i < ncache; i++) {
            FONTFACE *c = cache[i];
            if (c->refs <= 0 && c != font_system && c != font_gui && c != font_fixed && c != font_oem) {
                face_free(c);
                slot = i;
                break;
            }
        }
    }
    if (slot >= 0) {
        f->cached = TRUE;
        cache[slot] = f;
        if (slot == ncache)
            ncache++;
        cache_key[slot].cell = cell;
        cache_key[slot].weight = wb;
        cache_key[slot].italic = italic;
        cache_key[slot].underline = ul;
        cache_key[slot].strike = st;
        cache_key[slot].kind = kind;
    }
    return f;
}

void fonts_init(void)
{
    SYSCALL(SYS_GET_FONT, 0, (u32)rom16, sizeof rom16);
    SYSCALL(SYS_GET_FONT, 1, (u32)rom14, sizeof rom14);
    SYSCALL(SYS_GET_FONT, 2, (u32)rom8, sizeof rom8);
    build_charmap();
    LOGFONTA lf;
    memset(&lf, 0, sizeof lf);
    lstrcpyA(lf.lfFaceName, "System");
    lf.lfHeight = 16;
    lf.lfWeight = 700;
    font_system = font_realize(&lf);
    lstrcpyA(lf.lfFaceName, "MS Sans Serif");
    lf.lfHeight = 13;
    lf.lfWeight = 400;
    font_gui = font_realize(&lf);
    lstrcpyA(lf.lfFaceName, "Courier");
    font_fixed = font_realize(&lf);
    lstrcpyA(lf.lfFaceName, "Terminal");
    lf.lfCharSet = OEM_CHARSET;
    lf.lfHeight = 16;
    font_oem = font_realize(&lf);
}

FONTFACE *WINAPI InfDcFont(HDC h)
{
    DC *dc = dc_get(h);
    if (!dc)
        return font_system;
    GOBJ *o = gdi_get(dc->font, GT_FONT);
    if (!o)
        return font_system;
    return font_face_for(o);
}

/* the face a font object draws with, realised on first use and referenced
 * until the font is deleted */
FONTFACE *font_face_for(GOBJ *o)
{
    if (!o->u.font.face) {
        o->u.font.face = font_realize(&o->u.font.lf);
        if (o->u.font.face)
            o->u.font.face->refs++;
    }
    return o->u.font.face;
}

static void face_free(FONTFACE *f)
{
    InfSharedFree(f->glyphs);
    InfSharedFree(f);
}

void font_face_release(FONTFACE *f)
{
    if (!f)
        return;
    if (--f->refs <= 0 && !f->cached)
        face_free(f);
}

/* the ROM glyph index for a character in this face */
static inline u8 glyph_index(FONTFACE *f, u8 c) { return f->charset == OEM_CHARSET || f->direct ? c : a2o[c]; }

int font_char_width(FONTFACE *f, u8 c) { return f->widths[glyph_index(f, c)]; }

const u32 *font_glyph(FONTFACE *f, u8 c) { return (const u32 *)f->glyphs + f->offs[glyph_index(f, c)]; }

/* ------------------------------------------------------------------ metrics API */
static void fill_tm(FONTFACE *f, TEXTMETRICA *tm)
{
    memset(tm, 0, sizeof *tm);
    tm->tmHeight = f->height;
    tm->tmAscent = f->ascent;
    tm->tmDescent = f->descent;
    tm->tmInternalLeading = f->height > 12 ? 2 : 0;
    tm->tmExternalLeading = 0;
    tm->tmAveCharWidth = f->avgw;
    tm->tmMaxCharWidth = f->maxw;
    tm->tmWeight = f->weight;
    tm->tmOverhang = 0;
    tm->tmDigitizedAspectX = 96;
    tm->tmDigitizedAspectY = 96;
    tm->tmFirstChar = 0x20;
    tm->tmLastChar = 0xFF;
    tm->tmDefaultChar = 0x80;
    tm->tmBreakChar = 0x20;
    tm->tmItalic = f->italic;
    tm->tmUnderlined = f->underline;
    tm->tmStruckOut = f->strike;
    /* TMPF_FIXED_PITCH set means *variable* pitch */
    tm->tmPitchAndFamily = (f->fixed ? FF_MODERN : (FF_SWISS | TMPF_FIXED_PITCH)) | TMPF_VECTOR | TMPF_TRUETYPE;
    tm->tmCharSet = f->charset;
}

BOOL WINAPI GetTextMetricsA(HDC h, LPTEXTMETRICA tm)
{
    LOCK();
    FONTFACE *f = InfDcFont(h);
    fill_tm(f, tm);
    UNLOCK();
    return TRUE;
}

BOOL WINAPI GetTextMetricsW(HDC h, LPTEXTMETRICW tm)
{
    TEXTMETRICA a;
    GetTextMetricsA(h, &a);
    memcpy(tm, &a, offsetof(TEXTMETRICA, tmFirstChar));
    tm->tmFirstChar = a.tmFirstChar;
    tm->tmLastChar = a.tmLastChar;
    tm->tmDefaultChar = a.tmDefaultChar;
    tm->tmBreakChar = a.tmBreakChar;
    tm->tmItalic = a.tmItalic;
    tm->tmUnderlined = a.tmUnderlined;
    tm->tmStruckOut = a.tmStruckOut;
    tm->tmPitchAndFamily = a.tmPitchAndFamily;
    tm->tmCharSet = a.tmCharSet;
    return TRUE;
}

BOOL WINAPI GetCharWidthA(HDC h, UINT first, UINT last, LPINT out)
{
    LOCK();
    FONTFACE *f = InfDcFont(h);
    for (UINT c = first; c <= last; c++)
        out[c - first] = c < 256 ? font_char_width(f, (u8)c) : f->avgw;
    UNLOCK();
    return TRUE;
}
BOOL WINAPI GetCharWidth32A(HDC h, UINT a, UINT b, LPINT o) { return GetCharWidthA(h, a, b, o); }
BOOL WINAPI GetCharWidthW(HDC h, UINT a, UINT b, LPINT o) { return GetCharWidthA(h, a, b, o); }
BOOL WINAPI GetCharWidth32W(HDC h, UINT a, UINT b, LPINT o) { return GetCharWidthA(h, a, b, o); }

BOOL WINAPI GetCharABCWidthsA(HDC h, UINT first, UINT last, LPABC abc)
{
    LOCK();
    FONTFACE *f = InfDcFont(h);
    for (UINT c = first; c <= last; c++) {
        abc[c - first].abcA = 0;
        abc[c - first].abcB = c < 256 ? font_char_width(f, (u8)c) : f->avgw;
        abc[c - first].abcC = 0;
    }
    UNLOCK();
    return TRUE;
}
BOOL WINAPI GetCharABCWidthsW(HDC h, UINT a, UINT b, LPABC o) { return GetCharABCWidthsA(h, a, b, o); }

int WINAPI GetTextFaceA(HDC h, int n, LPSTR buf)
{
    DC *dc = dc_get(h);
    GOBJ *o = dc ? gdi_get(dc->font, GT_FONT) : NULL;
    const char *name = o && o->u.font.lf.lfFaceName[0] ? o->u.font.lf.lfFaceName : "System";
    if (!buf)
        return lstrlenA(name) + 1;
    lstrcpynA(buf, name, n);
    return lstrlenA(buf);
}

int WINAPI GetTextFaceW(HDC h, int n, LPWSTR buf)
{
    char a[LF_FACESIZE];
    int r = GetTextFaceA(h, sizeof a, a);
    if (buf)
        MultiByteToWideChar(CP_ACP, 0, a, -1, buf, n);
    return r;
}

int WINAPI GetTextCharset(HDC h) { return InfDcFont(h)->charset; }
int WINAPI GetTextCharsetInfo(HDC h, LPFONTSIGNATURE sig, DWORD f)
{
    if (sig)
        memset(sig, 0, sizeof *sig);
    return GetTextCharset(h);
}
BOOL WINAPI TranslateCharsetInfo(DWORD *src, LPCHARSETINFO cs, DWORD flags)
{
    memset(cs, 0, sizeof *cs);
    cs->ciCharset = ANSI_CHARSET;
    cs->ciACP = 1252;
    return TRUE;
}
DWORD WINAPI GetFontLanguageInfo(HDC h) { return 0; }
DWORD WINAPI GetFontData(HDC h, DWORD t, DWORD o, LPVOID b, DWORD n) { return GDI_ERROR; }
DWORD WINAPI GetGlyphOutlineA(HDC h, UINT c, UINT f, LPGLYPHMETRICS gm, DWORD n, LPVOID b, const MAT2 *m)
{
    return GDI_ERROR;
}
UINT WINAPI GetOutlineTextMetricsA(HDC h, UINT n, LPOUTLINETEXTMETRICA o) { return 0; }
DWORD WINAPI GetKerningPairsA(HDC h, DWORD n, LPKERNINGPAIR k) { return 0; }
int WINAPI AddFontResourceA(LPCSTR f) { return 1; }
int WINAPI AddFontResourceW(LPCWSTR f) { return 1; }
BOOL WINAPI RemoveFontResourceA(LPCSTR f) { return TRUE; }
BOOL WINAPI RemoveFontResourceW(LPCWSTR f) { return TRUE; }
BOOL WINAPI CreateScalableFontResourceA(DWORD h, LPCSTR a, LPCSTR b, LPCSTR c) { return FALSE; }
DWORD WINAPI GetCharacterPlacementA(HDC h, LPCSTR s, int n, int max, LPGCP_RESULTSA r, DWORD f)
{
    SIZE sz;
    GetTextExtentPoint32A(h, s, n, &sz);
    return MAKELONG(sz.cx, sz.cy);
}

/* ------------------------------------------------------------------ enumeration */
static const struct { const char *name; int kind; BYTE family; BOOL tt; } families[] = {
    { "MS Sans Serif", K_PROP, FF_SWISS | VARIABLE_PITCH, FALSE },
    { "System", K_PROP, FF_SWISS | VARIABLE_PITCH, FALSE },
    { "Arial", K_PROP, FF_SWISS | VARIABLE_PITCH, TRUE },
    { "Times New Roman", K_PROP, FF_ROMAN | VARIABLE_PITCH, TRUE },
    { "Small Fonts", K_PROP, FF_SWISS | VARIABLE_PITCH, FALSE },
    { "Infinity Sans", K_PROP, FF_SWISS | VARIABLE_PITCH, TRUE },
    { "Courier", K_FIXED, FF_MODERN | FIXED_PITCH, FALSE },
    { "Courier New", K_FIXED, FF_MODERN | FIXED_PITCH, TRUE },
    { "Fixedsys", K_FIXED, FF_MODERN | FIXED_PITCH, FALSE },
    { "Terminal", K_OEM, FF_MODERN | FIXED_PITCH, FALSE },
    { "Infinity Mono", K_FIXED, FF_MODERN | FIXED_PITCH, TRUE },
};

static int enum_fonts(HDC h, LPCSTR face, FONTENUMPROCA fn, LPARAM lp, bool ex)
{
    int r = 1;
    for (unsigned i = 0; i < sizeof families / sizeof families[0]; i++) {
        if (face && face[0] && lstrcmpiA(face, families[i].name))
            continue;
        ENUMLOGFONTEXA elf;
        NEWTEXTMETRICEXA ntm;
        memset(&elf, 0, sizeof elf);
        memset(&ntm, 0, sizeof ntm);
        LOGFONTA *lf = &elf.elfLogFont;
        lf->lfHeight = 16;
        lf->lfWeight = 400;
        lf->lfCharSet = families[i].kind == K_OEM ? OEM_CHARSET : ANSI_CHARSET;
        lf->lfPitchAndFamily = families[i].family;
        lstrcpyA(lf->lfFaceName, families[i].name);
        lstrcpyA((char *)elf.elfFullName, families[i].name);
        lstrcpyA((char *)elf.elfStyle, "Regular");
        LOCK();
        FONTFACE *f = font_realize(lf);
        TEXTMETRICA tm;
        fill_tm(f, &tm);
        if (!f->cached && f->refs <= 0)
            face_free(f);
        UNLOCK();
        memcpy(&ntm.ntmTm, &tm, sizeof tm);
        r = fn(lf, (TEXTMETRICA *)&ntm, families[i].tt ? TRUETYPE_FONTTYPE : RASTER_FONTTYPE, lp);
        if (!r)
            break;
    }
    return r;
}

int WINAPI EnumFontFamiliesA(HDC h, LPCSTR face, FONTENUMPROCA fn, LPARAM lp) { return enum_fonts(h, face, fn, lp, false); }
int WINAPI EnumFontsA(HDC h, LPCSTR face, FONTENUMPROCA fn, LPARAM lp) { return enum_fonts(h, face, fn, lp, false); }
int WINAPI EnumFontFamiliesExA(HDC h, LPLOGFONTA lf, FONTENUMPROCA fn, LPARAM lp, DWORD f)
{
    return enum_fonts(h, lf ? lf->lfFaceName : NULL, fn, lp, true);
}

typedef struct { FONTENUMPROCW fn; LPARAM lp; } WENUM;
static int CALLBACK wenum_thunk(const LOGFONTA *lf, const TEXTMETRICA *tm, DWORD type, LPARAM lp)
{
    WENUM *w = (WENUM *)lp;
    ENUMLOGFONTEXW wl;
    NEWTEXTMETRICEXW wt;
    memset(&wl, 0, sizeof wl);
    memset(&wt, 0, sizeof wt);
    memcpy(&wl.elfLogFont, lf, offsetof(LOGFONTA, lfFaceName));
    MultiByteToWideChar(CP_ACP, 0, lf->lfFaceName, -1, wl.elfLogFont.lfFaceName, LF_FACESIZE);
    MultiByteToWideChar(CP_ACP, 0, lf->lfFaceName, -1, wl.elfFullName, LF_FULLFACESIZE);
    memcpy(&wt.ntmTm, tm, offsetof(TEXTMETRICA, tmFirstChar));
    wt.ntmTm.tmCharSet = tm->tmCharSet;
    wt.ntmTm.tmPitchAndFamily = tm->tmPitchAndFamily;
    return w->fn(&wl.elfLogFont, (TEXTMETRICW *)&wt, type, w->lp);
}

int WINAPI EnumFontFamiliesW(HDC h, LPCWSTR face, FONTENUMPROCW fn, LPARAM lp)
{
    char a[LF_FACESIZE] = "";
    if (face)
        WideCharToMultiByte(CP_ACP, 0, face, -1, a, sizeof a, NULL, NULL);
    WENUM w = { fn, lp };
    return enum_fonts(h, face ? a : NULL, wenum_thunk, (LPARAM)&w, false);
}

int WINAPI EnumFontFamiliesExW(HDC h, LPLOGFONTW lf, FONTENUMPROCW fn, LPARAM lp, DWORD f)
{
    return EnumFontFamiliesW(h, lf ? lf->lfFaceName : NULL, fn, lp);
}

int WINAPI EnumFontsW(HDC h, LPCWSTR face, FONTENUMPROCW fn, LPARAM lp) { return EnumFontFamiliesW(h, face, fn, lp); }
