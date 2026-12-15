/* Image lists. Every list keeps its images side by side in one 32-bit DIB
 * section (so any source depth keeps its colours) and a 1-bit DIB section
 * mask where a set bit means transparent; transparent image pixels are kept
 * black so the pair also works for applications that blit it themselves.
 * Drawing composes the image into a scratch 32-bit bitmap - background,
 * mask, selection/focus blend, overlay - and copies that out in one blit. */
#include "cc.h"

#define IL_MAGIC 0x4C494D49u    /* 'IMIL' */
#define MAX_OVERLAY 15

struct _IMAGELIST {
    DWORD magic;
    int cx, cy;
    int count, alloc, grow;
    UINT flags;
    HBITMAP bmp;
    DWORD *bits;        /* top-down, alloc*cx wide */
    HBITMAP mask;
    BYTE *mbits;        /* top-down, 1 = transparent */
    int mstride;
    COLORREF bk;
    int overlay[MAX_OVERLAY];
};

static IMAGELIST *il_get(HIMAGELIST h)
{
    IMAGELIST *il = (IMAGELIST *)h;
    if (!il || IsBadReadPtr(il, sizeof *il) || il->magic != IL_MAGIC)
        return NULL;
    return il;
}

static HBITMAP make_dib(int w, int h, int bpp, void **bits)
{
    struct {
        BITMAPINFOHEADER h;
        RGBQUAD pal[2];
    } bi;
    memset(&bi, 0, sizeof bi);
    bi.h.biSize = sizeof bi.h;
    bi.h.biWidth = w > 0 ? w : 1;
    bi.h.biHeight = -(h > 0 ? h : 1);
    bi.h.biPlanes = 1;
    bi.h.biBitCount = bpp;
    if (bpp == 1) {
        bi.h.biClrUsed = 2;
        bi.pal[1].rgbRed = bi.pal[1].rgbGreen = bi.pal[1].rgbBlue = 255;
    }
    HDC dc = GetDC(NULL);
    HBITMAP b = CreateDIBSection(dc, (BITMAPINFO *)&bi, DIB_RGB_COLORS, bits, NULL, 0);
    ReleaseDC(NULL, dc);
    return b;
}

static BOOL il_reserve(IMAGELIST *il, int n)
{
    if (n <= il->alloc && il->bmp)
        return TRUE;
    int na = il->alloc;
    while (na < n)
        na += il->grow;
    if (na < 1)
        na = 1;
    void *nb, *nm;
    HBITMAP b = make_dib(na * il->cx, il->cy, 32, &nb);
    HBITMAP m = make_dib(na * il->cx, il->cy, 1, &nm);
    if (!b || !m || !nb || !nm) {
        if (b)
            DeleteObject(b);
        if (m)
            DeleteObject(m);
        return FALSE;
    }
    int nstride = ((na * il->cx + 31) / 32) * 4;
    memset(nm, 0xFF, nstride * il->cy);
    memset(nb, 0, na * il->cx * il->cy * 4);
    if (il->bmp) {
        int ow = il->alloc * il->cx;
        for (int y = 0; y < il->cy; y++) {
            memcpy((DWORD *)nb + y * na * il->cx, il->bits + y * ow, ow * 4);
            for (int x = 0; x < ow; x++) {
                BOOL t = (il->mbits[y * il->mstride + (x >> 3)] >> (7 - (x & 7))) & 1;
                if (!t)
                    ((BYTE *)nm)[y * nstride + (x >> 3)] &= ~(0x80 >> (x & 7));
            }
        }
        DeleteObject(il->bmp);
        DeleteObject(il->mask);
    }
    il->bmp = b;
    il->bits = nb;
    il->mask = m;
    il->mbits = nm;
    il->mstride = nstride;
    il->alloc = na;
    return TRUE;
}

static inline DWORD *px(IMAGELIST *il, int i, int x, int y) { return il->bits + y * il->alloc * il->cx + i * il->cx + x; }

static inline BOOL mask_get(IMAGELIST *il, int i, int x, int y)
{
    int X = i * il->cx + x;
    return (il->mbits[y * il->mstride + (X >> 3)] >> (7 - (X & 7))) & 1;
}

static inline void mask_set(IMAGELIST *il, int i, int x, int y, BOOL transparent)
{
    int X = i * il->cx + x;
    BYTE *b = &il->mbits[y * il->mstride + (X >> 3)];
    if (transparent)
        *b |= 0x80 >> (X & 7);
    else
        *b &= ~(0x80 >> (X & 7));
}

HIMAGELIST WINAPI ImageList_Create(int cx, int cy, UINT flags, int initial, int grow)
{
    if (cx <= 0 || cy <= 0)
        return NULL;
    IMAGELIST *il = CC_ALLOC(sizeof *il);
    if (!il)
        return NULL;
    il->magic = IL_MAGIC;
    il->cx = cx;
    il->cy = cy;
    il->flags = flags;
    il->grow = grow > 0 ? grow : 4;
    il->bk = CLR_NONE;
    for (int i = 0; i < MAX_OVERLAY; i++)
        il->overlay[i] = -1;
    if (!il_reserve(il, initial > 0 ? initial : 1)) {
        CC_FREE(il);
        return NULL;
    }
    return (HIMAGELIST)il;
}

BOOL WINAPI ImageList_Destroy(HIMAGELIST h)
{
    IMAGELIST *il = il_get(h);
    if (!il)
        return FALSE;
    il->magic = 0;
    DeleteObject(il->bmp);
    DeleteObject(il->mask);
    CC_FREE(il);
    return TRUE;
}

int WINAPI ImageList_GetImageCount(HIMAGELIST h)
{
    IMAGELIST *il = il_get(h);
    return il ? il->count : 0;
}

BOOL WINAPI ImageList_SetImageCount(HIMAGELIST h, UINT n)
{
    IMAGELIST *il = il_get(h);
    if (!il || !il_reserve(il, n))
        return FALSE;
    for (int i = il->count; i < (int)n; i++)
        for (int y = 0; y < il->cy; y++)
            for (int x = 0; x < il->cx; x++) {
                *px(il, i, x, y) = 0;
                mask_set(il, i, x, y, TRUE);
            }
    il->count = n;
    return TRUE;
}

BOOL WINAPI ImageList_GetIconSize(HIMAGELIST h, int *cx, int *cy)
{
    IMAGELIST *il = il_get(h);
    if (!il || !cx || !cy)
        return FALSE;
    *cx = il->cx;
    *cy = il->cy;
    return TRUE;
}

BOOL WINAPI ImageList_SetIconSize(HIMAGELIST h, int cx, int cy)
{
    IMAGELIST *il = il_get(h);
    if (!il || cx <= 0 || cy <= 0)
        return FALSE;
    DeleteObject(il->bmp);
    DeleteObject(il->mask);
    il->bmp = il->mask = NULL;
    il->cx = cx;
    il->cy = cy;
    il->count = 0;
    il->alloc = 0;
    return il_reserve(il, il->grow);
}

COLORREF WINAPI ImageList_SetBkColor(HIMAGELIST h, COLORREF c)
{
    IMAGELIST *il = il_get(h);
    if (!il)
        return CLR_NONE;
    COLORREF o = il->bk;
    il->bk = c;
    return o;
}

COLORREF WINAPI ImageList_GetBkColor(HIMAGELIST h)
{
    IMAGELIST *il = il_get(h);
    return il ? il->bk : CLR_NONE;
}

BOOL WINAPI ImageList_SetOverlayImage(HIMAGELIST h, int image, int ov)
{
    IMAGELIST *il = il_get(h);
    if (!il || ov < 1 || ov > MAX_OVERLAY || image < -1 || image >= il->count)
        return FALSE;
    il->overlay[ov - 1] = image;
    return TRUE;
}

/* read a bitmap as 32-bit top-down pixels (0x00RRGGBB) */
static DWORD *read_bitmap(HBITMAP b, int *w, int *h, int *bpp)
{
    BITMAP bm;
    if (!b || !GetObjectA(b, sizeof bm, &bm))
        return NULL;
    *w = bm.bmWidth;
    *h = bm.bmHeight;
    if (bpp)
        *bpp = bm.bmBitsPixel * bm.bmPlanes;
    DWORD *p = CC_ALLOC(bm.bmWidth * bm.bmHeight * 4 + 4);
    if (!p)
        return NULL;
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = bm.bmWidth;
    bi.bmiHeader.biHeight = -bm.bmHeight;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    HDC dc = GetDC(NULL);
    int r = GetDIBits(dc, b, 0, bm.bmHeight, p, &bi, DIB_RGB_COLORS);
    ReleaseDC(NULL, dc);
    if (!r) {
        CC_FREE(p);
        return NULL;
    }
    for (int i = 0; i < bm.bmWidth * bm.bmHeight; i++)
        p[i] &= 0xFFFFFF;
    return p;
}

static COLORREF to_bgr(DWORD rgb) { return RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF); }

/* copy pixels into slot i; mask: NULL = opaque, else nonzero pixel = transparent;
 * key != CLR_NONE: pixels of that colour are transparent */
static void store(IMAGELIST *il, int i, const DWORD *img, int iw, int ox, const DWORD *msk, int mw, COLORREF key)
{
    for (int y = 0; y < il->cy; y++)
        for (int x = 0; x < il->cx; x++) {
            DWORD c = img[y * iw + ox + x];
            BOOL t = FALSE;
            if (msk)
                t = (msk[y * mw + ox + x] & 0xFFFFFF) != 0;
            else if (key != CLR_NONE)
                t = to_bgr(c) == (key & 0xFFFFFF);
            if (!(il->flags & ILC_MASK))
                t = FALSE;
            *px(il, i, x, y) = t ? 0 : c;
            mask_set(il, i, x, y, t);
        }
}

static int add_pixels(IMAGELIST *il, const DWORD *img, int w, int h, const DWORD *msk, COLORREF key)
{
    if (h < il->cy)
        return -1;
    int n = w / il->cx;
    if (n <= 0)
        return -1;
    if (!il_reserve(il, il->count + n))
        return -1;
    int first = il->count;
    for (int k = 0; k < n; k++)
        store(il, first + k, img, w, k * il->cx, msk, w, key);
    il->count += n;
    return first;
}

int WINAPI ImageList_Add(HIMAGELIST h, HBITMAP image, HBITMAP mask)
{
    IMAGELIST *il = il_get(h);
    int w, hh, mw = 0, mh = 0;
    DWORD *img;
    if (!il || !(img = read_bitmap(image, &w, &hh, NULL)))
        return -1;
    DWORD *msk = mask ? read_bitmap(mask, &mw, &mh, NULL) : NULL;
    if (msk && (mw < w || mh < il->cy)) {
        CC_FREE(msk);
        msk = NULL;
    }
    int r = add_pixels(il, img, w, hh, msk, CLR_NONE);
    CC_FREE(img);
    CC_FREE(msk);
    return r;
}

int WINAPI ImageList_AddMasked(HIMAGELIST h, HBITMAP image, COLORREF key)
{
    IMAGELIST *il = il_get(h);
    int w, hh;
    DWORD *img;
    if (!il || !(img = read_bitmap(image, &w, &hh, NULL)))
        return -1;
    if (key == CLR_DEFAULT)
        key = to_bgr(img[0]);
    int r = add_pixels(il, img, w, hh, NULL, key);
    CC_FREE(img);
    return r;
}

BOOL WINAPI ImageList_Replace(HIMAGELIST h, int i, HBITMAP image, HBITMAP mask)
{
    IMAGELIST *il = il_get(h);
    int w, hh, mw = 0, mh = 0;
    DWORD *img;
    if (!il || i < 0 || i >= il->count || !(img = read_bitmap(image, &w, &hh, NULL)))
        return FALSE;
    DWORD *msk = mask ? read_bitmap(mask, &mw, &mh, NULL) : NULL;
    if (w >= il->cx && hh >= il->cy)
        store(il, i, img, w, 0, msk && mw >= il->cx && mh >= il->cy ? msk : NULL, mw, CLR_NONE);
    CC_FREE(img);
    CC_FREE(msk);
    return TRUE;
}

/* render an icon at the list's size into pixels and a transparency mask */
static BOOL icon_pixels(HICON icon, int cx, int cy, DWORD **img, DWORD **msk)
{
    ICONINFO ii;
    if (!GetIconInfo(icon, &ii))
        return FALSE;
    void *cb, *mb;
    HBITMAP c = make_dib(cx, cy, 32, &cb), m = make_dib(cx, cy, 32, &mb);
    HDC sdc = GetDC(NULL), dst = CreateCompatibleDC(sdc), src = CreateCompatibleDC(sdc);
    BITMAP bm;
    GetObjectA(ii.hbmMask, sizeof bm, &bm);
    int iw = bm.bmWidth, ih = ii.hbmColor ? bm.bmHeight : bm.bmHeight / 2;
    SetStretchBltMode(dst, COLORONCOLOR);
    /* mask: 1 bits (white) are transparent */
    HGDIOBJ od = SelectObject(dst, m), os = SelectObject(src, ii.hbmMask);
    SetTextColor(dst, RGB(0, 0, 0));
    SetBkColor(dst, RGB(255, 255, 255));
    StretchBlt(dst, 0, 0, cx, cy, src, 0, 0, iw, ih, SRCCOPY);
    SelectObject(dst, c);
    if (ii.hbmColor) {
        SelectObject(src, ii.hbmColor);
        StretchBlt(dst, 0, 0, cx, cy, src, 0, 0, iw, ih, SRCCOPY);
    } else {
        /* monochrome icon: the lower half is the image */
        StretchBlt(dst, 0, 0, cx, cy, src, 0, ih, iw, ih, SRCCOPY);
    }
    SelectObject(src, os);
    SelectObject(dst, od);
    DeleteDC(src);
    DeleteDC(dst);
    ReleaseDC(NULL, sdc);
    *img = CC_ALLOC(cx * cy * 4);
    *msk = CC_ALLOC(cx * cy * 4);
    if (*img && *msk) {
        for (int k = 0; k < cx * cy; k++) {
            (*img)[k] = ((DWORD *)cb)[k] & 0xFFFFFF;
            (*msk)[k] = ((DWORD *)mb)[k] & 0xFFFFFF;
        }
    }
    DeleteObject(c);
    DeleteObject(m);
    DeleteObject(ii.hbmMask);
    if (ii.hbmColor)
        DeleteObject(ii.hbmColor);
    return *img && *msk;
}

int WINAPI ImageList_ReplaceIcon(HIMAGELIST h, int i, HICON icon)
{
    IMAGELIST *il = il_get(h);
    if (!il || !icon || i < -1 || i >= il->count)
        return -1;
    DWORD *img = NULL, *msk = NULL;
    if (!icon_pixels(icon, il->cx, il->cy, &img, &msk)) {
        CC_FREE(img);
        CC_FREE(msk);
        return -1;
    }
    if (i == -1) {
        if (!il_reserve(il, il->count + 1)) {
            CC_FREE(img);
            CC_FREE(msk);
            return -1;
        }
        i = il->count++;
    }
    UINT f = il->flags;
    il->flags |= ILC_MASK;      /* icons carry their own transparency */
    store(il, i, img, il->cx, 0, msk, il->cx, CLR_NONE);
    il->flags = f;
    CC_FREE(img);
    CC_FREE(msk);
    return i;
}

BOOL WINAPI ImageList_Remove(HIMAGELIST h, int i)
{
    IMAGELIST *il = il_get(h);
    if (!il || i < -1 || i >= il->count)
        return FALSE;
    if (i == -1) {
        il->count = 0;
        return TRUE;
    }
    for (int k = i; k < il->count - 1; k++)
        for (int y = 0; y < il->cy; y++)
            for (int x = 0; x < il->cx; x++) {
                *px(il, k, x, y) = *px(il, k + 1, x, y);
                mask_set(il, k, x, y, mask_get(il, k + 1, x, y));
            }
    il->count--;
    for (int k = 0; k < MAX_OVERLAY; k++)
        if (il->overlay[k] == i)
            il->overlay[k] = -1;
        else if (il->overlay[k] > i)
            il->overlay[k]--;
    return TRUE;
}

BOOL WINAPI ImageList_Copy(HIMAGELIST hd, int id, HIMAGELIST hs, int is, UINT flags)
{
    IMAGELIST *d = il_get(hd), *s = il_get(hs);
    if (!d || !s || id < 0 || id >= d->count || is < 0 || is >= s->count || d->cx != s->cx || d->cy != s->cy)
        return FALSE;
    for (int y = 0; y < d->cy; y++)
        for (int x = 0; x < d->cx; x++) {
            DWORD c = *px(s, is, x, y);
            BOOL m = mask_get(s, is, x, y);
            if (flags & ILCF_SWAP) {
                *px(s, is, x, y) = *px(d, id, x, y);
                mask_set(s, is, x, y, mask_get(d, id, x, y));
            }
            *px(d, id, x, y) = c;
            mask_set(d, id, x, y, m);
        }
    return TRUE;
}

/* ------------------------------------------------------------------ drawing */
static inline DWORD bgr_to_px(COLORREF c) { return (GetRValue(c) << 16) | (GetGValue(c) << 8) | GetBValue(c); }

static void compose(IMAGELIST *il, int i, DWORD *out, int w, int h, int ox, int oy, UINT style, DWORD fg, BOOL opaque_all)
{
    BOOL b50 = (style & ILD_BLEND50) != 0, b25 = (style & ILD_BLEND25) != 0 && !b50;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int sx = x + ox, sy = y + oy;
            if (sx < 0 || sy < 0 || sx >= il->cx || sy >= il->cy)
                continue;
            if (!opaque_all && mask_get(il, i, sx, sy))
                continue;
            DWORD c = *px(il, i, sx, sy);
            if ((b50 && ((sx + sy) & 1)) || (b25 && !(sx & 1) && !(sy & 1)))
                c = fg;
            out[y * w + x] = c;
        }
}

static BOOL draw(IMAGELIST *il, int i, HDC dc, int x, int y, int cx, int cy, int ox, int oy, COLORREF bk, COLORREF fg,
                 UINT style, DWORD rop)
{
    if (!il || i < 0 || i >= il->count || !dc)
        return FALSE;
    if (!cx)
        cx = il->cx;
    if (!cy)
        cy = il->cy;
    if (cx > il->cx - ox)
        cx = il->cx - ox;
    if (cy > il->cy - oy)
        cy = il->cy - oy;
    if (cx <= 0 || cy <= 0)
        return TRUE;
    HDC mdc = CreateCompatibleDC(dc);
    if (style & ILD_MASK) {
        HGDIOBJ o = SelectObject(mdc, il->mask);
        BitBlt(dc, x, y, cx, cy, mdc, i * il->cx + ox, oy, (style & ILD_ROP) ? rop : SRCCOPY);
        SelectObject(mdc, o);
        DeleteDC(mdc);
        return TRUE;
    }
    if (bk == CLR_DEFAULT)
        bk = il->bk;
    if (fg == CLR_DEFAULT || fg == CLR_NONE)
        fg = GetSysColor(COLOR_HIGHLIGHT);
    BOOL masked = (il->flags & ILC_MASK) != 0;
    BOOL transparent = masked && (bk == CLR_NONE || (style & ILD_TRANSPARENT));
    void *bits;
    HBITMAP tmp = make_dib(cx, cy, 32, &bits);
    if (!tmp) {
        DeleteDC(mdc);
        return FALSE;
    }
    HGDIOBJ o = SelectObject(mdc, tmp);
    DWORD *out = bits;
    if (transparent)
        BitBlt(mdc, 0, 0, cx, cy, dc, x, y, SRCCOPY);
    else {
        DWORD b = bgr_to_px(bk == CLR_NONE ? RGB(0, 0, 0) : bk);
        for (int k = 0; k < cx * cy; k++)
            out[k] = b;
    }
    compose(il, i, out, cx, cy, ox, oy, style, bgr_to_px(fg), !masked);
    int ov = (style & ILD_OVERLAYMASK) >> 8;
    if (ov >= 1 && ov <= MAX_OVERLAY && il->overlay[ov - 1] >= 0 && il->overlay[ov - 1] < il->count)
        compose(il, il->overlay[ov - 1], out, cx, cy, ox, oy, style, bgr_to_px(fg), !masked);
    BitBlt(dc, x, y, cx, cy, mdc, 0, 0, (style & ILD_ROP) ? rop : SRCCOPY);
    SelectObject(mdc, o);
    DeleteObject(tmp);
    DeleteDC(mdc);
    return TRUE;
}

BOOL WINAPI ImageList_DrawEx(HIMAGELIST h, int i, HDC dc, int x, int y, int dx, int dy, COLORREF bk, COLORREF fg,
                             UINT style)
{
    return draw(il_get(h), i, dc, x, y, dx, dy, 0, 0, bk, fg, style, SRCCOPY);
}

BOOL WINAPI ImageList_Draw(HIMAGELIST h, int i, HDC dc, int x, int y, UINT style)
{
    return draw(il_get(h), i, dc, x, y, 0, 0, 0, 0, CLR_DEFAULT, CLR_DEFAULT, style, SRCCOPY);
}

BOOL WINAPI ImageList_DrawIndirect(IMAGELISTDRAWPARAMS *p)
{
    if (!p || p->cbSize < offsetof(IMAGELISTDRAWPARAMS, dwRop))
        return FALSE;
    DWORD rop = p->cbSize >= offsetof(IMAGELISTDRAWPARAMS, dwRop) + sizeof(DWORD) ? p->dwRop : SRCCOPY;
    return draw(il_get(p->himl), p->i, p->hdcDst, p->x, p->y, p->cx, p->cy, p->xBitmap, p->yBitmap, p->rgbBk,
                p->rgbFg, p->fStyle, rop);
}

/* grey, embossed rendering for disabled toolbar buttons */
void imagelist_draw_state(HIMAGELIST h, int i, HDC dc, int x, int y, UINT style, BOOL disabled)
{
    IMAGELIST *il = il_get(h);
    if (!il || i < 0 || i >= il->count)
        return;
    if (!disabled) {
        draw(il, i, dc, x, y, 0, 0, 0, 0, CLR_NONE, CLR_DEFAULT, style | ILD_TRANSPARENT, SRCCOPY);
        return;
    }
    void *bits;
    int w = il->cx + 1, hh = il->cy + 1;
    HBITMAP tmp = make_dib(w, hh, 32, &bits);
    if (!tmp)
        return;
    HDC mdc = CreateCompatibleDC(dc);
    HGDIOBJ o = SelectObject(mdc, tmp);
    BitBlt(mdc, 0, 0, w, hh, dc, x, y, SRCCOPY);
    DWORD *out = bits, hi = bgr_to_px(GetSysColor(COLOR_3DHILIGHT)), sh = bgr_to_px(GetSysColor(COLOR_3DSHADOW));
    BOOL masked = (il->flags & ILC_MASK) != 0;
    for (int pass = 0; pass < 2; pass++)
        for (int yy = 0; yy < il->cy; yy++)
            for (int xx = 0; xx < il->cx; xx++) {
                if (masked && mask_get(il, i, xx, yy))
                    continue;
                DWORD c = *px(il, i, xx, yy);
                int lum = (((c >> 16) & 0xFF) * 30 + ((c >> 8) & 0xFF) * 59 + (c & 0xFF) * 11) / 100;
                if (lum >= 192)
                    continue;   /* light pixels vanish into the face */
                if (pass == 0)
                    out[(yy + 1) * w + xx + 1] = hi;
                else
                    out[yy * w + xx] = sh;
            }
    BitBlt(dc, x, y, w, hh, mdc, 0, 0, SRCCOPY);
    SelectObject(mdc, o);
    DeleteObject(tmp);
    DeleteDC(mdc);
}

HICON WINAPI ImageList_GetIcon(HIMAGELIST h, int i, UINT flags)
{
    IMAGELIST *il = il_get(h);
    if (!il || i < 0 || i >= il->count)
        return NULL;
    HDC sdc = GetDC(NULL);
    HBITMAP color = CreateCompatibleBitmap(sdc, il->cx, il->cy);
    HBITMAP mask = CreateBitmap(il->cx, il->cy, 1, 1, NULL);
    HDC mdc = CreateCompatibleDC(sdc);
    HGDIOBJ o = SelectObject(mdc, color);
    draw(il, i, mdc, 0, 0, 0, 0, 0, 0, RGB(0, 0, 0), CLR_DEFAULT, (flags & ~ILD_TRANSPARENT) | ILD_NORMAL, SRCCOPY);
    SelectObject(mdc, mask);
    PatBlt(mdc, 0, 0, il->cx, il->cy, BLACKNESS);
    if (il->flags & ILC_MASK)
        draw(il, i, mdc, 0, 0, 0, 0, 0, 0, CLR_DEFAULT, CLR_DEFAULT, ILD_MASK, SRCCOPY);
    SelectObject(mdc, o);
    DeleteDC(mdc);
    ReleaseDC(NULL, sdc);
    ICONINFO ii = { TRUE, 0, 0, mask, color };
    HICON r = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return r;
}

BOOL WINAPI ImageList_GetImageInfo(HIMAGELIST h, int i, IMAGEINFO *info)
{
    IMAGELIST *il = il_get(h);
    if (!il || !info || i < 0 || i >= il->count)
        return FALSE;
    info->hbmImage = il->bmp;
    info->hbmMask = (il->flags & ILC_MASK) ? il->mask : NULL;
    info->Unused1 = info->Unused2 = 0;
    SetRect(&info->rcImage, i * il->cx, 0, (i + 1) * il->cx, il->cy);
    return TRUE;
}

BOOL WINAPI ImageList_GetImageRect(HIMAGELIST h, int i, LPRECT r)
{
    IMAGELIST *il = il_get(h);
    if (!il || !r || i < 0 || i >= il->count)
        return FALSE;
    SetRect(r, i * il->cx, 0, (i + 1) * il->cx, il->cy);
    return TRUE;
}

UINT WINAPI ImageList_GetFlags(HIMAGELIST h)
{
    IMAGELIST *il = il_get(h);
    return il ? il->flags : 0;
}

BOOL WINAPI ImageList_SetFlags(HIMAGELIST h, UINT flags)
{
    IMAGELIST *il = il_get(h);
    if (!il)
        return FALSE;
    il->flags = flags;
    return TRUE;
}

HIMAGELIST WINAPI ImageList_Duplicate(HIMAGELIST h)
{
    IMAGELIST *il = il_get(h);
    if (!il)
        return NULL;
    IMAGELIST *d = (IMAGELIST *)ImageList_Create(il->cx, il->cy, il->flags, il->count ? il->count : 1, il->grow);
    if (!d)
        return NULL;
    for (int y = 0; y < il->cy; y++) {
        memcpy(d->bits + y * d->alloc * d->cx, il->bits + y * il->alloc * il->cx, il->count * il->cx * 4);
        for (int k = 0; k < il->count; k++)
            for (int x = 0; x < il->cx; x++)
                mask_set(d, k, x, y, mask_get(il, k, x, y));
    }
    d->count = il->count;
    d->bk = il->bk;
    memcpy(d->overlay, il->overlay, sizeof d->overlay);
    return (HIMAGELIST)d;
}

/* one image: the second drawn over the first, offset by (dx, dy) */
HIMAGELIST WINAPI ImageList_Merge(HIMAGELIST h1, int i1, HIMAGELIST h2, int i2, int dx, int dy)
{
    IMAGELIST *a = il_get(h1), *b = il_get(h2);
    if (!a || !b || i1 < 0 || i1 >= a->count || i2 < 0 || i2 >= b->count)
        return NULL;
    int left = CC_MIN(0, dx), top = CC_MIN(0, dy);
    int right = CC_MAX(a->cx, dx + b->cx), bottom = CC_MAX(a->cy, dy + b->cy);
    int w = right - left, hh = bottom - top;
    IMAGELIST *m = (IMAGELIST *)ImageList_Create(w, hh, ILC_MASK | ILC_COLOR32, 1, 1);
    if (!m)
        return NULL;
    m->count = 1;
    for (int y = 0; y < hh; y++)
        for (int x = 0; x < w; x++) {
            *px(m, 0, x, y) = 0;
            mask_set(m, 0, x, y, TRUE);
        }
    for (int pass = 0; pass < 2; pass++) {
        IMAGELIST *s = pass ? b : a;
        int si = pass ? i2 : i1, ox = (pass ? dx : 0) - left, oy = (pass ? dy : 0) - top;
        BOOL masked = (s->flags & ILC_MASK) != 0;
        for (int y = 0; y < s->cy; y++)
            for (int x = 0; x < s->cx; x++) {
                if (masked && mask_get(s, si, x, y))
                    continue;
                *px(m, 0, x + ox, y + oy) = *px(s, si, x, y);
                mask_set(m, 0, x + ox, y + oy, FALSE);
            }
    }
    return (HIMAGELIST)m;
}

/* ------------------------------------------------------------------ loading */
HIMAGELIST WINAPI ImageList_LoadImageA(HINSTANCE inst, LPCSTR name, int cx, int grow, COLORREF key, UINT type,
                                       UINT flags)
{
    if (type == IMAGE_BITMAP) {
        HBITMAP b = LoadImageA(inst, name, IMAGE_BITMAP, 0, 0, flags | LR_CREATEDIBSECTION);
        if (!b)
            return NULL;
        BITMAP bm;
        GetObjectA(b, sizeof bm, &bm);
        if (cx <= 0)
            cx = bm.bmHeight;
        HIMAGELIST il = ImageList_Create(cx, bm.bmHeight, (key != CLR_NONE ? ILC_MASK : 0) | ILC_COLOR32,
                                         bm.bmWidth / cx, grow);
        if (il) {
            if (key != CLR_NONE)
                ImageList_AddMasked(il, b, key);
            else
                ImageList_Add(il, b, NULL);
        }
        DeleteObject(b);
        return il;
    }
    if (type == IMAGE_ICON || type == IMAGE_CURSOR) {
        HICON ic = LoadImageA(inst, name, type, cx, cx, flags);
        if (!ic)
            return NULL;
        if (cx <= 0) {
            ICONINFO ii;
            BITMAP bm;
            cx = 32;
            if (GetIconInfo(ic, &ii)) {
                GetObjectA(ii.hbmMask, sizeof bm, &bm);
                cx = bm.bmWidth;
                DeleteObject(ii.hbmMask);
                if (ii.hbmColor)
                    DeleteObject(ii.hbmColor);
            }
        }
        HIMAGELIST il = ImageList_Create(cx, cx, ILC_MASK | ILC_COLOR32, 1, grow);
        if (il)
            ImageList_ReplaceIcon(il, -1, ic);
        DestroyIcon(ic);
        return il;
    }
    return NULL;
}

HIMAGELIST WINAPI ImageList_LoadImageW(HINSTANCE inst, LPCWSTR name, int cx, int grow, COLORREF key, UINT type,
                                       UINT flags)
{
    if (IS_INTRESOURCE(name))
        return ImageList_LoadImageA(inst, (LPCSTR)name, cx, grow, key, type, flags);
    char a[MAX_PATH];
    cc_w2a(name, a, sizeof a);
    return ImageList_LoadImageA(inst, a, cx, grow, key, type, flags);
}

/* image lists in streams are not supported: nothing is read or written */
HIMAGELIST WINAPI ImageList_Read(LPSTREAM s) { return NULL; }
BOOL WINAPI ImageList_Write(HIMAGELIST h, LPSTREAM s) { return FALSE; }

/* ------------------------------------------------------------------ dragging */
static struct {
    HIMAGELIST il;      /* private copy of the dragged image (merged with the cursor image) */
    POINT hot;          /* hot spot within it */
    HWND lock;
    POINT pos;          /* hot spot position, window coordinates of lock */
    BOOL shown;
    HBITMAP under;      /* what the image covers */
    RECT underrc;
    HIMAGELIST cursor_il;
    int cursor_i;
    POINT cursor_hot;
} drag;

static HDC drag_dc(HWND h) { return h ? GetDCEx(h, NULL, DCX_WINDOW | DCX_CACHE | DCX_LOCKWINDOWUPDATE) : GetDC(NULL); }

static void drag_hide(void)
{
    if (!drag.shown)
        return;
    HDC dc = drag_dc(drag.lock);
    HDC mdc = CreateCompatibleDC(dc);
    HGDIOBJ o = SelectObject(mdc, drag.under);
    BitBlt(dc, drag.underrc.left, drag.underrc.top, drag.underrc.right - drag.underrc.left,
           drag.underrc.bottom - drag.underrc.top, mdc, 0, 0, SRCCOPY);
    SelectObject(mdc, o);
    DeleteDC(mdc);
    ReleaseDC(drag.lock, dc);
    drag.shown = FALSE;
}

static void drag_show(void)
{
    IMAGELIST *il = il_get(drag.il);
    if (!il || drag.shown)
        return;
    HDC dc = drag_dc(drag.lock);
    int x = drag.pos.x - drag.hot.x, y = drag.pos.y - drag.hot.y;
    SetRect(&drag.underrc, x, y, x + il->cx, y + il->cy);
    if (!drag.under)
        drag.under = CreateCompatibleBitmap(dc, il->cx, il->cy);
    HDC mdc = CreateCompatibleDC(dc);
    HGDIOBJ o = SelectObject(mdc, drag.under);
    BitBlt(mdc, 0, 0, il->cx, il->cy, dc, x, y, SRCCOPY);
    SelectObject(mdc, o);
    DeleteDC(mdc);
    draw(il, 0, dc, x, y, 0, 0, 0, 0, CLR_NONE, CLR_DEFAULT, ILD_TRANSPARENT, SRCCOPY);
    ReleaseDC(drag.lock, dc);
    drag.shown = TRUE;
}

BOOL WINAPI ImageList_BeginDrag(HIMAGELIST h, int i, int dx, int dy)
{
    IMAGELIST *il = il_get(h);
    if (!il || i < 0 || i >= il->count)
        return FALSE;
    ImageList_EndDrag();
    IMAGELIST *c = (IMAGELIST *)ImageList_Create(il->cx, il->cy, il->flags | ILC_MASK, 1, 1);
    if (!c)
        return FALSE;
    c->count = 1;
    for (int y = 0; y < il->cy; y++)
        for (int x = 0; x < il->cx; x++) {
            *px(c, 0, x, y) = *px(il, i, x, y);
            mask_set(c, 0, x, y, (il->flags & ILC_MASK) ? mask_get(il, i, x, y) : FALSE);
        }
    drag.il = (HIMAGELIST)c;
    drag.hot.x = dx;
    drag.hot.y = dy;
    return TRUE;
}

BOOL WINAPI ImageList_DragEnter(HWND lock, int x, int y)
{
    if (!drag.il)
        return FALSE;
    drag_hide();
    drag.lock = lock;
    drag.pos.x = x;
    drag.pos.y = y;
    drag_show();
    return TRUE;
}

BOOL WINAPI ImageList_DragMove(int x, int y)
{
    if (!drag.il)
        return FALSE;
    if (drag.shown) {
        drag_hide();
        drag.pos.x = x;
        drag.pos.y = y;
        drag_show();
    } else {
        drag.pos.x = x;
        drag.pos.y = y;
    }
    return TRUE;
}

BOOL WINAPI ImageList_DragShowNolock(BOOL show)
{
    if (!drag.il)
        return FALSE;
    if (show)
        drag_show();
    else
        drag_hide();
    return TRUE;
}

BOOL WINAPI ImageList_DragLeave(HWND lock)
{
    drag_hide();
    drag.lock = NULL;
    return TRUE;
}

void WINAPI ImageList_EndDrag(void)
{
    drag_hide();
    if (drag.il)
        ImageList_Destroy(drag.il);
    if (drag.under)
        DeleteObject(drag.under);
    drag.il = NULL;
    drag.under = NULL;
    drag.lock = NULL;
}

BOOL WINAPI ImageList_SetDragCursorImage(HIMAGELIST h, int i, int dx, int dy)
{
    if (!drag.il)
        return FALSE;
    /* the cursor image is merged into the drag image, offset from its hot spot */
    HIMAGELIST m = ImageList_Merge(drag.il, 0, h, i, dx, dy);
    if (!m)
        return FALSE;
    BOOL was = drag.shown;
    drag_hide();
    ImageList_Destroy(drag.il);
    if (drag.under)
        DeleteObject(drag.under);
    drag.under = NULL;
    drag.il = m;
    if (dx < 0)
        drag.hot.x -= dx;
    if (dy < 0)
        drag.hot.y -= dy;
    if (was)
        drag_show();
    return TRUE;
}

HIMAGELIST WINAPI ImageList_GetDragImage(POINT *pt, POINT *hot)
{
    if (!drag.il)
        return NULL;
    if (pt)
        *pt = drag.pos;
    if (hot)
        *hot = drag.hot;
    return drag.il;
}

/* exported for applications that call it rather than the header macro */
#undef ImageList_AddIcon
int WINAPI ImageList_AddIcon(HIMAGELIST h, HICON icon) { return ImageList_ReplaceIcon(h, -1, icon); }

/* filters were never implemented by the original either */
BOOL WINAPI ImageList_SetFilter(HIMAGELIST h, int i, DWORD filter) { return FALSE; }
