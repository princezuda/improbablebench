/* GDI: device contexts, objects, drawing, text, bitmaps, DIBs, palettes and
 * regions, mapped onto GDI32. Win16 returns points and sizes packed into a
 * DWORD (x | y << 16) where Win32 uses an output structure. */
#include "w16.h"

#define A(name) static u32 name(struct ctx16 *c, u32 *a)
#define STR(i) ((const char *)a[i])
#define PTR(i) ((void *)a[i])
#define HD(i) ((HDC)H32((u16)a[i]))
#define HO(i) (H32((u16)a[i]))
#define S(i) ((int)(s16)a[i])

/* GDI32 defines these through a macro its export scan does not see:
 * resolve at run time, and fall back to Get + Offset */
static FARPROC gdi32_proc(const char *n)
{
    HMODULE m = GetModuleHandleA("GDI32.DLL");
    return m ? GetProcAddress(m, n) : NULL;
}
typedef BOOL(WINAPI *ORGFN)(HDC, int, int, LPPOINT);
static BOOL set_org(const char *name, BOOL(WINAPI *get)(HDC, LPPOINT), BOOL(WINAPI *off)(HDC, int, int, LPPOINT), HDC h,
                    int x, int y, LPPOINT old)
{
    ORGFN f = (ORGFN)gdi32_proc(name);
    if (f)
        return f(h, x, y, old);
    POINT o;
    if (!get(h, &o))
        return FALSE;
    if (old)
        *old = o;
    return off(h, x - o.x, y - o.y, NULL);
}
static BOOL SetWindowOrgEx_(HDC h, int x, int y, LPPOINT old) { return set_org("SetWindowOrgEx", GetWindowOrgEx, OffsetWindowOrgEx, h, x, y, old); }
static BOOL SetViewportOrgEx_(HDC h, int x, int y, LPPOINT old) { return set_org("SetViewportOrgEx", GetViewportOrgEx, OffsetViewportOrgEx, h, x, y, old); }
static BOOL SetBrushOrgEx_(HDC h, int x, int y, LPPOINT old)
{
    ORGFN f = (ORGFN)gdi32_proc("SetBrushOrgEx");
    if (f)
        return f(h, x, y, old);
    if (old)
        GetBrushOrgEx(h, old);
    return TRUE;
}
#define SetWindowOrgEx SetWindowOrgEx_
#define SetViewportOrgEx SetViewportOrgEx_
#define SetBrushOrgEx SetBrushOrgEx_

static u32 packpt(POINT p) { return MAKELONG((u16)(s16)p.x, (u16)(s16)p.y); }
static u32 packsz(SIZE s) { return MAKELONG((u16)(s16)s.cx, (u16)(s16)s.cy); }
static void put_pt(void *p, POINT q)
{
    if (p) {
        ((POINT16 *)p)->x = (s16)q.x;
        ((POINT16 *)p)->y = (s16)q.y;
    }
}
static void put_sz(void *p, SIZE q)
{
    if (p) {
        ((SIZE16 *)p)->cx = (s16)q.cx;
        ((SIZE16 *)p)->cy = (s16)q.cy;
    }
}

void logfont16to32(const LOGFONT16 *s, LOGFONTA *d)
{
    memset(d, 0, sizeof *d);
    d->lfHeight = s->lfHeight;
    d->lfWidth = s->lfWidth;
    d->lfEscapement = s->lfEscapement;
    d->lfOrientation = s->lfOrientation;
    d->lfWeight = s->lfWeight;
    d->lfItalic = s->lfItalic;
    d->lfUnderline = s->lfUnderline;
    d->lfStrikeOut = s->lfStrikeOut;
    d->lfCharSet = s->lfCharSet;
    d->lfOutPrecision = s->lfOutPrecision;
    d->lfClipPrecision = s->lfClipPrecision;
    d->lfQuality = s->lfQuality;
    d->lfPitchAndFamily = s->lfPitchAndFamily;
    w16_strncpy(d->lfFaceName, s->lfFaceName, LF_FACESIZE);
}
void logfont32to16(const LOGFONTA *s, LOGFONT16 *d)
{
    memset(d, 0, sizeof *d);
    if (!s)
        return;
    d->lfHeight = (s16)s->lfHeight;
    d->lfWidth = (s16)s->lfWidth;
    d->lfEscapement = (s16)s->lfEscapement;
    d->lfOrientation = (s16)s->lfOrientation;
    d->lfWeight = (s16)s->lfWeight;
    d->lfItalic = s->lfItalic;
    d->lfUnderline = s->lfUnderline;
    d->lfStrikeOut = s->lfStrikeOut;
    d->lfCharSet = s->lfCharSet;
    d->lfOutPrecision = s->lfOutPrecision;
    d->lfClipPrecision = s->lfClipPrecision;
    d->lfQuality = s->lfQuality;
    d->lfPitchAndFamily = s->lfPitchAndFamily;
    w16_strncpy(d->lfFaceName, s->lfFaceName, 32);
}
void textmetric32to16(const TEXTMETRICA *s, TEXTMETRIC16 *d)
{
    memset(d, 0, sizeof *d);
    if (!s)
        return;
    d->tmHeight = (s16)s->tmHeight;
    d->tmAscent = (s16)s->tmAscent;
    d->tmDescent = (s16)s->tmDescent;
    d->tmInternalLeading = (s16)s->tmInternalLeading;
    d->tmExternalLeading = (s16)s->tmExternalLeading;
    d->tmAveCharWidth = (s16)s->tmAveCharWidth;
    d->tmMaxCharWidth = (s16)s->tmMaxCharWidth;
    d->tmWeight = (s16)s->tmWeight;
    d->tmItalic = s->tmItalic;
    d->tmUnderlined = s->tmUnderlined;
    d->tmStruckOut = s->tmStruckOut;
    d->tmFirstChar = s->tmFirstChar;
    d->tmLastChar = s->tmLastChar;
    d->tmDefaultChar = s->tmDefaultChar;
    d->tmBreakChar = s->tmBreakChar;
    d->tmPitchAndFamily = s->tmPitchAndFamily;
    d->tmCharSet = s->tmCharSet;
    d->tmOverhang = (s16)s->tmOverhang;
    d->tmDigitizedAspectX = (s16)s->tmDigitizedAspectX;
    d->tmDigitizedAspectY = (s16)s->tmDigitizedAspectY;
}

static POINT *pts16(const POINT16 *p, int n, POINT *buf, int max)
{
    if (!p || n <= 0)
        return NULL;
    POINT *d = n <= max ? buf : HeapAlloc(GetProcessHeap(), 0, n * sizeof(POINT));
    for (int i = 0; d && i < n; i++) {
        d[i].x = p[i].x;
        d[i].y = p[i].y;
    }
    return d;
}
static void pts_free(POINT *p, POINT *buf)
{
    if (p && p != buf)
        HeapFree(GetProcessHeap(), 0, p);
}

/* ------------------------------------------------------------------ DC state */
A(G_SetBkColor) { return SetBkColor(HD(0), a[1]); }
A(G_SetBkMode) { return SetBkMode(HD(0), S(1)); }
A(G_SetMapMode) { return SetMapMode(HD(0), S(1)); }
A(G_SetROP2) { return SetROP2(HD(0), S(1)); }
A(G_SetRelAbs) { return 1; }
A(G_SetPolyFillMode) { return SetPolyFillMode(HD(0), S(1)); }
A(G_SetStretchBltMode) { return SetStretchBltMode(HD(0), S(1)); }
A(G_SetTextCharacterExtra) { return SetTextCharacterExtra(HD(0), S(1)); }
A(G_SetTextColor) { return SetTextColor(HD(0), a[1]); }
A(G_SetTextJustification) { return SetTextJustification(HD(0), S(1), S(2)); }
A(G_GetBkColor) { return GetBkColor(HD(0)); }
A(G_GetBkMode) { return GetBkMode(HD(0)); }
A(G_GetMapMode) { return GetMapMode(HD(0)); }
A(G_GetPolyFillMode) { return GetPolyFillMode(HD(0)); }
A(G_GetROP2) { return GetROP2(HD(0)); }
A(G_GetRelAbs) { return 1; }
A(G_GetStretchBltMode) { return GetStretchBltMode(HD(0)); }
A(G_GetTextCharacterExtra) { return GetTextCharacterExtra(HD(0)); }
A(G_GetTextColor) { return GetTextColor(HD(0)); }
A(G_GetTextAlign) { return GetTextAlign(HD(0)); }
A(G_SetTextAlign) { return SetTextAlign(HD(0), (u16)a[1]); }
A(G_SetMapperFlags) { return SetMapperFlags(HD(0), a[1]); }
A(G_SaveDC) { return SaveDC(HD(0)); }
A(G_RestoreDC) { return RestoreDC(HD(0), S(1)); }
A(G_GetDeviceCaps) { return (u16)GetDeviceCaps(HD(0), S(1)); }

/* coordinate spaces */
#define PT_OLD(fn)                                                                                                   \
    {                                                                                                                \
        POINT p = { 0, 0 };                                                                                          \
        fn;                                                                                                          \
        return packpt(p);                                                                                            \
    }
#define SZ_OLD(fn)                                                                                                   \
    {                                                                                                                \
        SIZE s = { 0, 0 };                                                                                           \
        fn;                                                                                                          \
        return packsz(s);                                                                                            \
    }
A(G_SetWindowOrg) PT_OLD(SetWindowOrgEx(HD(0), S(1), S(2), &p))
A(G_SetWindowExt) SZ_OLD(SetWindowExtEx(HD(0), S(1), S(2), &s))
A(G_SetViewportOrg) PT_OLD(SetViewportOrgEx(HD(0), S(1), S(2), &p))
A(G_SetViewportExt) SZ_OLD(SetViewportExtEx(HD(0), S(1), S(2), &s))
A(G_OffsetWindowOrg) PT_OLD(OffsetWindowOrgEx(HD(0), S(1), S(2), &p))
A(G_OffsetViewportOrg) PT_OLD(OffsetViewportOrgEx(HD(0), S(1), S(2), &p))
A(G_ScaleWindowExt) SZ_OLD(ScaleWindowExtEx(HD(0), S(1), S(2), S(3), S(4), &s))
A(G_ScaleViewportExt) SZ_OLD(ScaleViewportExtEx(HD(0), S(1), S(2), S(3), S(4), &s))
A(G_GetWindowOrg) PT_OLD(GetWindowOrgEx(HD(0), &p))
A(G_GetViewportOrg) PT_OLD(GetViewportOrgEx(HD(0), &p))
A(G_GetWindowExt) SZ_OLD(GetWindowExtEx(HD(0), &s))
A(G_GetViewportExt) SZ_OLD(GetViewportExtEx(HD(0), &s))
A(G_GetCurrentPosition) PT_OLD(GetCurrentPositionEx(HD(0), &p))
A(G_GetBrushOrg) PT_OLD(GetBrushOrgEx(HD(0), &p))
A(G_SetBrushOrg) PT_OLD(SetBrushOrgEx(HD(0), S(1), S(2), &p))
A(G_GetDCOrg) PT_OLD(GetDCOrgEx(HD(0), &p))
A(G_MoveTo) PT_OLD(MoveToEx(HD(0), S(1), S(2), &p))
A(G_GetBitmapDimension) SZ_OLD(GetBitmapDimensionEx((HBITMAP)HO(0), &s))
A(G_SetBitmapDimension) SZ_OLD(SetBitmapDimensionEx((HBITMAP)HO(0), S(1), S(2), &s))

#define PT_EX(fn, idx)                                                                                               \
    {                                                                                                                \
        POINT p = { 0, 0 };                                                                                          \
        BOOL r = fn;                                                                                                 \
        put_pt(PTR(idx), p);                                                                                         \
        return r;                                                                                                    \
    }
#define SZ_EX(fn, idx)                                                                                               \
    {                                                                                                                \
        SIZE s = { 0, 0 };                                                                                           \
        BOOL r = fn;                                                                                                 \
        put_sz(PTR(idx), s);                                                                                         \
        return r;                                                                                                    \
    }
A(G_MoveToEx) PT_EX(MoveToEx(HD(0), S(1), S(2), &p), 3)
A(G_SetWindowOrgEx) PT_EX(SetWindowOrgEx(HD(0), S(1), S(2), &p), 3)
A(G_SetViewportOrgEx) PT_EX(SetViewportOrgEx(HD(0), S(1), S(2), &p), 3)
A(G_OffsetWindowOrgEx) PT_EX(OffsetWindowOrgEx(HD(0), S(1), S(2), &p), 3)
A(G_OffsetViewportOrgEx) PT_EX(OffsetViewportOrgEx(HD(0), S(1), S(2), &p), 3)
A(G_SetWindowExtEx) SZ_EX(SetWindowExtEx(HD(0), S(1), S(2), &s), 3)
A(G_SetViewportExtEx) SZ_EX(SetViewportExtEx(HD(0), S(1), S(2), &s), 3)
A(G_ScaleWindowExtEx) SZ_EX(ScaleWindowExtEx(HD(0), S(1), S(2), S(3), S(4), &s), 5)
A(G_ScaleViewportExtEx) SZ_EX(ScaleViewportExtEx(HD(0), S(1), S(2), S(3), S(4), &s), 5)
A(G_GetWindowOrgEx) PT_EX(GetWindowOrgEx(HD(0), &p), 1)
A(G_GetViewportOrgEx) PT_EX(GetViewportOrgEx(HD(0), &p), 1)
A(G_GetWindowExtEx) SZ_EX(GetWindowExtEx(HD(0), &s), 1)
A(G_GetViewportExtEx) SZ_EX(GetViewportExtEx(HD(0), &s), 1)
A(G_GetCurrentPositionEx) PT_EX(GetCurrentPositionEx(HD(0), &p), 1)
A(G_GetBrushOrgEx) PT_EX(GetBrushOrgEx(HD(0), &p), 1)
A(G_GetBitmapDimensionEx) SZ_EX(GetBitmapDimensionEx((HBITMAP)HO(0), &s), 1)
A(G_SetBitmapDimensionEx) SZ_EX(SetBitmapDimensionEx((HBITMAP)HO(0), S(1), S(2), &s), 3)

static u32 lp_dp(u32 *a, bool todp)
{
    POINT16 *p = PTR(1);
    int n = S(2);
    POINT buf[64];
    POINT *q = pts16(p, n, buf, 64);
    if (!q)
        return 0;
    BOOL r = todp ? LPtoDP(HD(0), q, n) : DPtoLP(HD(0), q, n);
    for (int i = 0; i < n; i++)
        put_pt(&p[i], q[i]);
    pts_free(q, buf);
    return r;
}
A(G_LPtoDP) { return lp_dp(a, true); }
A(G_DPtoLP) { return lp_dp(a, false); }

/* ------------------------------------------------------------------ drawing */
A(G_LineTo) { return LineTo(HD(0), S(1), S(2)); }
A(G_Arc) { return Arc(HD(0), S(1), S(2), S(3), S(4), S(5), S(6), S(7), S(8)); }
A(G_Chord) { return Chord(HD(0), S(1), S(2), S(3), S(4), S(5), S(6), S(7), S(8)); }
A(G_Pie) { return Pie(HD(0), S(1), S(2), S(3), S(4), S(5), S(6), S(7), S(8)); }
A(G_Ellipse) { return Ellipse(HD(0), S(1), S(2), S(3), S(4)); }
A(G_Rectangle) { return Rectangle(HD(0), S(1), S(2), S(3), S(4)); }
A(G_RoundRect) { return RoundRect(HD(0), S(1), S(2), S(3), S(4), S(5), S(6)); }
A(G_FloodFill) { return FloodFill(HD(0), S(1), S(2), a[3]); }
A(G_ExtFloodFill) { return ExtFloodFill(HD(0), S(1), S(2), a[3], (u16)a[4]); }
A(G_PatBlt) { return PatBlt(HD(0), S(1), S(2), S(3), S(4), a[5]); }
A(G_SetPixel) { return SetPixel(HD(0), S(1), S(2), a[3]); }
A(G_GetPixel) { return GetPixel(HD(0), S(1), S(2)); }
A(G_BitBlt) { return BitBlt(HD(0), S(1), S(2), S(3), S(4), HD(5), S(6), S(7), a[8]); }
A(G_StretchBlt) { return StretchBlt(HD(0), S(1), S(2), S(3), S(4), HD(5), S(6), S(7), S(8), S(9), a[10]); }
A(G_Polygon)
{
    POINT buf[64];
    POINT *q = pts16(PTR(1), S(2), buf, 64);
    BOOL r = q ? Polygon(HD(0), q, S(2)) : 0;
    pts_free(q, buf);
    return r;
}
A(G_Polyline)
{
    POINT buf[64];
    POINT *q = pts16(PTR(1), S(2), buf, 64);
    BOOL r = q ? Polyline(HD(0), q, S(2)) : 0;
    pts_free(q, buf);
    return r;
}
A(G_PolyPolygon)
{
    s16 *cnt = PTR(2);
    int n = S(3), total = 0;
    int counts[256];
    if (!cnt || n <= 0 || n > 256)
        return 0;
    for (int i = 0; i < n; i++) {
        counts[i] = cnt[i];
        total += cnt[i];
    }
    POINT buf[64];
    POINT *q = pts16(PTR(1), total, buf, 64);
    BOOL r = q ? PolyPolygon(HD(0), q, counts, n) : 0;
    pts_free(q, buf);
    return r;
}
A(G_LineDDA) { return LineDDA(S(0), S(1), S(2), S(3), (LINEDDAPROC)thunk32_for(a[4], CB_LINEDDA), a[5]), 0; }

/* text */
A(G_TextOut) { return a[3] ? TextOutA(HD(0), S(1), S(2), STR(3), S(4)) : 0; }
A(G_ExtTextOut)
{
    RECT r;
    RECT16 *r16 = PTR(4);
    if (r16)
        rect16to32(r16, &r);
    int n = (u16)a[6];
    s16 *dx16 = PTR(7);
    int dxbuf[512], *dx = NULL;
    if (dx16 && n <= 512) {
        for (int i = 0; i < n; i++)
            dxbuf[i] = dx16[i];
        dx = dxbuf;
    }
    return ExtTextOutA(HD(0), S(1), S(2), (u16)a[3], r16 ? &r : NULL, STR(5), n, dx);
}
A(G_GetTextExtent)
{
    SIZE s = { 0, 0 };
    if (a[1])
        GetTextExtentPoint32A(HD(0), STR(1), S(2), &s);
    return packsz(s);
}
A(G_GetTextExtentPoint)
{
    SIZE s = { 0, 0 };
    BOOL r = a[1] ? GetTextExtentPoint32A(HD(0), STR(1), S(2), &s) : 0;
    put_sz(PTR(3), s);
    return r;
}
A(G_GetTextFace) { return a[2] ? GetTextFaceA(HD(0), S(1), PTR(2)) : 0; }
A(G_GetTextMetrics)
{
    TEXTMETRICA tm;
    if (!GetTextMetricsA(HD(0), &tm))
        return 0;
    textmetric32to16(&tm, PTR(1));
    return 1;
}
A(G_GetCharWidth)
{
    u16 first = (u16)a[1], last = (u16)a[2];
    s16 *out = PTR(3);
    int w[256];
    if (!out || last < first || last - first >= 256)
        return 0;
    if (!GetCharWidthA(HD(0), first, last, w))
        return 0;
    for (int i = 0; i <= last - first; i++)
        out[i] = (s16)w[i];
    return 1;
}
A(G_GetTextCharset) { return GetTextCharset(HD(0)); }

/* ------------------------------------------------------------------ objects */
A(G_GetStockObject) { return H16(GetStockObject(S(0))); }
A(G_SelectObject)
{
    HGDIOBJ o = SelectObject(HD(0), HO(1));
    if (nshadows && o)
        shadow_selected(HD(0), HO(1), o);
    /* regions return a complexity code, not a handle */
    if ((u32)o <= 3 && GetObjectType(HO(1)) == OBJ_REGION)
        return (u32)o;
    return H16(o);
}
A(G_DeleteObject)
{
    shadow_deleted(HO(0));      /* a DIB section's selectors go with it */
    return DeleteObject(HO(0));
}
A(G_UnrealizeObject) { return UnrealizeObject(HO(0)); }
A(G_IsGDIObject) { return GetObjectType(HO(0)) != 0; }
A(G_CreatePen) { return H16(CreatePen(S(0), S(1), a[2])); }
A(G_CreatePenIndirect)
{
    LOGPEN16 *p = PTR(0);
    if (!p)
        return 0;
    LOGPEN lp = { p->lopnStyle, { p->lopnWidth.x, p->lopnWidth.y }, p->lopnColor };
    return H16(CreatePenIndirect(&lp));
}
A(G_CreateSolidBrush) { return H16(CreateSolidBrush(a[0])); }
A(G_CreateHatchBrush) { return H16(CreateHatchBrush(S(0), a[1])); }
A(G_CreatePatternBrush) { return H16(CreatePatternBrush((HBITMAP)HO(0))); }
A(G_CreateBrushIndirect)
{
    LOGBRUSH16 *b = PTR(0);
    if (!b)
        return 0;
    LOGBRUSH lb;
    lb.lbStyle = b->lbStyle;
    lb.lbColor = b->lbColor;
    lb.lbHatch = b->lbStyle == BS_PATTERN ? (ULONG_PTR)H32((u16)b->lbHatch) : (ULONG_PTR)(s32)b->lbHatch;
    if (b->lbStyle == BS_DIBPATTERN) {
        const void *dib = sel_lin((u16)b->lbHatch | 1);
        return dib ? H16(CreateDIBPatternBrushPt(dib, b->lbColor & 0xFFFF)) : 0;
    }
    return H16(CreateBrushIndirect(&lb));
}
A(G_CreateDIBPatternBrush)
{
    const void *dib = sel_lin((u16)a[0] | 1);
    return dib ? H16(CreateDIBPatternBrushPt(dib, (u16)a[1])) : 0;
}
A(G_CreateFont)
{
    return H16(CreateFontA(S(0), S(1), S(2), S(3), S(4), (u8)a[5], (u8)a[6], (u8)a[7], (u8)a[8], (u8)a[9], (u8)a[10],
                           (u8)a[11], (u8)a[12], STR(13)));
}
A(G_CreateFontIndirect)
{
    LOGFONTA lf;
    if (!a[0])
        return 0;
    logfont16to32(PTR(0), &lf);
    return H16(CreateFontIndirectA(&lf));
}
A(G_GetObject)
{
    HGDIOBJ h = HO(0);
    int n = S(1);
    u8 *out = PTR(2);
    DWORD t = GetObjectType(h);
    switch (t) {
    case OBJ_PEN: {
        LOGPEN lp;
        if (!GetObjectA(h, sizeof lp, &lp))
            return 0;
        LOGPEN16 p16 = { (u16)lp.lopnStyle, { (s16)lp.lopnWidth.x, (s16)lp.lopnWidth.y }, lp.lopnColor };
        if (out)
            memcpy(out, &p16, n < (int)sizeof p16 ? n : (int)sizeof p16);
        return sizeof p16;
    }
    case OBJ_BRUSH: {
        LOGBRUSH lb;
        if (!GetObjectA(h, sizeof lb, &lb))
            return 0;
        LOGBRUSH16 b16 = { (u16)lb.lbStyle, lb.lbColor, (s16)lb.lbHatch };
        if (out)
            memcpy(out, &b16, n < (int)sizeof b16 ? n : (int)sizeof b16);
        return sizeof b16;
    }
    case OBJ_FONT: {
        LOGFONTA lf;
        if (!GetObjectA(h, sizeof lf, &lf))
            return 0;
        LOGFONT16 f16;
        logfont32to16(&lf, &f16);
        if (out)
            memcpy(out, &f16, n < (int)sizeof f16 ? n : (int)sizeof f16);
        return n < (int)sizeof f16 ? n : sizeof f16;
    }
    case OBJ_BITMAP: {
        BITMAP bm;
        if (!GetObjectA(h, sizeof bm, &bm))
            return 0;
        BITMAP16 b16 = { (s16)bm.bmType, (s16)bm.bmWidth, (s16)bm.bmHeight, (s16)bm.bmWidthBytes, (u8)bm.bmPlanes,
                         (u8)bm.bmBitsPixel, 0 };
        if (out)
            memcpy(out, &b16, n < (int)sizeof b16 ? n : (int)sizeof b16);
        return sizeof b16;
    }
    case OBJ_PAL: {
        WORD cnt = 0;
        GetObjectA(h, sizeof cnt, &cnt);
        if (out && n >= 2)
            *(u16 *)out = cnt;
        return 2;
    }
    }
    return 0;
}
A(G_EnumObjects)
{
    typedef int(WINAPI * EO)(HDC, int, GOBJENUMPROC, LPARAM);
    EO f = (EO)gdi32_proc("EnumObjects");
    return f ? f(HD(0), S(1), (GOBJENUMPROC)thunk32_for(a[2], CB_ENUMOBJ), a[3]) : 0;
}
A(G_EnumFonts) { return EnumFontsA(HD(0), STR(1), (FONTENUMPROCA)thunk32_for(a[2], CB_ENUMFONT), a[3]); }
A(G_EnumFontFamilies) { return EnumFontFamiliesA(HD(0), STR(1), (FONTENUMPROCA)thunk32_for(a[2], CB_ENUMFONT), a[3]); }
A(G_AddFontResource) { return SELOF(a[0]) ? AddFontResourceA(MapSL(a[0])) : 0; }
A(G_RemoveFontResource) { return SELOF(a[0]) ? RemoveFontResourceA(MapSL(a[0])) : 0; }
A(G_GetNearestColor) { return GetNearestColor(HD(0), a[1]); }

/* ------------------------------------------------------------------ DCs */
A(G_CreateCompatibleDC) { return H16(CreateCompatibleDC(HD(0))); }
A(G_CreateDC)
{
    const char *drv = STR(0), *dev = STR(1);
    if (drv && (!w16_stricmp(drv, "DISPLAY") || !w16_stricmp(drv, "DISPLAY.DRV")))
        return H16(CreateDCA("DISPLAY", NULL, NULL, NULL));
    return H16(CreateDCA(drv, dev, STR(2), NULL));
}
A(G_CreateIC) { return H16(CreateDCA("DISPLAY", NULL, NULL, NULL)); }
A(G_DeleteDC) { return DeleteDC(HD(0)); }
A(G_ResetDC) { return a[0]; }
A(G_Escape)
{
    s16 esc = S(1);
    if (esc == 8)   /* QUERYESCSUPPORT */
        return 0;
    return 0;
}

/* ------------------------------------------------------------------ bitmaps and DIBs */
A(G_CreateBitmap) { return H16(CreateBitmap(S(0), S(1), (u16)a[2], (u16)a[3], PTR(4))); }
A(G_CreateBitmapIndirect)
{
    BITMAP16 *b = PTR(0);
    if (!b)
        return 0;
    return H16(CreateBitmap(b->bmWidth, b->bmHeight, b->bmPlanes, b->bmBitsPixel, MapSL(b->bmBits)));
}
A(G_CreateCompatibleBitmap) { return H16(CreateCompatibleBitmap(HD(0), S(1), S(2))); }
A(G_CreateDiscardableBitmap) { return H16(CreateCompatibleBitmap(HD(0), S(1), S(2))); }
A(G_GetBitmapBits) { return GetBitmapBits((HBITMAP)HO(0), a[1], MapSL(a[2])); }
A(G_SetBitmapBits) { return SetBitmapBits((HBITMAP)HO(0), a[1], MapSL(a[2])); }
A(G_CreateDIBitmap)
{
    return H16(CreateDIBitmap(HD(0), PTR(1), a[2], MapSL(a[3]), PTR(4), (u16)a[5]));
}
A(G_SetDIBits) { return SetDIBits(HD(0), (HBITMAP)HO(1), (u16)a[2], (u16)a[3], MapSL(a[4]), PTR(5), (u16)a[6]); }
A(G_GetDIBits) { return GetDIBits(HD(0), (HBITMAP)HO(1), (u16)a[2], (u16)a[3], MapSL(a[4]), PTR(5), (u16)a[6]); }
A(G_StretchDIBits)
{
    return StretchDIBits(HD(0), S(1), S(2), S(3), S(4), S(5), S(6), S(7), S(8), MapSL(a[9]), PTR(10), (u16)a[11],
                         a[12]);
}
A(G_SetDIBitsToDevice)
{
    return SetDIBitsToDevice(HD(0), S(1), S(2), S(3), S(4), S(5), S(6), (u16)a[7], (u16)a[8], MapSL(a[9]), PTR(10),
                             (u16)a[11]);
}
/* map a block of 32-bit memory (a DIB section) for 16-bit code: tiled
 * selectors 8 apart, like a huge global block */
SEGPTR map_huge(void *p, u32 size)
{
    int n = (int)((size + 0xFFFF) >> 16);
    if (!n)
        n = 1;
    u16 sel = sel_alloc(n);
    if (!sel)
        return 0;
    for (int k = 0; k < n; k++) {
        u32 off = (u32)k << 16;
        if (!sel_set(sel + k * 8, (u32)p + off, size - off - 1, 0)) {
            sel_free(sel, n);
            return 0;
        }
    }
    return MAKESEG(sel, 0);
}
A(G_CreateDIBSection)
{
    void *bits = NULL;
    HBITMAP b = CreateDIBSection(HD(0), PTR(1), (u16)a[2], &bits, (HANDLE)a[4], a[5]);
    if (a[3]) {
        BITMAPINFOHEADER *h = PTR(1);
        u32 stride = ((h->biWidth * h->biBitCount + 31) / 32) * 4;
        u32 size = stride * (h->biHeight < 0 ? -h->biHeight : h->biHeight);
        /* the bits are GDI shared memory: the program gets a synchronised copy */
        *(SEGPTR *)PTR(3) = bits ? shadow_create(b, bits, size) : 0;
    }
    return H16(b);
}
A(G_SetDIBColorTable) { return SetDIBColorTable(HD(0), (u16)a[1], (u16)a[2], PTR(3)); }
A(G_GetDIBColorTable) { return GetDIBColorTable(HD(0), (u16)a[1], (u16)a[2], PTR(3)); }

/* ------------------------------------------------------------------ palettes */
A(G_CreatePalette) { return a[0] ? H16(CreatePalette(PTR(0))) : 0; }
A(G_SelectPalette) { return H16(SelectPalette(HD(0), (HPALETTE)HO(1), (u16)a[2])); }
A(G_RealizePalette) { return RealizePalette(HD(0)); }
A(G_GetPaletteEntries) { return GetPaletteEntries((HPALETTE)HO(0), (u16)a[1], (u16)a[2], PTR(3)); }
A(G_SetPaletteEntries) { return SetPaletteEntries((HPALETTE)HO(0), (u16)a[1], (u16)a[2], PTR(3)); }
A(G_AnimatePalette) { AnimatePalette((HPALETTE)HO(0), (u16)a[1], (u16)a[2], PTR(3)); return 0; }
A(G_ResizePalette) { return ResizePalette((HPALETTE)HO(0), (u16)a[1]); }
A(G_GetNearestPaletteIndex) { return GetNearestPaletteIndex((HPALETTE)HO(0), a[1]); }
A(G_RealizeDefaultPalette) { return 0; }
A(G_UpdateColors) { return UpdateColors(HD(0)); }
A(G_SetSystemPaletteUse) { return SetSystemPaletteUse(HD(0), (u16)a[1]); }
A(G_GetSystemPaletteUse) { return GetSystemPaletteUse(HD(0)); }
A(G_GetSystemPaletteEntries) { return GetSystemPaletteEntries(HD(0), (u16)a[1], (u16)a[2], PTR(3)); }

/* ------------------------------------------------------------------ regions and clipping */
A(G_CreateRectRgn) { return H16(CreateRectRgn(S(0), S(1), S(2), S(3))); }
A(G_CreateRectRgnIndirect)
{
    RECT r;
    if (!a[0])
        return 0;
    rect16to32(PTR(0), &r);
    return H16(CreateRectRgnIndirect(&r));
}
A(G_CreateEllipticRgn) { return H16(CreateEllipticRgn(S(0), S(1), S(2), S(3))); }
A(G_CreateEllipticRgnIndirect)
{
    RECT r;
    if (!a[0])
        return 0;
    rect16to32(PTR(0), &r);
    return H16(CreateEllipticRgnIndirect(&r));
}
A(G_CreateRoundRectRgn) { return H16(CreateRoundRectRgn(S(0), S(1), S(2), S(3), S(4), S(5))); }
A(G_CreatePolygonRgn)
{
    POINT buf[64];
    POINT *q = pts16(PTR(0), S(1), buf, 64);
    HRGN r = q ? CreatePolygonRgn(q, S(1), S(2)) : NULL;
    pts_free(q, buf);
    return H16(r);
}
A(G_CreatePolyPolygonRgn)
{
    s16 *cnt = PTR(1);
    int n = S(2), total = 0, counts[256];
    if (!cnt || n <= 0 || n > 256)
        return 0;
    for (int i = 0; i < n; i++) {
        counts[i] = cnt[i];
        total += cnt[i];
    }
    POINT buf[64];
    POINT *q = pts16(PTR(0), total, buf, 64);
    HRGN r = q ? CreatePolyPolygonRgn(q, counts, n, S(3)) : NULL;
    pts_free(q, buf);
    return H16(r);
}
A(G_SetRectRgn) { return SetRectRgn((HRGN)HO(0), S(1), S(2), S(3), S(4)); }
A(G_CombineRgn) { return CombineRgn((HRGN)HO(0), (HRGN)HO(1), (HRGN)HO(2), S(3)); }
A(G_EqualRgn) { return EqualRgn((HRGN)HO(0), (HRGN)HO(1)); }
A(G_OffsetRgn) { return OffsetRgn((HRGN)HO(0), S(1), S(2)); }
A(G_GetRgnBox)
{
    RECT r;
    int t = GetRgnBox((HRGN)HO(0), &r);
    if (a[1])
        rect32to16(&r, PTR(1));
    return t;
}
A(G_PtInRegion) { return PtInRegion((HRGN)HO(0), S(1), S(2)); }
A(G_RectInRegion)
{
    RECT r;
    if (!a[1])
        return 0;
    rect16to32(PTR(1), &r);
    return RectInRegion((HRGN)HO(0), &r);
}
A(G_FillRgn) { return FillRgn(HD(0), (HRGN)HO(1), (HBRUSH)HO(2)); }
A(G_FrameRgn) { return FrameRgn(HD(0), (HRGN)HO(1), (HBRUSH)HO(2), S(3), S(4)); }
A(G_InvertRgn) { return InvertRgn(HD(0), (HRGN)HO(1)); }
A(G_PaintRgn) { return PaintRgn(HD(0), (HRGN)HO(1)); }
A(G_SelectClipRgn) { return SelectClipRgn(HD(0), (HRGN)HO(1)); }
A(G_GetClipRgn)
{
    HRGN r = CreateRectRgn(0, 0, 0, 0);
    if (GetClipRgn(HD(0), r) != 1) {
        DeleteObject(r);
        return 0;
    }
    return H16(r);
}
A(G_ExcludeClipRect) { return ExcludeClipRect(HD(0), S(1), S(2), S(3), S(4)); }
A(G_IntersectClipRect) { return IntersectClipRect(HD(0), S(1), S(2), S(3), S(4)); }
A(G_OffsetClipRgn) { return OffsetClipRgn(HD(0), S(1), S(2)); }
A(G_GetClipBox)
{
    RECT r;
    int t = GetClipBox(HD(0), &r);
    if (a[1])
        rect32to16(&r, PTR(1));
    return t;
}
A(G_PtVisible) { return PtVisible(HD(0), S(1), S(2)); }
A(G_RectVisible)
{
    RECT r;
    if (!a[1])
        return 0;
    rect16to32(PTR(1), &r);
    return RectVisible(HD(0), &r);
}
A(G_SetBoundsRect) { return DCB_RESET; }
A(G_GetBoundsRect) { return DCB_RESET; }

A(G_MulDiv)
{
    s32 n = S(0), m = S(1), d = S(2);
    if (!d)
        return (u16)0x7FFF;
    s64 r = (s64)n * m;
    r = (r + (r >= 0 ? d / 2 : -d / 2)) / d;
    if (r > 32767 || r < -32768)
        return (u16)(r > 0 ? 32767 : -32768);
    return (u16)(s16)r;
}

/* printing: no printers yet */
A(G_StartDoc) { return (u32)-1 & 0xFFFF; }
A(G_Zero) { return 0; }

static const struct api16 gdi_apis[] = {
    { 1, "SetBkColor", "wl", G_SetBkColor },
    { 2, "SetBkMode", "ws", G_SetBkMode },
    { 3, "SetMapMode", "ws", G_SetMapMode },
    { 4, "SetROP2", "ws", G_SetROP2 },
    { 5, "SetRelAbs", "ws", G_SetRelAbs },
    { 6, "SetPolyFillMode", "ws", G_SetPolyFillMode },
    { 7, "SetStretchBltMode", "ws", G_SetStretchBltMode },
    { 8, "SetTextCharacterExtra", "ws", G_SetTextCharacterExtra },
    { 9, "SetTextColor", "wl", G_SetTextColor },
    { 10, "SetTextJustification", "wss", G_SetTextJustification },
    { 11, "SetWindowOrg", "wss", G_SetWindowOrg },
    { 12, "SetWindowExt", "wss", G_SetWindowExt },
    { 13, "SetViewportOrg", "wss", G_SetViewportOrg },
    { 14, "SetViewportExt", "wss", G_SetViewportExt },
    { 15, "OffsetWindowOrg", "wss", G_OffsetWindowOrg },
    { 16, "ScaleWindowExt", "wssss", G_ScaleWindowExt },
    { 17, "OffsetViewportOrg", "wss", G_OffsetViewportOrg },
    { 18, "ScaleViewportExt", "wssss", G_ScaleViewportExt },
    { 19, "LineTo", "wss", G_LineTo },
    { 20, "MoveTo", "wss", G_MoveTo },
    { 21, "ExcludeClipRect", "wssss", G_ExcludeClipRect },
    { 22, "IntersectClipRect", "wssss", G_IntersectClipRect },
    { 23, "Arc", "wssssssss", G_Arc },
    { 24, "Ellipse", "wssss", G_Ellipse },
    { 25, "FloodFill", "wssl", G_FloodFill },
    { 26, "Pie", "wssssssss", G_Pie },
    { 27, "Rectangle", "wssss", G_Rectangle },
    { 28, "RoundRect", "wssssss", G_RoundRect },
    { 29, "PatBlt", "wssssl", G_PatBlt },
    { 30, "SaveDC", "w", G_SaveDC },
    { 31, "SetPixel", "wssl", G_SetPixel },
    { 32, "OffsetClipRgn", "wss", G_OffsetClipRgn },
    { 33, "TextOut", "wssps", G_TextOut },
    { 34, "BitBlt", "wsssswssl", G_BitBlt },
    { 35, "StretchBlt", "wsssswssssl", G_StretchBlt },
    { 36, "Polygon", "wps", G_Polygon },
    { 37, "Polyline", "wps", G_Polyline },
    { 38, "Escape", "wssPP", G_Escape },
    { 39, "RestoreDC", "ws", G_RestoreDC },
    { 40, "FillRgn", "www", G_FillRgn },
    { 41, "FrameRgn", "wwwss", G_FrameRgn },
    { 42, "InvertRgn", "ww", G_InvertRgn },
    { 43, "PaintRgn", "ww", G_PaintRgn },
    { 44, "SelectClipRgn", "ww", G_SelectClipRgn },
    { 45, "SelectObject", "ww", G_SelectObject },
    { 47, "CombineRgn", "wwws", G_CombineRgn },
    { 48, "CreateBitmap", "sswwp", G_CreateBitmap },
    { 49, "CreateBitmapIndirect", "p", G_CreateBitmapIndirect },
    { 50, "CreateBrushIndirect", "p", G_CreateBrushIndirect },
    { 51, "CreateCompatibleBitmap", "wss", G_CreateCompatibleBitmap },
    { 52, "CreateCompatibleDC", "w", G_CreateCompatibleDC },
    { 53, "CreateDC", "pppp", G_CreateDC },
    { 54, "CreateEllipticRgn", "ssss", G_CreateEllipticRgn },
    { 55, "CreateEllipticRgnIndirect", "p", G_CreateEllipticRgnIndirect },
    { 56, "CreateFont", "ssssswwwwwwwwp", G_CreateFont },
    { 57, "CreateFontIndirect", "p", G_CreateFontIndirect },
    { 58, "CreateHatchBrush", "sl", G_CreateHatchBrush },
    { 60, "CreatePatternBrush", "w", G_CreatePatternBrush },
    { 61, "CreatePen", "ssl", G_CreatePen },
    { 62, "CreatePenIndirect", "p", G_CreatePenIndirect },
    { 63, "CreatePolygonRgn", "pss", G_CreatePolygonRgn },
    { 64, "CreateRectRgn", "ssss", G_CreateRectRgn },
    { 65, "CreateRectRgnIndirect", "p", G_CreateRectRgnIndirect },
    { 66, "CreateSolidBrush", "l", G_CreateSolidBrush },
    { 67, "DPtoLP", "wps", G_DPtoLP },
    { 68, "DeleteDC", "w", G_DeleteDC },
    { 69, "DeleteObject", "w", G_DeleteObject },
    { 70, "EnumFonts", "wpPl", G_EnumFonts },
    { 71, "EnumObjects", "wsPl", G_EnumObjects },
    { 72, "EqualRgn", "ww", G_EqualRgn },
    { 74, "GetBitmapBits", "wlP", G_GetBitmapBits },
    { 75, "GetBkColor", "w", G_GetBkColor },
    { 76, "GetBkMode", "w", G_GetBkMode },
    { 77, "GetClipBox", "wp", G_GetClipBox },
    { 78, "GetCurrentPosition", "w", G_GetCurrentPosition },
    { 79, "GetDCOrg", "w", G_GetDCOrg },
    { 80, "GetDeviceCaps", "ws", G_GetDeviceCaps },
    { 81, "GetMapMode", "w", G_GetMapMode },
    { 82, "GetObject", "wsp", G_GetObject },
    { 83, "GetPixel", "wss", G_GetPixel },
    { 84, "GetPolyFillMode", "w", G_GetPolyFillMode },
    { 85, "GetROP2", "w", G_GetROP2 },
    { 86, "GetRelAbs", "w", G_GetRelAbs },
    { 87, "GetStockObject", "s", G_GetStockObject },
    { 88, "GetStretchBltMode", "w", G_GetStretchBltMode },
    { 89, "GetTextCharacterExtra", "w", G_GetTextCharacterExtra },
    { 90, "GetTextColor", "w", G_GetTextColor },
    { 91, "GetTextExtent", "wps", G_GetTextExtent },
    { 92, "GetTextFace", "wsp", G_GetTextFace },
    { 93, "GetTextMetrics", "wp", G_GetTextMetrics },
    { 94, "GetViewportExt", "w", G_GetViewportExt },
    { 95, "GetViewportOrg", "w", G_GetViewportOrg },
    { 96, "GetWindowExt", "w", G_GetWindowExt },
    { 97, "GetWindowOrg", "w", G_GetWindowOrg },
    { 99, "LPtoDP", "wps", G_LPtoDP },
    { 100, "LineDDA", "ssssPl", G_LineDDA },
    { 101, "OffsetRgn", "wss", G_OffsetRgn },
    { 103, "PtVisible", "wss", G_PtVisible },
    { 104, "RectVisible", "wp", G_RectVisible },
    { 106, "SetBitmapBits", "wlP", G_SetBitmapBits },
    { 119, "AddFontResource", "P", G_AddFontResource },
    { 128, "MulDiv", "sss", G_MulDiv },
    { 134, "GetRgnBox", "wp", G_GetRgnBox },
    { 136, "RemoveFontResource", "P", G_RemoveFontResource },
    { 148, "SetBrushOrg", "wss", G_SetBrushOrg },
    { 149, "GetBrushOrg", "w", G_GetBrushOrg },
    { 150, "UnrealizeObject", "w", G_UnrealizeObject },
    { 153, "CreateIC", "pppp", G_CreateIC },
    { 154, "GetNearestColor", "wl", G_GetNearestColor },
    { 156, "CreateDiscardableBitmap", "wss", G_CreateDiscardableBitmap },
    { 161, "PtInRegion", "wss", G_PtInRegion },
    { 162, "GetBitmapDimension", "w", G_GetBitmapDimension },
    { 163, "SetBitmapDimension", "wss", G_SetBitmapDimension },
    { 172, "SetRectRgn", "wssss", G_SetRectRgn },
    { 173, "GetClipRgn", "w", G_GetClipRgn },
    { 181, "RectInRegion", "wp", G_RectInRegion },
    { 193, "SetBoundsRect", "wpw", G_SetBoundsRect },
    { 194, "GetBoundsRect", "wpw", G_GetBoundsRect },
    { 330, "EnumFontFamilies", "wpPl", G_EnumFontFamilies },
    { 345, "GetTextAlign", "w", G_GetTextAlign },
    { 346, "SetTextAlign", "ww", G_SetTextAlign },
    { 348, "Chord", "wssssssss", G_Chord },
    { 349, "SetMapperFlags", "wl", G_SetMapperFlags },
    { 350, "GetCharWidth", "wwwp", G_GetCharWidth },
    { 351, "ExtTextOut", "wsswppwp", G_ExtTextOut },
    { 360, "CreatePalette", "p", G_CreatePalette },
    { 361, "GDISelectPalette", "www", G_SelectPalette },
    { 362, "GDIRealizePalette", "w", G_RealizePalette },
    { 363, "GetPaletteEntries", "wwwp", G_GetPaletteEntries },
    { 364, "SetPaletteEntries", "wwwp", G_SetPaletteEntries },
    { 365, "RealizeDefaultPalette", "w", G_RealizeDefaultPalette },
    { 366, "UpdateColors", "w", G_UpdateColors },
    { 367, "AnimatePalette", "wwwp", G_AnimatePalette },
    { 368, "ResizePalette", "ww", G_ResizePalette },
    { 370, "GetNearestPaletteIndex", "wl", G_GetNearestPaletteIndex },
    { 372, "ExtFloodFill", "wsslw", G_ExtFloodFill },
    { 373, "SetSystemPaletteUse", "ww", G_SetSystemPaletteUse },
    { 374, "GetSystemPaletteUse", "w", G_GetSystemPaletteUse },
    { 375, "GetSystemPaletteEntries", "wwwp", G_GetSystemPaletteEntries },
    { 376, "ResetDC", "wp", G_ResetDC },
    { 377, "StartDoc", "wp", G_StartDoc },
    { 378, "EndDoc", "w", G_Zero },
    { 379, "StartPage", "w", G_Zero },
    { 380, "EndPage", "w", G_Zero },
    { 381, "SetAbortProc", "wP", G_Zero },
    { 382, "AbortDoc", "w", G_Zero },
    { 439, "StretchDIBits", "wssssssssPpwl", G_StretchDIBits },
    { 440, "SetDIBits", "wwwwPpw", G_SetDIBits },
    { 441, "GetDIBits", "wwwwPpw", G_GetDIBits },
    { 442, "CreateDIBitmap", "wplPpw", G_CreateDIBitmap },
    { 443, "SetDIBitsToDevice", "wsssssswwPpw", G_SetDIBitsToDevice },
    { 444, "CreateRoundRectRgn", "ssssss", G_CreateRoundRectRgn },
    { 445, "CreateDIBPatternBrush", "ww", G_CreateDIBPatternBrush },
    { 450, "PolyPolygon", "wpps", G_PolyPolygon },
    { 451, "CreatePolyPolygonRgn", "ppss", G_CreatePolyPolygonRgn },
    { 462, "IsGDIObject", "w", G_IsGDIObject },
    { 468, "GetBitmapDimensionEx", "wp", G_GetBitmapDimensionEx },
    { 469, "GetBrushOrgEx", "wp", G_GetBrushOrgEx },
    { 470, "GetCurrentPositionEx", "wp", G_GetCurrentPositionEx },
    { 471, "GetTextExtentPoint", "wpsp", G_GetTextExtentPoint },
    { 472, "GetViewportExtEx", "wp", G_GetViewportExtEx },
    { 473, "GetViewportOrgEx", "wp", G_GetViewportOrgEx },
    { 474, "GetWindowExtEx", "wp", G_GetWindowExtEx },
    { 475, "GetWindowOrgEx", "wp", G_GetWindowOrgEx },
    { 476, "OffsetViewportOrgEx", "wssp", G_OffsetViewportOrgEx },
    { 477, "OffsetWindowOrgEx", "wssp", G_OffsetWindowOrgEx },
    { 478, "SetBitmapDimensionEx", "wssp", G_SetBitmapDimensionEx },
    { 479, "SetViewportExtEx", "wssp", G_SetViewportExtEx },
    { 480, "SetViewportOrgEx", "wssp", G_SetViewportOrgEx },
    { 481, "SetWindowExtEx", "wssp", G_SetWindowExtEx },
    { 482, "SetWindowOrgEx", "wssp", G_SetWindowOrgEx },
    { 483, "MoveToEx", "wssp", G_MoveToEx },
    { 484, "ScaleViewportExtEx", "wssssp", G_ScaleViewportExtEx },
    { 485, "ScaleWindowExtEx", "wssssp", G_ScaleWindowExtEx },
    { 489, "CreateDIBSection", "wpwpll", G_CreateDIBSection },
    { 602, "SetDIBColorTable", "wwwp", G_SetDIBColorTable },
    { 603, "GetDIBColorTable", "wwwp", G_GetDIBColorTable },
    { 612, "GetTextCharset", "w", G_GetTextCharset },
};

const struct api16 *gdi_table(int *n)
{
    *n = sizeof gdi_apis / sizeof gdi_apis[0];
    return gdi_apis;
}

/* USER's palette entry points go to the same code */
u32 gdi_select_palette(struct ctx16 *c, u32 *a) { return G_SelectPalette(c, a); }
u32 gdi_realize_palette(struct ctx16 *c, u32 *a) { return G_RealizePalette(c, a); }
