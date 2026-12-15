/* Pens, brushes, fonts, palettes; SelectObject, GetObject, DeleteObject. */
#include "gdi.h"

extern HPALETTE default_palette;

HPEN WINAPI CreatePen(int style, int width, COLORREF c)
{
    LOCK();
    HPEN h = gdi_alloc(GT_PEN);
    if (h) {
        PEN *p = &gdi_objects[H2I(h)].u.pen;
        p->style = style & PS_STYLE_MASK;
        p->width = width < 0 ? 0 : width;
        p->color = c;
    }
    UNLOCK();
    return h;
}

HPEN WINAPI CreatePenIndirect(const LOGPEN *lp) { return CreatePen(lp->lopnStyle, lp->lopnWidth.x, lp->lopnColor); }

HPEN WINAPI ExtCreatePen(DWORD style, DWORD width, const LOGBRUSH *lb, DWORD n, const DWORD *st)
{
    return CreatePen(style & PS_STYLE_MASK, width, lb ? lb->lbColor : 0);
}

static HBRUSH new_brush(int style, COLORREF c, int hatch, HBITMAP pat)
{
    LOCK();
    HBRUSH h = gdi_alloc(GT_BRUSH);
    if (h) {
        BRUSH *b = &gdi_objects[H2I(h)].u.brush;
        b->style = style;
        b->color = c;
        b->hatch = hatch;
        b->pattern = pat;
        b->syscolor = -1;
    }
    UNLOCK();
    return h;
}

HBRUSH WINAPI CreateSolidBrush(COLORREF c) { return new_brush(BS_SOLID, c, 0, NULL); }
HBRUSH WINAPI CreateHatchBrush(int hatch, COLORREF c) { return new_brush(BS_HATCHED, c, hatch, NULL); }

/* brushes keep their own copy of the pattern bitmap */
static HBITMAP copy_bitmap(HBITMAP src)
{
    GOBJ *o = gdi_get(src, GT_BITMAP);
    if (!o)
        return NULL;
    SURF *s = &o->u.bmp->s;
    HBITMAP c = bitmap_create(s->w, s->h, s->bpp, NULL, s->pal, s->ncolors, FALSE);
    GOBJ *co = gdi_get(c, GT_BITMAP);
    if (co) {
        SURF *d = &co->u.bmp->s;
        int rowb = s->stride < 0 ? -s->stride : s->stride;
        for (int y = 0; y < s->h; y++)
            memcpy(d->bits + y * d->stride, s->bits + y * s->stride, rowb < iabs(d->stride) ? rowb : iabs(d->stride));
        d->ncolors = s->ncolors;
        memcpy(d->pal, s->pal, sizeof s->pal);
    }
    return c;
}

HBRUSH WINAPI CreatePatternBrush(HBITMAP bm)
{
    LOCK();
    HBITMAP c = copy_bitmap(bm);
    UNLOCK();
    return new_brush(BS_PATTERN, 0, 0, c);
}

HBRUSH WINAPI CreateDIBPatternBrushPt(const void *packed, UINT usage)
{
    const BITMAPINFO *bi = packed;
    int ncol = bi->bmiHeader.biClrUsed ? bi->bmiHeader.biClrUsed
                                       : (bi->bmiHeader.biBitCount <= 8 ? 1 << bi->bmiHeader.biBitCount : 0);
    const u8 *bits = (const u8 *)bi + bi->bmiHeader.biSize + ncol * (usage == DIB_PAL_COLORS ? 2 : 4);
    extern HBITMAP dib_to_bitmap(const BITMAPINFO *bi, const void *bits, UINT usage, HDC hdc);
    LOCK();
    HBITMAP b = dib_to_bitmap(bi, bits, usage, NULL);
    UNLOCK();
    return new_brush(BS_DIBPATTERN, 0, 0, b);
}

HBRUSH WINAPI CreateDIBPatternBrush(HGLOBAL h, UINT usage)
{
    void *p = GlobalLock(h);
    HBRUSH b = CreateDIBPatternBrushPt(p, usage);
    GlobalUnlock(h);
    return b;
}

HBRUSH WINAPI CreateBrushIndirect(const LOGBRUSH *lb)
{
    switch (lb->lbStyle) {
    case BS_SOLID: return CreateSolidBrush(lb->lbColor);
    case BS_HATCHED: return CreateHatchBrush(lb->lbHatch, lb->lbColor);
    case BS_PATTERN: return CreatePatternBrush((HBITMAP)lb->lbHatch);
    case BS_DIBPATTERN: return CreateDIBPatternBrush((HGLOBAL)lb->lbHatch, lb->lbColor);
    case BS_DIBPATTERNPT: return CreateDIBPatternBrushPt((void *)lb->lbHatch, lb->lbColor);
    default: return GetStockObject(NULL_BRUSH);
    }
}

/* USER's system colour brushes follow the current colour scheme */
HBRUSH WINAPI InfCreateSysColorBrush(int idx)
{
    HBRUSH h = new_brush(BS_SOLID, 0, 0, NULL);
    GOBJ *o = gdi_get(h, GT_BRUSH);
    if (o) {
        o->u.brush.syscolor = idx;
        o->stock = 1;
    }
    return h;
}

HFONT WINAPI CreateFontIndirectA(const LOGFONTA *lf)
{
    if (!lf)
        return NULL;
    LOCK();
    HFONT h = gdi_alloc(GT_FONT);
    if (h)
        gdi_objects[H2I(h)].u.font.lf = *lf;
    UNLOCK();
    return h;
}

HFONT WINAPI CreateFontIndirectW(const LOGFONTW *lf)
{
    LOGFONTA a;
    memcpy(&a, lf, offsetof(LOGFONTA, lfFaceName));
    WideCharToMultiByte(CP_ACP, 0, lf->lfFaceName, -1, a.lfFaceName, LF_FACESIZE, NULL, NULL);
    return CreateFontIndirectA(&a);
}

HFONT WINAPI CreateFontA(int h, int w, int esc, int ori, int weight, DWORD italic, DWORD underline, DWORD strike,
                         DWORD charset, DWORD outprec, DWORD clipprec, DWORD quality, DWORD pitch, LPCSTR face)
{
    LOGFONTA lf;
    memset(&lf, 0, sizeof lf);
    lf.lfHeight = h;
    lf.lfWidth = w;
    lf.lfEscapement = esc;
    lf.lfOrientation = ori;
    lf.lfWeight = weight;
    lf.lfItalic = (BYTE)italic;
    lf.lfUnderline = (BYTE)underline;
    lf.lfStrikeOut = (BYTE)strike;
    lf.lfCharSet = (BYTE)charset;
    lf.lfOutPrecision = (BYTE)outprec;
    lf.lfClipPrecision = (BYTE)clipprec;
    lf.lfQuality = (BYTE)quality;
    lf.lfPitchAndFamily = (BYTE)pitch;
    if (face)
        lstrcpynA(lf.lfFaceName, face, LF_FACESIZE);
    return CreateFontIndirectA(&lf);
}

HFONT WINAPI CreateFontW(int h, int w, int esc, int ori, int weight, DWORD italic, DWORD underline, DWORD strike,
                         DWORD charset, DWORD outprec, DWORD clipprec, DWORD quality, DWORD pitch, LPCWSTR face)
{
    char a[LF_FACESIZE] = "";
    if (face)
        WideCharToMultiByte(CP_ACP, 0, face, -1, a, sizeof a, NULL, NULL);
    return CreateFontA(h, w, esc, ori, weight, italic, underline, strike, charset, outprec, clipprec, quality, pitch,
                       face ? a : NULL);
}

/* ------------------------------------------------------------------ select / delete */
HGDIOBJ WINAPI SelectObject(HDC hdc, HGDIOBJ h)
{
    LOCK();
    DC *dc = dc_get(hdc);
    GOBJ *o = gdi_get(h, -1);
    HGDIOBJ old = NULL;
    if (!dc || !o) {
        UNLOCK();
        return NULL;
    }
    switch (o->type) {
    case GT_PEN:
    case GT_EXTPEN:
        old = dc->pen;
        dc->pen = h;
        break;
    case GT_BRUSH:
        old = dc->brush;
        dc->brush = h;
        break;
    case GT_FONT:
        old = dc->font;
        dc->font = h;
        break;
    case GT_BITMAP: {
        if (dc->type != DCT_MEMORY) {
            UNLOCK();
            return NULL;
        }
        BITMAP_OBJ *b = o->u.bmp;
        /* Windows refuses to select a bitmap into two DCs; the stock 1x1
         * default every memory DC starts with is the exception (it sits in
         * all of them at once). Without it, restoring the default fails
         * whenever another process holds a fresh memory DC, the caller's
         * own bitmap stays selected, its DeleteObject fails and DeleteDC
         * orphans it: a leak in every program doing the usual
         * select / draw / select-back / delete. */
        if (!o->stock && b->selected_in && b->selected_in != hdc && dc_get(b->selected_in) &&
            dc_get(b->selected_in)->bitmap == h) {
            UNLOCK();
            return NULL;
        }
        old = dc->bitmap;
        GOBJ *ob = gdi_get(old, GT_BITMAP);
        if (ob && !ob->stock && ob->u.bmp->selected_in == hdc)
            ob->u.bmp->selected_in = NULL;
        if (!o->stock)
            b->selected_in = hdc;
        dc->bitmap = h;
        dc->surf = &b->s;
        InfRgnSetRect(dc->vis, 0, 0, b->s.w, b->s.h);
        dc->eff_valid = FALSE;
        break;
    }
    case GT_REGION:
        UNLOCK();
        return (HGDIOBJ)(DWORD_PTR)SelectClipRgn(hdc, h);
    case GT_PALETTE:
        old = dc->palette;
        dc->palette = h;
        break;
    default:
        break;
    }
    UNLOCK();
    return old;
}

BOOL WINAPI DeleteObject(HGDIOBJ h)
{
    LOCK();
    GOBJ *o = gdi_get(h, -1);
    if (!o || o->stock) {
        UNLOCK();
        return o != NULL;
    }
    switch (o->type) {
    case GT_BITMAP: {
        BITMAP_OBJ *b = o->u.bmp;
        DC *dc = b->selected_in ? dc_get(b->selected_in) : NULL;
        if (dc && dc->bitmap == h) {
            /* still selected: Windows fails the delete */
            UNLOCK();
            return FALSE;
        }
        if (b->view) {
            /* the view is in the owner's address space (gone with it if it died) */
            if (o->owner_pid == GetCurrentProcessId())
                UnmapViewOfFile(b->view);
        }
        else if (b->alloc)
            InfSharedFree(b->alloc);
        if (b->charged)
            gdi_bitmap_uncharge(o->owner_pid, b->charged);
        InfSharedFree(b);
        break;
    }
    case GT_BRUSH:
        if (o->u.brush.pattern)
            DeleteObject(o->u.brush.pattern);
        break;
    case GT_REGION:
        InfRgnFree(o->u.rgn);
        break;
    case GT_PALETTE:
        InfSharedFree(o->u.pal);
        break;
    case GT_FONT:
        font_face_release(o->u.font.face);
        o->u.font.face = NULL;
        break;
    case GT_DC:
        UNLOCK();
        return DeleteDC(h);
    default:
        break;
    }
    gdi_quota_release(o);
    o->type = GT_FREE;
    UNLOCK();
    return TRUE;
}

int WINAPI GetObjectA(HGDIOBJ h, int n, LPVOID buf)
{
    LOCK();
    GOBJ *o = gdi_get(h, -1);
    int r = 0;
    if (!o) {
        UNLOCK();
        return 0;
    }
    switch (o->type) {
    case GT_PEN:
        if (!buf)
            r = sizeof(LOGPEN);
        else if (n >= (int)sizeof(LOGPEN)) {
            LOGPEN *lp = buf;
            lp->lopnStyle = o->u.pen.style;
            lp->lopnWidth.x = o->u.pen.width;
            lp->lopnWidth.y = 0;
            lp->lopnColor = o->u.pen.color;
            r = sizeof(LOGPEN);
        }
        break;
    case GT_BRUSH:
        if (!buf)
            r = sizeof(LOGBRUSH);
        else if (n >= (int)sizeof(LOGBRUSH)) {
            LOGBRUSH *lb = buf;
            lb->lbStyle = o->u.brush.style;
            lb->lbColor = o->u.brush.syscolor >= 0 ? InfSysColor(o->u.brush.syscolor) : o->u.brush.color;
            lb->lbHatch = o->u.brush.style == BS_HATCHED ? o->u.brush.hatch : (ULONG_PTR)o->u.brush.pattern;
            r = sizeof(LOGBRUSH);
        }
        break;
    case GT_FONT:
        if (!buf)
            r = sizeof(LOGFONTA);
        else {
            r = n < (int)sizeof(LOGFONTA) ? n : (int)sizeof(LOGFONTA);
            memcpy(buf, &o->u.font.lf, r);
        }
        break;
    case GT_BITMAP: {
        BITMAP_OBJ *b = o->u.bmp;
        if (!buf) {
            r = b->dib_section ? sizeof(DIBSECTION) : sizeof(BITMAP);
            break;
        }
        if (n < (int)sizeof(BITMAP))
            break;
        BITMAP *bm = buf;
        bm->bmType = 0;
        bm->bmWidth = b->s.w;
        bm->bmHeight = b->s.h;
        bm->bmWidthBytes = ((b->s.w * b->s.bpp + 15) / 16) * 2;
        bm->bmPlanes = 1;
        bm->bmBitsPixel = b->s.bpp;
        bm->bmBits = b->dib_section ? b->user_bits : NULL;
        r = sizeof(BITMAP);
        if (b->dib_section && n >= (int)sizeof(DIBSECTION)) {
            DIBSECTION *ds = buf;
            bm->bmWidthBytes = iabs(b->s.stride);
            memset(&ds->dsBmih, 0, sizeof ds->dsBmih);
            ds->dsBmih.biSize = sizeof(BITMAPINFOHEADER);
            ds->dsBmih.biWidth = b->s.w;
            ds->dsBmih.biHeight = b->s.stride < 0 ? b->s.h : -b->s.h;
            ds->dsBmih.biPlanes = 1;
            ds->dsBmih.biBitCount = b->s.bpp;
            ds->dsBmih.biCompression = (b->s.bpp == 16 || b->s.bpp == 32) && b->s.masks[0] ? BI_BITFIELDS : BI_RGB;
            ds->dsBmih.biSizeImage = iabs(b->s.stride) * b->s.h;
            ds->dsBmih.biClrUsed = b->s.ncolors;
            ds->dsBitfields[0] = b->s.masks[0];
            ds->dsBitfields[1] = b->s.masks[1];
            ds->dsBitfields[2] = b->s.masks[2];
            ds->dshSection = b->section;
            ds->dsOffset = 0;
            r = sizeof(DIBSECTION);
        }
        break;
    }
    case GT_PALETTE:
        if (buf && n >= 2) {
            *(WORD *)buf = (WORD)o->u.pal->n;
            r = 2;
        } else if (!buf)
            r = 2;
        break;
    default:
        break;
    }
    UNLOCK();
    return r;
}

int WINAPI GetObjectW(HGDIOBJ h, int n, LPVOID buf)
{
    GOBJ *o = gdi_get(h, GT_FONT);
    if (!o)
        return GetObjectA(h, n, buf);
    if (!buf)
        return sizeof(LOGFONTW);
    LOGFONTA a;
    GetObjectA(h, sizeof a, &a);
    LOGFONTW w;
    memcpy(&w, &a, offsetof(LOGFONTA, lfFaceName));
    MultiByteToWideChar(CP_ACP, 0, a.lfFaceName, -1, w.lfFaceName, LF_FACESIZE);
    int r = n < (int)sizeof w ? n : (int)sizeof w;
    memcpy(buf, &w, r);
    return r;
}

