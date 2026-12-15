/*
 * DrawDib: draws any DIB the built-in decoders understand (compressed or
 * not) to a DC, stretching with a nearest-neighbour scaler of our own and
 * handing GDI a top-down 32-bit DIB (its fast path). With a palette display
 * DrawDibRealize selects a palette built from the DIB's colours.
 */
#include "vfwint.h"

#define DD_MAGIC 0x42445244u       /* "DRDB" */

typedef struct {
    DWORD magic;
    vcodec *c;
    vc_fmt in;
    DWORD in_comp;
    BOOL begun;
    int dx, dy, sdx, sdy;       /* from DrawDibBegin */
    UINT flags;
    vu32 *scratch;
    int scratch_size;
    vu32 *pic;                  /* 32-bit picture (for 8-bit canonical decoders) */
    HPALETTE pal, own_pal;
    DWORD frames, draw_ms;      /* DrawDibTime */
    int last_x, last_y, last_dx, last_dy, last_sx, last_sy, last_sdx, last_sdy;
} DDRAW;

static DDRAW *dd_get(HDRAWDIB h)
{
    DDRAW *d = (DDRAW *)h;
    if (!d || IsBadReadPtr(d, sizeof *d) || d->magic != DD_MAGIC)
        return NULL;
    return d;
}

/* ------------------------------------------------------------------ the blitter */
void vfw_blit(HDC hdc, int x, int y, int dx, int dy, const vfw_picture *p, int sx, int sy, int sdx, int sdy,
              vu32 **scratch, int *scratch_size)
{
    if (dx <= 0 || dy <= 0 || sdx <= 0 || sdy <= 0)
        return;
    if (sx < 0) sx = 0;
    if (sy < 0) sy = 0;
    if (sx + sdx > p->w) sdx = p->w - sx;
    if (sy + sdy > p->h) sdy = p->h - sy;
    if (sdx <= 0 || sdy <= 0)
        return;
    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof bmi);
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    if (dx == sdx && dy == sdy && sx == 0 && sdx == p->w && p->stride == p->w * 4) {
        bmi.bmiHeader.biWidth = p->w;
        bmi.bmiHeader.biHeight = -dy;
        SetDIBitsToDevice(hdc, x, y, dx, dy, 0, 0, 0, dy, p->bits + (size_t)sy * p->stride, &bmi, DIB_RGB_COLORS);
        return;
    }
    int need = dx * dy;
    if (*scratch_size < need) {
        vfw_free(*scratch);
        *scratch = vfw_alloc((size_t)need * 4 + dx * 4);
        *scratch_size = *scratch ? need : 0;
        if (!*scratch)
            return;
    }
    vu32 *out = *scratch;
    int *xmap = (int *)(out + need);
    for (int i = 0; i < dx; i++)
        xmap[i] = sx + (int)((long long)i * sdx / dx);
    int prev = -1;
    for (int j = 0; j < dy; j++) {
        int yy = sy + (int)((long long)j * sdy / dy);
        vu32 *o = out + (size_t)j * dx;
        if (yy == prev) {
            memcpy(o, o - dx, dx * 4);
            continue;
        }
        const vu32 *s = (const vu32 *)(p->bits + (size_t)yy * p->stride);
        for (int i = 0; i < dx; i++)
            o[i] = s[xmap[i]];
        prev = yy;
    }
    bmi.bmiHeader.biWidth = dx;
    bmi.bmiHeader.biHeight = -dy;
    SetDIBitsToDevice(hdc, x, y, dx, dy, 0, 0, 0, dy, out, &bmi, DIB_RGB_COLORS);
}

/* ------------------------------------------------------------------ API */
BOOL WINAPI DrawDibInit(void) { return TRUE; }

HDRAWDIB WINAPI DrawDibOpen(void)
{
    DDRAW *d = vfw_alloc(sizeof *d);
    if (!d)
        return NULL;
    d->magic = DD_MAGIC;
    return (HDRAWDIB)d;
}

BOOL WINAPI DrawDibEnd(HDRAWDIB hdd)
{
    DDRAW *d = dd_get(hdd);
    if (!d)
        return FALSE;
    if (d->c)
        vc_close(d->c);
    d->c = NULL;
    d->begun = FALSE;
    vfw_free(d->pic);
    d->pic = NULL;
    return TRUE;
}

BOOL WINAPI DrawDibClose(HDRAWDIB hdd)
{
    DDRAW *d = dd_get(hdd);
    if (!d)
        return FALSE;
    DrawDibEnd(hdd);
    vfw_free(d->scratch);
    if (d->own_pal)
        DeleteObject(d->own_pal);
    d->magic = 0;
    vfw_free(d);
    return TRUE;
}

static BOOL same(DDRAW *d, const BITMAPINFOHEADER *bi)
{
    return d->c && d->in.width == bi->biWidth && d->in.height == bi->biHeight && d->in.bpp == bi->biBitCount &&
           d->in_comp == bi->biCompression;
}

BOOL WINAPI DrawDibBegin(HDRAWDIB hdd, HDC hdc, int dxDst, int dyDst, LPBITMAPINFOHEADER lpbi, int dxSrc, int dySrc,
                         UINT wFlags)
{
    DDRAW *d = dd_get(hdd);
    if (!d || !lpbi)
        return FALSE;
    if (!same(d, lpbi)) {
        if (d->c)
            vc_close(d->c);
        vfw_fmt(&d->in, lpbi);
        d->in_comp = lpbi->biCompression;
        d->c = vc_open(&d->in);
        vfw_free(d->pic);
        d->pic = NULL;
        if (!d->c)
            return FALSE;
    }
    int h = lpbi->biHeight < 0 ? -lpbi->biHeight : lpbi->biHeight;
    d->dx = dxDst > 0 ? dxDst : lpbi->biWidth;
    d->dy = dyDst > 0 ? dyDst : h;
    d->sdx = dxSrc > 0 ? dxSrc : lpbi->biWidth;
    d->sdy = dySrc > 0 ? dySrc : h;
    d->flags = wFlags;
    d->begun = TRUE;
    return TRUE;
}

static void blit_current(DDRAW *d, HDC hdc)
{
    vfw_picture p;
    p.w = d->c->w;
    p.h = d->c->h;
    if (d->c->canon8) {
        if (!d->pic)
            d->pic = vfw_alloc((size_t)p.w * p.h * 4);
        if (!d->pic)
            return;
        vc_to_rgb32(d->c, d->pic, p.w * 4);
        p.bits = (const vu8 *)d->pic;
        p.stride = p.w * 4;
    } else {
        p.bits = d->c->canon;
        p.stride = d->c->cstride;
    }
    /* source rectangles are in DIB (bottom-up) coordinates */
    int sy = p.h - d->last_sy - d->last_sdy;
    vfw_blit(hdc, d->last_x, d->last_y, d->last_dx, d->last_dy, &p, d->last_sx, sy, d->last_sdx, d->last_sdy,
             &d->scratch, &d->scratch_size);
}

BOOL WINAPI DrawDibDraw(HDRAWDIB hdd, HDC hdc, int xDst, int yDst, int dxDst, int dyDst, LPBITMAPINFOHEADER lpbi,
                        LPVOID lpBits, int xSrc, int ySrc, int dxSrc, int dySrc, UINT wFlags)
{
    DDRAW *d = dd_get(hdd);
    if (!d)
        return FALSE;
    DWORD t0 = GetTickCount();
    if ((wFlags & DDF_UPDATE) || !lpbi) {
        if (!d->c || !d->c->have_frame)
            return FALSE;
        if (dxDst > 0) {
            d->last_x = xDst;
            d->last_y = yDst;
            d->last_dx = dxDst;
            d->last_dy = dyDst;
        }
        blit_current(d, hdc);
        return TRUE;
    }
    int h = lpbi->biHeight < 0 ? -lpbi->biHeight : lpbi->biHeight;
    if (!d->begun || !same(d, lpbi)) {
        if (!DrawDibBegin(hdd, hdc, dxDst, dyDst, lpbi, dxSrc, dySrc, wFlags))
            return FALSE;
    }
    if (dxSrc < 0 || dxSrc == 0)
        dxSrc = lpbi->biWidth;
    if (dySrc < 0 || dySrc == 0)
        dySrc = h;
    if (dxDst < 0)
        dxDst = dxSrc;
    if (dyDst < 0)
        dyDst = dySrc;
    if (dxDst == 0)
        dxDst = d->dx;
    if (dyDst == 0)
        dyDst = d->dy;
    if (d->c->canon8 && lpbi->biBitCount <= 8) {
        vc_fmt f;
        vfw_fmt(&f, lpbi);
        if (f.ncolors)
            vc_set_palette(d->c, f.pal, f.ncolors);
    }
    if (lpBits) {
        DWORD len = lpbi->biSizeImage;
        if (!len || lpbi->biCompression == BI_RGB)
            len = lpbi->biCompression == BI_RGB ? vc_dib_stride(lpbi->biWidth, lpbi->biBitCount) * h
                                                : (DWORD)lpbi->biWidth * h * 4 + 1024;
        vc_decode(d->c, lpBits, len, !(wFlags & DDF_NOTKEYFRAME));
    }
    d->last_x = xDst;
    d->last_y = yDst;
    d->last_dx = dxDst;
    d->last_dy = dyDst;
    d->last_sx = xSrc;
    d->last_sy = ySrc;
    d->last_sdx = dxSrc;
    d->last_sdy = dySrc;
    if (wFlags & (DDF_DONTDRAW | DDF_HURRYUP | DDF_PREROLL))
        return TRUE;
    if (d->c->have_frame)
        blit_current(d, hdc);
    d->frames++;
    d->draw_ms += GetTickCount() - t0;
    return TRUE;
}

LPVOID WINAPI DrawDibGetBuffer(HDRAWDIB hdd, LPBITMAPINFOHEADER lpbi, DWORD dwSize, DWORD dwFlags)
{
    DDRAW *d = dd_get(hdd);
    if (!d || !d->c)
        return NULL;
    if (lpbi && dwSize >= sizeof(BITMAPINFOHEADER)) {
        memset(lpbi, 0, sizeof *lpbi);
        lpbi->biSize = sizeof *lpbi;
        lpbi->biWidth = d->c->w;
        lpbi->biHeight = -d->c->h;
        lpbi->biPlanes = 1;
        lpbi->biBitCount = 32;
        lpbi->biCompression = BI_RGB;
        lpbi->biSizeImage = d->c->w * d->c->h * 4;
    }
    if (d->c->canon8) {
        if (!d->pic)
            d->pic = vfw_alloc((size_t)d->c->w * d->c->h * 4);
        if (d->pic)
            vc_to_rgb32(d->c, d->pic, d->c->w * 4);
        return d->pic;
    }
    return d->c->canon;
}

HPALETTE WINAPI DrawDibGetPalette(HDRAWDIB hdd)
{
    DDRAW *d = dd_get(hdd);
    if (!d)
        return NULL;
    if (d->pal)
        return d->pal;
    if (!d->c || !d->c->canon8)
        return NULL;
    if (!d->own_pal) {
        BYTE buf[sizeof(LOGPALETTE) + 256 * sizeof(PALETTEENTRY)];
        LOGPALETTE *lp = (LOGPALETTE *)buf;
        lp->palVersion = 0x300;
        lp->palNumEntries = (WORD)(d->c->npal ? d->c->npal : 256);
        for (int i = 0; i < lp->palNumEntries; i++) {
            lp->palPalEntry[i].peRed = (BYTE)(d->c->pal[i] >> 16);
            lp->palPalEntry[i].peGreen = (BYTE)(d->c->pal[i] >> 8);
            lp->palPalEntry[i].peBlue = (BYTE)d->c->pal[i];
            lp->palPalEntry[i].peFlags = 0;
        }
        d->own_pal = CreatePalette(lp);
    }
    return d->own_pal;
}

BOOL WINAPI DrawDibSetPalette(HDRAWDIB hdd, HPALETTE hpal)
{
    DDRAW *d = dd_get(hdd);
    if (!d)
        return FALSE;
    d->pal = hpal;
    return TRUE;
}

BOOL WINAPI DrawDibChangePalette(HDRAWDIB hdd, int iStart, int iLen, LPPALETTEENTRY lppe)
{
    DDRAW *d = dd_get(hdd);
    if (!d || !d->c || !lppe || iStart < 0 || iStart + iLen > 256)
        return FALSE;
    vu32 pal[256];
    memcpy(pal, d->c->pal, sizeof pal);
    for (int i = 0; i < iLen; i++)
        pal[iStart + i] = ((vu32)lppe[i].peRed << 16) | ((vu32)lppe[i].peGreen << 8) | lppe[i].peBlue;
    vc_set_palette(d->c, pal, 256);
    if (d->own_pal) {
        DeleteObject(d->own_pal);
        d->own_pal = NULL;
    }
    return TRUE;
}

UINT WINAPI DrawDibRealize(HDRAWDIB hdd, HDC hdc, BOOL fBackground)
{
    DDRAW *d = dd_get(hdd);
    if (!d || !hdc)
        return 0;
    if (!(GetDeviceCaps(hdc, RASTERCAPS) & RC_PALETTE))
        return 0;
    HPALETTE p = DrawDibGetPalette(hdd);
    if (!p)
        return 0;
    SelectPalette(hdc, p, fBackground);
    return RealizePalette(hdc);
}

BOOL WINAPI DrawDibStart(HDRAWDIB hdd, DWORD rate) { return dd_get(hdd) != NULL; }
BOOL WINAPI DrawDibStop(HDRAWDIB hdd) { return dd_get(hdd) != NULL; }
UINT WINAPI DrawDibError(HDRAWDIB hdd) { return 0; }

BOOL WINAPI DrawDibTime(HDRAWDIB hdd, LPDRAWDIBTIME t)
{
    DDRAW *d = dd_get(hdd);
    if (!d || !t)
        return FALSE;
    memset(t, 0, sizeof *t);
    t->timeCount = d->frames;
    t->timeDraw = d->draw_ms;
    t->timeBlt = d->draw_ms;
    return TRUE;
}

LRESULT WINAPI DrawDibProfileDisplay(LPBITMAPINFOHEADER lpbi)
{
    /* every depth draws through the same path */
    return PD_CAN_DRAW_DIB | PD_CAN_STRETCHDIB | PD_STRETCHDIB_1_1_OK | PD_STRETCHDIB_1_2_OK | PD_STRETCHDIB_1_N_OK;
}
