/* Text output and measurement: TextOut, ExtTextOut (opaque/clipped
 * rectangles, per-character advances), alignment, current-position update,
 * character and break extra, underline and strike-out. Glyphs are drawn
 * straight into the DC's surface through its effective clip region. */
#include "gdi.h"

static FONTFACE *dc_face(DC *dc)
{
    GOBJ *o = gdi_get(dc->font, GT_FONT);
    if (!o)
        return font_system;
    FONTFACE *f = font_face_for(o);
    return f ? f : font_system;
}

/* device-unit length to logical */
static int dx_to_lx(DC *dc, int len)
{
    if (dc->mapmode == MM_TEXT)
        return len;
    return MulDiv(len, dc->wndext.cx, dc->vpext.cx ? dc->vpext.cx : 1);
}
static int dy_to_ly(DC *dc, int len)
{
    if (dc->mapmode == MM_TEXT)
        return len;
    return iabs(MulDiv(len, dc->wndext.cy, dc->vpext.cy ? dc->vpext.cy : 1));
}

/* advance of each character in device units; returns the total */
static int text_advances(DC *dc, FONTFACE *f, const u8 *s, int n, const INT *dx, int *adv)
{
    int total = 0, breaks = 0, brk_rem = 0, brk_each = 0;
    if (!dx && dc->breakextra && dc->breakcount > 0) {
        brk_each = dc->breakextra / dc->breakcount;
        brk_rem = dc->breakextra % dc->breakcount;
    }
    for (int i = 0; i < n; i++) {
        int a;
        if (dx)
            a = lx_to_dx(dc, dx[i]);
        else {
            a = font_char_width(f, s[i]) + lx_to_dx(dc, dc->charextra);
            if (s[i] == ' ' && (brk_each || brk_rem)) {
                a += brk_each + (breaks < brk_rem ? 1 : 0);
                breaks++;
            }
        }
        if (adv)
            adv[i] = a;
        total += a;
    }
    return total;
}

/* draw one glyph's set bits, clipped to rectangle c (surface coordinates) */
static void blit_glyph(SURF *s, FONTFACE *f, u8 ch, int gx, int gy, const RECT *c, u32 pix)
{
    const u32 *g = font_glyph(f, ch);
    int y0 = imax(gy, c->top), y1 = imin(gy + f->height, c->bottom);
    int W = f->words;
    if (y0 >= y1 || gx >= c->right || gx + 32 * W <= c->left)
        return;
    for (int k = 0; k < W; k++) {
        int bx = gx + 32 * k;
        if (bx >= c->right || bx + 32 <= c->left)
            continue;
        u32 colmask = 0xFFFFFFFFu;
        if (c->left > bx)
            colmask &= 0xFFFFFFFFu >> (c->left - bx);
        if (c->right < bx + 32) {
            int keep = c->right - bx;
            colmask &= keep <= 0 ? 0 : ~(0xFFFFFFFFu >> keep);
        }
        for (int y = y0; y < y1; y++) {
            u32 bits = g[(y - gy) * W + k] & colmask;
            if (!bits)
                continue;
            if (s->bpp == 32) {
                u32 *row = (u32 *)(s->bits + y * s->stride) + bx;
                while (bits) {
                    int b = __builtin_clz(bits);
                    row[b] = pix;
                    bits &= ~(0x80000000u >> b);
                }
            } else {
                while (bits) {
                    int b = __builtin_clz(bits);
                    surf_put(s, bx + b, y, pix);
                    bits &= ~(0x80000000u >> b);
                }
            }
        }
    }
}

static void fill_clipped(DC *dc, const RECT *r, const RECT *limit, u32 pix)
{
    RECT a = *r;
    if (limit && !IntersectRect(&a, &a, limit))
        return;
    dc_fill_rect(dc, &a, 0, pix, R2_COPYPEN);
}

static BOOL text_out(HDC h, int x, int y, UINT opts, const RECT *lprc, const u8 *str, int n, const INT *dx)
{
    LOCK();
    DC *dc = dc_get(h);
    if (!dc || !dc->surf) {
        UNLOCK();
        return dc != NULL;
    }
    if (n < 0)
        n = 0;
    dc_update_clip(dc);
    SURF *s = dc->surf;
    FONTFACE *f = dc_face(dc);
    int *adv = NULL, small[256];
    adv = n <= 256 ? small : InfSharedAlloc(n * sizeof(int));
    if (!adv) {
        UNLOCK();
        return FALSE;
    }
    int width = text_advances(dc, f, str, n, dx, adv);

    POINT p = { x, y };
    if (dc->align & TA_UPDATECP)
        p = dc->cur;
    lp_to_dp(dc, &p);
    int sx = p.x + dc->origin.x, sy = p.y + dc->origin.y;
    switch (dc->align & (TA_LEFT | TA_RIGHT | TA_CENTER)) {
    case TA_RIGHT: sx -= width; break;
    case TA_CENTER: sx -= width / 2; break;
    }
    switch (dc->align & (TA_TOP | TA_BOTTOM | TA_BASELINE)) {
    case TA_BOTTOM: sy -= f->height; break;
    case TA_BASELINE: sy -= f->ascent; break;
    }

    RECT rc, *limit = NULL;
    if (lprc && (opts & (ETO_OPAQUE | ETO_CLIPPED))) {
        POINT a = { lprc->left, lprc->top }, b = { lprc->right, lprc->bottom };
        lp_to_dp(dc, &a);
        lp_to_dp(dc, &b);
        rc.left = imin(a.x, b.x) + dc->origin.x;
        rc.right = imax(a.x, b.x) + dc->origin.x;
        rc.top = imin(a.y, b.y) + dc->origin.y;
        rc.bottom = imax(a.y, b.y) + dc->origin.y;
        if (opts & ETO_OPAQUE)
            fill_clipped(dc, &rc, NULL, color_to_pixel(dc, s, dc->bk));
        if (opts & ETO_CLIPPED)
            limit = &rc;
    }
    RECT box = { sx, sy, sx + width, sy + f->height };
    if (dc->bkmode == OPAQUE && n > 0 && !((opts & ETO_OPAQUE) && lprc))
        fill_clipped(dc, &box, limit, color_to_pixel(dc, s, dc->bk));

    u32 pix = color_to_pixel(dc, s, dc->text);
    RGN *clip = dc->eff;
    /* glyphs may overhang their advance (italic, bold) */
    RECT ink = { sx, sy, sx + width + 32, sy + f->height };
    for (int k = 0; k < clip->n && n > 0; k++) {
        RECT c;
        if (!IntersectRect(&c, &clip->r[k], &ink))
            continue;
        if (limit && !IntersectRect(&c, &c, limit))
            continue;
        int gx = sx;
        for (int i = 0; i < n; i++) {
            if (gx >= c.right)
                break;
            if (gx + 32 > c.left && str[i] != ' ')
                blit_glyph(s, f, str[i], gx, sy, &c, pix);
            gx += adv[i];
        }
    }
    if (f->underline || f->strike) {
        int thick = f->height >= 24 ? 2 : 1;
        if (f->underline) {
            RECT u = { sx, sy + f->ascent + 1, sx + width, sy + f->ascent + 1 + thick };
            if (u.bottom > sy + f->height) OffsetRect(&u, 0, sy + f->height - u.bottom);
            fill_clipped(dc, &u, limit, pix);
        }
        if (f->strike) {
            int yy = sy + f->ascent - f->ascent / 3;
            RECT u = { sx, yy, sx + width, yy + thick };
            fill_clipped(dc, &u, limit, pix);
        }
    }
    surf_mark_dirty(s, ink.left, ink.top, ink.right, ink.bottom);
    if (dc->align & TA_UPDATECP) {
        int lw = dx_to_lx(dc, width);
        switch (dc->align & (TA_LEFT | TA_RIGHT | TA_CENTER)) {
        case TA_LEFT: dc->cur.x += lw; break;
        case TA_RIGHT: dc->cur.x -= lw; break;
        }
    }
    if (adv != small)
        InfSharedFree(adv);
    UNLOCK();
    return TRUE;
}

/* ------------------------------------------------------------------ wide helpers */
static u8 *w2a(LPCWSTR w, int n, u8 *small, int cap)
{
    u8 *out = n <= cap ? small : HeapAlloc(GetProcessHeap(), 0, n + 1);
    if (!out)
        return NULL;
    for (int i = 0; i < n; i++) {
        WCHAR c = w[i];
        if (c < 256)
            out[i] = (u8)c;
        else {
            char b[4];
            BOOL used = FALSE;
            int k = WideCharToMultiByte(CP_ACP, 0, &c, 1, b, sizeof b, "?", &used);
            out[i] = k > 0 ? (u8)b[0] : '?';
        }
    }
    return out;
}
#define W2A_FREE(p, small) do { if ((p) != (small)) HeapFree(GetProcessHeap(), 0, (p)); } while (0)

static int wlen(LPCWSTR w)
{
    int n = 0;
    while (w[n])
        n++;
    return n;
}

/* ------------------------------------------------------------------ output */
BOOL WINAPI ExtTextOutA(HDC h, int x, int y, UINT opts, const RECT *rc, LPCSTR s, UINT n, const INT *dx)
{
    if (!s)
        n = 0;
    return text_out(h, x, y, opts, rc, (const u8 *)s, (int)n, dx);
}

BOOL WINAPI ExtTextOutW(HDC h, int x, int y, UINT opts, const RECT *rc, LPCWSTR s, UINT n, const INT *dx)
{
    u8 small[512];
    if (!s)
        n = 0;
    u8 *a = w2a(s, n, small, sizeof small);
    if (!a)
        return FALSE;
    BOOL r = text_out(h, x, y, opts, rc, a, (int)n, dx);
    W2A_FREE(a, small);
    return r;
}

BOOL WINAPI TextOutA(HDC h, int x, int y, LPCSTR s, int n) { return ExtTextOutA(h, x, y, 0, NULL, s, n, NULL); }
BOOL WINAPI TextOutW(HDC h, int x, int y, LPCWSTR s, int n) { return ExtTextOutW(h, x, y, 0, NULL, s, n, NULL); }

BOOL WINAPI PolyTextOutA(HDC h, const POLYTEXTA *pt, int n)
{
    for (int i = 0; i < n; i++)
        if (!ExtTextOutA(h, pt[i].x, pt[i].y, pt[i].uiFlags, &pt[i].rcl, pt[i].lpstr, pt[i].n, pt[i].pdx))
            return FALSE;
    return TRUE;
}

BOOL WINAPI PolyTextOutW(HDC h, const POLYTEXTW *pt, int n)
{
    for (int i = 0; i < n; i++)
        if (!ExtTextOutW(h, pt[i].x, pt[i].y, pt[i].uiFlags, &pt[i].rcl, pt[i].lpstr, pt[i].n, pt[i].pdx))
            return FALSE;
    return TRUE;
}

void WINAPI InfDrawGlyphs(HDC h, int x, int y, const char *s, int n)
{
    text_out(h, x, y, 0, NULL, (const u8 *)s, n, NULL);
}

/* ------------------------------------------------------------------ measurement */
static BOOL extent_ex(HDC h, const u8 *s, int n, int maxext, LPINT fit, LPINT dxs, LPSIZE sz)
{
    LOCK();
    DC *dc = dc_get(h);
    if (!dc || !sz) {
        UNLOCK();
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    FONTFACE *f = dc_face(dc);
    int total = 0, nfit = 0;
    int maxdev = maxext >= 0 ? lx_to_dx(dc, maxext) : 0x7FFFFFFF;
    for (int i = 0; i < n; i++) {
        int a;
        text_advances(dc, f, s + i, 1, NULL, &a);
        total += a;
        if (total <= maxdev) {
            nfit++;
            if (dxs)
                dxs[i] = dx_to_lx(dc, total);
        }
    }
    if (dc->breakextra && dc->breakcount > 0) {
        /* breaks were spread by text_advances only when measured together */
        total = text_advances(dc, f, s, n, NULL, NULL);
    }
    if (fit)
        *fit = nfit;
    sz->cx = dx_to_lx(dc, total);
    sz->cy = dy_to_ly(dc, f->height);
    UNLOCK();
    return TRUE;
}

BOOL WINAPI GetTextExtentPoint32A(HDC h, LPCSTR s, int n, LPSIZE sz)
{
    return extent_ex(h, (const u8 *)s, s ? n : 0, -1, NULL, NULL, sz);
}
BOOL WINAPI GetTextExtentPointA(HDC h, LPCSTR s, int n, LPSIZE sz) { return GetTextExtentPoint32A(h, s, n, sz); }

BOOL WINAPI GetTextExtentPoint32W(HDC h, LPCWSTR s, int n, LPSIZE sz)
{
    u8 small[512];
    if (!s)
        n = 0;
    u8 *a = w2a(s, n, small, sizeof small);
    if (!a)
        return FALSE;
    BOOL r = extent_ex(h, a, n, -1, NULL, NULL, sz);
    W2A_FREE(a, small);
    return r;
}
BOOL WINAPI GetTextExtentPointW(HDC h, LPCWSTR s, int n, LPSIZE sz) { return GetTextExtentPoint32W(h, s, n, sz); }

BOOL WINAPI GetTextExtentExPointA(HDC h, LPCSTR s, int n, int maxext, LPINT fit, LPINT dx, LPSIZE sz)
{
    return extent_ex(h, (const u8 *)s, s ? n : 0, fit ? maxext : -1, fit, dx, sz);
}

BOOL WINAPI GetTextExtentExPointW(HDC h, LPCWSTR s, int n, int maxext, LPINT fit, LPINT dx, LPSIZE sz)
{
    u8 small[512];
    if (!s)
        n = 0;
    u8 *a = w2a(s, n, small, sizeof small);
    if (!a)
        return FALSE;
    BOOL r = extent_ex(h, a, n, fit ? maxext : -1, fit, dx, sz);
    W2A_FREE(a, small);
    return r;
}

/* 16-bit style: returns MAKELONG(cx, cy) */
DWORD WINAPI GetTextExtent(HDC h, LPCSTR s, int n)
{
    SIZE sz;
    if (!GetTextExtentPoint32A(h, s, n, &sz))
        return 0;
    return MAKELONG(sz.cx, sz.cy);
}

DWORD WINAPI GetCharacterPlacementW(HDC h, LPCWSTR s, int n, int max, LPGCP_RESULTSW r, DWORD fl)
{
    SIZE sz;
    if (!GetTextExtentPoint32W(h, s, n, &sz))
        return 0;
    if (r) {
        if (r->lpDx) {
            u8 small[512];
            u8 *a = w2a(s, n, small, sizeof small);
            LOCK();
            DC *dc = dc_get(h);
            if (dc && a) {
                FONTFACE *f = dc_face(dc);
                for (int i = 0; i < n && i < (int)r->nGlyphs; i++) {
                    int adv;
                    text_advances(dc, f, a + i, 1, NULL, &adv);
                    r->lpDx[i] = dx_to_lx(dc, adv);
                }
            }
            UNLOCK();
            if (a)
                W2A_FREE(a, small);
        }
        if (r->lpGlyphs)
            for (int i = 0; i < n && i < (int)r->nGlyphs; i++)
                r->lpGlyphs[i] = s[i];
        r->nGlyphs = n;
        r->nMaxFit = n;
    }
    return MAKELONG(sz.cx, sz.cy);
}

BOOL WINAPI GetCharWidthFloatA(HDC h, UINT a, UINT b, PFLOAT out)
{
    for (UINT c = a; c <= b; c++) {
        INT w;
        if (!GetCharWidthA(h, c, c, &w))
            return FALSE;
        out[c - a] = (FLOAT)w;
    }
    return TRUE;
}

BOOL WINAPI GetAspectRatioFilterEx(HDC h, LPSIZE s)
{
    if (s)
        s->cx = s->cy = 0;
    return TRUE;
}

