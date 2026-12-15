/* Bitmaps and device-independent bitmaps: creation, DIB sections, format
 * conversion (1/4/8/16/24/32 bpp, bitfields, RLE4/RLE8), Get/SetDIBits. */
#include "gdi.h"

static const RGBQUAD vga16[16] = {
    { 0, 0, 0, 0 }, { 0, 0, 128, 0 }, { 0, 128, 0, 0 }, { 0, 128, 128, 0 }, { 128, 0, 0, 0 }, { 128, 0, 128, 0 },
    { 128, 128, 0, 0 }, { 192, 192, 192, 0 }, { 128, 128, 128, 0 }, { 0, 0, 255, 0 }, { 0, 255, 0, 0 },
    { 0, 255, 255, 0 }, { 255, 0, 0, 0 }, { 255, 0, 255, 0 }, { 255, 255, 0, 0 }, { 255, 255, 255, 0 },
};

int dib_bpp_ok(int bpp) { return bpp == 1 || bpp == 4 || bpp == 8 || bpp == 16 || bpp == 24 || bpp == 32; }

static int row_bytes(int w, int bpp) { return ((w * bpp + 31) / 32) * 4; }

HBITMAP bitmap_create(int w, int h, int bpp, const void *bits, const RGBQUAD *pal, int ncolors, BOOL dib)
{
    if (w <= 0) w = 1;
    if (h <= 0) h = 1;
    if (!dib_bpp_ok(bpp))
        bpp = 32;
    /* a size whose pixel count overflows, or that the process's pixel quota
     * cannot take, is refused before anything is allocated */
    DWORD bytes;
    if (!gdi_bitmap_size_ok(w, h, bpp, &bytes) || !gdi_bitmap_charge(bytes)) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    HBITMAP hb = gdi_alloc(GT_BITMAP);
    if (!hb) {
        gdi_bitmap_uncharge(GetCurrentProcessId(), bytes);
        return NULL;
    }
    BITMAP_OBJ *b = InfSharedZalloc(sizeof *b);
    int rb = row_bytes(w, bpp);
    b->alloc = b ? InfSharedZalloc(rb * h + 4) : NULL;
    if (!b || !b->alloc) {
        InfSharedFree(b);
        gdi_bitmap_uncharge(GetCurrentProcessId(), bytes);
        gdi_quota_release(&gdi_objects[H2I(hb)]);
        gdi_objects[H2I(hb)].type = GT_FREE;
        return NULL;
    }
    b->charged = bytes;
    b->s.w = w;
    b->s.h = h;
    b->s.bpp = bpp;
    b->s.stride = rb;
    b->s.bits = b->alloc;
    b->s.own_bits = TRUE;
    if (bpp == 16) {
        b->s.masks[0] = 0x7C00;
        b->s.masks[1] = 0x03E0;
        b->s.masks[2] = 0x001F;
    }
    if (bpp <= 8) {
        if (pal && ncolors) {
            b->s.ncolors = ncolors > 256 ? 256 : ncolors;
            memcpy(b->s.pal, pal, b->s.ncolors * sizeof(RGBQUAD));
        } else if (bpp == 1) {
            b->s.ncolors = 0;   /* device monochrome: 0 black, 1 white */
            b->s.pal[1].rgbRed = b->s.pal[1].rgbGreen = b->s.pal[1].rgbBlue = 255;
        } else if (bpp == 4) {
            b->s.ncolors = 16;
            memcpy(b->s.pal, vga16, sizeof vga16);
        } else {
            b->s.ncolors = 256;
            for (int i = 0; i < 256; i++) {
                b->s.pal[i].rgbRed = (i >> 5) * 255 / 7;
                b->s.pal[i].rgbGreen = ((i >> 2) & 7) * 255 / 7;
                b->s.pal[i].rgbBlue = (i & 3) * 255 / 3;
            }
        }
    }
    if (bits)
        memcpy(b->alloc, bits, rb * h);
    gdi_objects[H2I(hb)].u.bmp = b;
    return hb;
}

HBITMAP WINAPI CreateBitmap(int w, int h, UINT planes, UINT bpp, const void *bits)
{
    if (planes != 1 && bpp == 1)
        bpp = planes;
    if (!dib_bpp_ok(bpp))
        bpp = bpp > 24 ? 32 : bpp > 16 ? 24 : bpp > 8 ? 16 : bpp > 4 ? 8 : bpp > 1 ? 4 : 1;
    LOCK();
    HBITMAP hb = bitmap_create(w, h, bpp, NULL, NULL, 0, FALSE);
    if (hb && bits) {
        /* Windows bitmap bits are WORD aligned per row */
        GOBJ *o = gdi_get(hb, GT_BITMAP);
        SURF *s = &o->u.bmp->s;
        int wb = ((w * bpp + 15) / 16) * 2;
        for (int y = 0; y < h; y++)
            memcpy(s->bits + y * s->stride, (const u8 *)bits + y * wb, wb);
    }
    UNLOCK();
    return hb;
}

HBITMAP WINAPI CreateBitmapIndirect(const BITMAP *bm)
{
    return CreateBitmap(bm->bmWidth, bm->bmHeight, bm->bmPlanes, bm->bmBitsPixel, bm->bmBits);
}

/* a device-dependent bitmap of the 256-colour screen: 8 bpp, system palette indices */
static HBITMAP devpal_bitmap(int w, int h)
{
    HBITMAP hb = bitmap_create(w, h, 8, NULL, screen_surface->pal, 256, FALSE);
    GOBJ *o = gdi_get(hb, GT_BITMAP);
    if (o)
        o->u.bmp->s.devpal = TRUE;
    return hb;
}

static BOOL screen_compatible(DC *dc)
{
    if (!screen_surface->devpal)
        return FALSE;
    return !dc || dc->type != DCT_MEMORY || (dc->surf && dc->surf->devpal);
}

HBITMAP WINAPI CreateCompatibleBitmap(HDC hdc, int w, int h)
{
    LOCK();
    DC *dc = dc_get(hdc);
    int bpp = 32;
    const RGBQUAD *pal = NULL;
    int ncol = 0;
    if (dc && screen_compatible(dc)) {
        HBITMAP hb = devpal_bitmap(w ? w : 1, h ? h : 1);
        UNLOCK();
        return hb;
    }
    if (dc && dc->type == DCT_MEMORY) {
        bpp = dc->surf->bpp;
        if (bpp <= 8) {
            pal = dc->surf->pal;
            ncol = dc->surf->ncolors;
        }
    }
    HBITMAP hb = bitmap_create(w ? w : 1, h ? h : 1, bpp, NULL, pal, ncol, FALSE);
    UNLOCK();
    return hb;
}

HBITMAP WINAPI CreateDiscardableBitmap(HDC hdc, int w, int h) { return CreateCompatibleBitmap(hdc, w, h); }

LONG WINAPI GetBitmapBits(HBITMAP hb, LONG n, LPVOID out)
{
    LOCK();
    GOBJ *o = gdi_get(hb, GT_BITMAP);
    LONG r = 0;
    if (o) {
        SURF *s = &o->u.bmp->s;
        int wb = ((s->w * s->bpp + 15) / 16) * 2;
        for (int y = 0; y < s->h && r + wb <= n; y++) {
            memcpy((u8 *)out + r, s->bits + y * s->stride, wb);
            r += wb;
        }
    }
    UNLOCK();
    return r;
}

LONG WINAPI SetBitmapBits(HBITMAP hb, DWORD n, const void *in)
{
    LOCK();
    GOBJ *o = gdi_get(hb, GT_BITMAP);
    LONG r = 0;
    if (o) {
        SURF *s = &o->u.bmp->s;
        int wb = ((s->w * s->bpp + 15) / 16) * 2;
        for (int y = 0; y < s->h && (DWORD)(r + wb) <= n; y++) {
            memcpy(s->bits + y * s->stride, (const u8 *)in + r, wb);
            r += wb;
        }
    }
    UNLOCK();
    return r;
}

BOOL WINAPI GetBitmapDimensionEx(HBITMAP hb, LPSIZE sz)
{
    GOBJ *o = gdi_get(hb, GT_BITMAP);
    if (o)
        *sz = o->u.bmp->dimension;
    return o != NULL;
}

BOOL WINAPI SetBitmapDimensionEx(HBITMAP hb, int x, int y, LPSIZE old)
{
    GOBJ *o = gdi_get(hb, GT_BITMAP);
    if (!o)
        return FALSE;
    if (old)
        *old = o->u.bmp->dimension;
    o->u.bmp->dimension.cx = x;
    o->u.bmp->dimension.cy = y;
    return TRUE;
}

/* ------------------------------------------------------------------ DIB parsing */
typedef struct {
    int w, h, bpp;
    BOOL topdown;
    DWORD compression;
    int ncolors;
    RGBQUAD pal[256];
    u32 masks[3];
    BOOL has_xmap;              /* DIB_PAL_COLORS through a realised palette on the 256-colour screen */
    u8 xmap[256];
} DIBINFO;

static bool dib_parse(const BITMAPINFO *bi, UINT usage, DC *dc, DIBINFO *d)
{
    memset(d, 0, sizeof *d);
    const BITMAPINFOHEADER *h = &bi->bmiHeader;
    const u8 *after;
    if (h->biSize == sizeof(BITMAPCOREHEADER)) {
        const BITMAPCOREHEADER *c = (const BITMAPCOREHEADER *)bi;
        d->w = c->bcWidth;
        d->h = c->bcHeight;
        d->bpp = c->bcBitCount;
        d->compression = BI_RGB;
        d->ncolors = d->bpp <= 8 ? 1 << d->bpp : 0;
        const RGBTRIPLE *t = (const RGBTRIPLE *)((const u8 *)bi + c->bcSize);
        for (int i = 0; i < d->ncolors; i++) {
            d->pal[i].rgbRed = t[i].rgbtRed;
            d->pal[i].rgbGreen = t[i].rgbtGreen;
            d->pal[i].rgbBlue = t[i].rgbtBlue;
        }
        return dib_bpp_ok(d->bpp);
    }
    if (h->biSize < sizeof(BITMAPINFOHEADER) - 12)
        return false;
    d->w = h->biWidth;
    d->h = h->biHeight < 0 ? -h->biHeight : h->biHeight;
    d->topdown = h->biHeight < 0;
    d->bpp = h->biBitCount;
    d->compression = h->biCompression;
    if (!dib_bpp_ok(d->bpp) || d->w <= 0 || d->h <= 0 || d->w > 32768 || d->h > 32768)
        return false;
    after = (const u8 *)bi + h->biSize;
    if (d->compression == BI_BITFIELDS) {
        const u32 *m = (const u32 *)after;
        d->masks[0] = m[0];
        d->masks[1] = m[1];
        d->masks[2] = m[2];
        if (h->biSize < sizeof(BITMAPV4HEADER))
            after += 12;
    } else if (d->bpp == 16) {
        d->masks[0] = 0x7C00;
        d->masks[1] = 0x03E0;
        d->masks[2] = 0x001F;
    } else if (d->bpp == 32) {
        d->masks[0] = 0xFF0000;
        d->masks[1] = 0x00FF00;
        d->masks[2] = 0x0000FF;
    }
    if (d->bpp <= 8) {
        d->ncolors = h->biClrUsed ? (int)h->biClrUsed : 1 << d->bpp;
        if (d->ncolors > 256)
            d->ncolors = 256;
        if (usage == DIB_PAL_COLORS) {
            const u16 *idx = (const u16 *)after;
            GOBJ *po = dc ? gdi_get(dc->palette, GT_PALETTE) : NULL;
            /* on the 256-colour screen the indices go straight to the system palette entries
             * the logical palette was realised into (two entries of one colour stay two) */
            d->has_xmap = po && po->u.pal->mapped && dc->surf && dc->surf->devpal;
            for (int i = 0; i < d->ncolors; i++) {
                if (po && idx[i] < po->u.pal->n) {
                    PALETTEENTRY *e = &po->u.pal->e[idx[i]];
                    d->pal[i].rgbRed = e->peRed;
                    d->pal[i].rgbGreen = e->peGreen;
                    d->pal[i].rgbBlue = e->peBlue;
                    if (d->has_xmap)
                        d->xmap[i] = po->u.pal->map[idx[i]];
                } else if (d->has_xmap)
                    d->xmap[i] = 0;
            }
            for (int i = d->ncolors; d->has_xmap && i < 256; i++)
                d->xmap[i] = 0;
        } else {
            memcpy(d->pal, after, d->ncolors * sizeof(RGBQUAD));
        }
    }
    return true;
}

/* expand RLE-compressed DIB data into an uncompressed bottom-up buffer */
static u8 *rle_decode(const DIBINFO *d, const u8 *src)
{
    int rb = row_bytes(d->w, d->bpp);
    u8 *out = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, rb * d->h + 16);
    int x = 0, y = 0;
    const u8 *p = src;
    bool rle4 = d->compression == BI_RLE4;
#define PUT(v)                                                                                                       \
    do {                                                                                                             \
        if (x < d->w && y < d->h) {                                                                                  \
            u8 *row = out + y * rb;                                                                                  \
            if (rle4) {                                                                                              \
                if (x & 1) row[x >> 1] = (row[x >> 1] & 0xF0) | ((v) & 15);                                          \
                else row[x >> 1] = (row[x >> 1] & 0x0F) | (((v) & 15) << 4);                                         \
            } else                                                                                                   \
                row[x] = (v);                                                                                        \
        }                                                                                                            \
        x++;                                                                                                         \
    } while (0)
    for (int guard = 0; guard < 4 * 1024 * 1024 && y < d->h; guard++) {
        u8 n = *p++, v = *p++;
        if (n) {
            for (int i = 0; i < n; i++)
                PUT(rle4 ? ((i & 1) ? (v & 15) : (v >> 4)) : v);
        } else if (v == 0) {
            x = 0;
            y++;
        } else if (v == 1) {
            break;
        } else if (v == 2) {
            x += *p++;
            y += *p++;
        } else {
            for (int i = 0; i < v; i++) {
                u8 b = rle4 ? p[i / 2] : p[i];
                PUT(rle4 ? ((i & 1) ? (b & 15) : (b >> 4)) : b);
            }
            int bytes = rle4 ? (v + 1) / 2 : v;
            p += (bytes + 1) & ~1;
        }
    }
#undef PUT
    return out;
}

/* a SURF view over DIB bits (decoded if compressed); *tmp gets any buffer to free */
static bool dib_view(const DIBINFO *d, const void *bits, SURF *s, void **tmp)
{
    memset(s, 0, sizeof *s);
    *tmp = NULL;
    const u8 *b = bits;
    if (d->compression == BI_RLE8 || d->compression == BI_RLE4) {
        b = rle_decode(d, bits);
        *tmp = (void *)b;
    } else if (d->compression != BI_RGB && d->compression != BI_BITFIELDS) {
        return false;
    }
    int rb = row_bytes(d->w, d->bpp);
    s->w = d->w;
    s->h = d->h;
    s->bpp = d->bpp;
    if (d->topdown && !*tmp) {
        s->bits = (u8 *)b;
        s->stride = rb;
    } else {
        s->bits = (u8 *)b + (d->h - 1) * rb;
        s->stride = -rb;
    }
    s->ncolors = d->ncolors;
    memcpy(s->pal, d->pal, sizeof d->pal);
    memcpy(s->masks, d->masks, sizeof s->masks);
    s->xmap = d->has_xmap ? d->xmap : NULL;
    return true;
}

/* read any surface pixel as COLORREF, honouring bitfield masks */
COLORREF surf_color(SURF *s, int x, int y)
{
    u32 p = surf_get(s, x, y);
    if ((s->bpp == 32 || s->bpp == 16) && s->masks[0] && s->masks[0] != 0xFF0000 && s->bpp == 32) {
        /* generic 32-bit bitfields */
        u32 r = 0, g = 0, b = 0;
        for (int c = 0; c < 3; c++) {
            u32 m = s->masks[c], v = p & m;
            int sh = 0;
            while (m && !(m & 1)) {
                m >>= 1;
                sh++;
            }
            v >>= sh;
            int bits = 0;
            while (m & 1) {
                m >>= 1;
                bits++;
            }
            if (bits < 8)
                v <<= 8 - bits;
            else
                v >>= bits - 8;
            if (c == 0) r = v;
            else if (c == 1) g = v;
            else b = v;
        }
        return RGB(r, g, b);
    }
    return pixel_to_color(s, p);
}

HBITMAP dib_to_bitmap(const BITMAPINFO *bi, const void *bits, UINT usage, HDC hdc)
{
    DIBINFO d;
    DC *dc = hdc ? dc_get(hdc) : NULL;
    if (!dib_parse(bi, usage, dc, &d))
        return NULL;
    BOOL dev8 = d.bpp != 1 && screen_compatible(dc);
    HBITMAP hb = dev8 ? devpal_bitmap(d.w, d.h) : bitmap_create(d.w, d.h, d.bpp == 1 ? 1 : 32, NULL, NULL, 0, FALSE);
    if (!hb || !bits)
        return hb;
    GOBJ *o = gdi_get(hb, GT_BITMAP);
    SURF *dst = &o->u.bmp->s;
    SURF src;
    void *tmp;
    if (dib_view(&d, bits, &src, &tmp)) {
        u8 lut[256];
        if (dev8 && src.bpp <= 8)
            pal_xlat(dc, &src, lut);
        for (int y = 0; y < d.h; y++)
            for (int x = 0; x < d.w; x++) {
                if (dev8) {
                    if (src.bpp <= 8)
                        surf_put(dst, x, y, lut[surf_get(&src, x, y)]);
                    else
                        surf_put(dst, x, y, color_to_pixel(dc, dst, surf_color(&src, x, y)));
                } else if (dst->bpp == 1) {
                    COLORREF c = surf_color(&src, x, y);
                    surf_put(dst, x, y, (GetRValue(c) + GetGValue(c) + GetBValue(c)) >= 384 ? 1 : 0);
                } else {
                    COLORREF c = surf_color(&src, x, y);
                    surf_put(dst, x, y, (GetRValue(c) << 16) | (GetGValue(c) << 8) | GetBValue(c));
                }
            }
    }
    if (tmp)
        HeapFree(GetProcessHeap(), 0, tmp);
    return hb;
}

HBITMAP WINAPI CreateDIBitmap(HDC hdc, const BITMAPINFOHEADER *h, DWORD init, const void *bits,
                              const BITMAPINFO *bi, UINT usage)
{
    LOCK();
    HBITMAP hb;
    if ((init & CBM_INIT) && bits && bi) {
        hb = dib_to_bitmap(bi, bits, usage, hdc);
        /* the result follows the DC's format */
        DC *dc = dc_get(hdc);
        GOBJ *o = gdi_get(hb, GT_BITMAP);
        if (o && dc && dc->surf->bpp == 1 && o->u.bmp->s.bpp != 1) {
            /* rare: compatible with a mono DC */
        }
    } else {
        int w = h->biWidth, hh = h->biHeight < 0 ? -h->biHeight : h->biHeight;
        DC *dc = dc_get(hdc);
        if (dc && screen_compatible(dc) && !(dc->type == DCT_MEMORY && dc->surf->bpp == 1))
            hb = devpal_bitmap(w, hh);
        else
            hb = bitmap_create(w, hh, (dc && dc->type == DCT_MEMORY && dc->surf->bpp == 1) ? 1 : 32, NULL, NULL, 0,
                               FALSE);
    }
    UNLOCK();
    return hb;
}

HBITMAP WINAPI CreateDIBSection(HDC hdc, const BITMAPINFO *bi, UINT usage, void **bits, HANDLE section, DWORD off)
{
    DIBINFO d;
    LOCK();
    DC *dc = hdc ? dc_get(hdc) : NULL;
    if (!dib_parse(bi, usage, dc, &d) || (d.compression != BI_RGB && d.compression != BI_BITFIELDS)) {
        UNLOCK();
        if (bits)
            *bits = NULL;
        return NULL;
    }
    int rb = row_bytes(d.w, d.bpp);
    UNLOCK();
    DWORD bytes = 0;
    if (!gdi_bitmap_size_ok(d.w, d.h, d.bpp, &bytes) || (!section && !gdi_bitmap_charge(bytes))) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        if (bits)
            *bits = NULL;
        return NULL;
    }
    if (section)
        bytes = 0;              /* the pixels are the application's own memory */
    /* bits in the application's file mapping: map a view (from the 64 KB
     * granule below the offset) and draw straight into it */
    void *view = NULL;
    u8 *vbits = NULL;
    if (section) {
        if (off & 3) {
            SetLastError(ERROR_INVALID_PARAMETER);
            return NULL;
        }
        DWORD base = off & ~0xFFFFu;
        view = MapViewOfFile(section, FILE_MAP_WRITE, 0, base, (off - base) + rb * d.h);
        if (!view) {
            if (bits)
                *bits = NULL;
            return NULL;
        }
        vbits = (u8 *)view + (off - base);
    }
    LOCK();
    HBITMAP hb = gdi_alloc(GT_BITMAP);
    if (!hb) {
        UNLOCK();
        if (view)
            UnmapViewOfFile(view);
        gdi_bitmap_uncharge(GetCurrentProcessId(), bytes);
        return NULL;
    }
    BITMAP_OBJ *b = InfSharedZalloc(sizeof *b);
    if (b) {
        b->alloc = vbits ? vbits : InfSharedZalloc(rb * d.h + 8);
        b->view = view;
    }
    if (!b || !b->alloc) {
        InfSharedFree(b);
        gdi_quota_release(&gdi_objects[H2I(hb)]);
        gdi_objects[H2I(hb)].type = GT_FREE;
        UNLOCK();
        if (view)
            UnmapViewOfFile(view);
        gdi_bitmap_uncharge(GetCurrentProcessId(), bytes);
        return NULL;
    }
    b->charged = bytes;
    b->dib_section = TRUE;
    b->section = section;
    b->user_bits = b->alloc;
    b->s.w = d.w;
    b->s.h = d.h;
    b->s.bpp = d.bpp;
    if (d.topdown) {
        b->s.bits = b->alloc;
        b->s.stride = rb;
    } else {
        b->s.bits = (u8 *)b->alloc + (d.h - 1) * rb;
        b->s.stride = -rb;
    }
    b->s.ncolors = d.ncolors;
    memcpy(b->s.pal, d.pal, sizeof d.pal);
    memcpy(b->s.masks, d.masks, sizeof d.masks);
    gdi_objects[H2I(hb)].u.bmp = b;
    if (bits)
        *bits = b->user_bits;
    UNLOCK();
    return hb;
}

UINT WINAPI GetDIBColorTable(HDC hdc, UINT start, UINT n, RGBQUAD *out)
{
    DC *dc = dc_get(hdc);
    if (!dc || !dc->surf || dc->surf->bpp > 8)
        return 0;
    UINT k = 0;
    for (; k < n && start + k < (UINT)dc->surf->ncolors; k++)
        out[k] = dc->surf->pal[start + k];
    return k;
}

UINT WINAPI SetDIBColorTable(HDC hdc, UINT start, UINT n, const RGBQUAD *in)
{
    DC *dc = dc_get(hdc);
    if (!dc || !dc->surf || dc->surf->bpp > 8)
        return 0;
    UINT k = 0;
    for (; k < n && start + k < 256; k++)
        dc->surf->pal[start + k] = in[k];
    if ((int)(start + k) > dc->surf->ncolors)
        dc->surf->ncolors = start + k;
    return k;
}

/* ------------------------------------------------------------------ Set/GetDIBits */
int WINAPI SetDIBits(HDC hdc, HBITMAP hb, UINT start, UINT lines, const void *bits, const BITMAPINFO *bi, UINT usage)
{
    DIBINFO d;
    LOCK();
    DC *dc = dc_get(hdc);
    GOBJ *o = gdi_get(hb, GT_BITMAP);
    if (!o || !dib_parse(bi, usage, dc, &d)) {
        UNLOCK();
        return 0;
    }
    SURF src, *dst = &o->u.bmp->s;
    void *tmp;
    int done = 0;
    DIBINFO dd = d;
    if (!(d.compression == BI_RLE8 || d.compression == BI_RLE4))
        dd.h = lines;
    if (dib_view(&dd, bits, &src, &tmp)) {
        for (UINT row = 0; row < lines && (int)row < src.h; row++) {
            /* scan line `start + row` counted from the bottom (bottom-up DIB) */
            int dy = d.topdown ? (int)(start + row) : (int)(d.h - 1 - (start + row));
            int sy = d.topdown ? (int)row : src.h - 1 - (int)row;
            if (dy < 0 || dy >= dst->h)
                continue;
            for (int x = 0; x < dst->w && x < src.w; x++) {
                COLORREF c = surf_color(&src, x, sy);
                surf_put(dst, x, dy, color_to_pixel(dc, dst, c));
            }
            done++;
        }
    }
    if (tmp)
        HeapFree(GetProcessHeap(), 0, tmp);
    UNLOCK();
    return done;
}

static void standard_palette(int bpp, RGBQUAD *pal, int *n)
{
    if (bpp == 1) {
        memset(pal, 0, 2 * sizeof(RGBQUAD));
        pal[1].rgbRed = pal[1].rgbGreen = pal[1].rgbBlue = 255;
        *n = 2;
    } else if (bpp == 4) {
        memcpy(pal, vga16, sizeof vga16);
        *n = 16;
    } else {
        for (int i = 0; i < 256; i++) {
            if (i < 216) {
                pal[i].rgbRed = (i / 36) * 51;
                pal[i].rgbGreen = ((i / 6) % 6) * 51;
                pal[i].rgbBlue = (i % 6) * 51;
            } else {
                pal[i].rgbRed = pal[i].rgbGreen = pal[i].rgbBlue = (i - 216) * 6;
            }
            pal[i].rgbReserved = 0;
        }
        *n = 256;
    }
}

int WINAPI GetDIBits(HDC hdc, HBITMAP hb, UINT start, UINT lines, LPVOID bits, LPBITMAPINFO bi, UINT usage)
{
    LOCK();
    GOBJ *o = gdi_get(hb, GT_BITMAP);
    DC *dc = dc_get(hdc);
    if (!o || !bi) {
        UNLOCK();
        return 0;
    }
    SURF *s = &o->u.bmp->s;
    BITMAPINFOHEADER *h = &bi->bmiHeader;
    if (h->biBitCount == 0) {
        /* fill in the format of the bitmap */
        h->biWidth = s->w;
        h->biHeight = s->h;
        h->biPlanes = 1;
        h->biBitCount = s->bpp;
        h->biCompression = BI_RGB;
        h->biSizeImage = row_bytes(s->w, s->bpp) * s->h;
        h->biClrUsed = 0;
        h->biClrImportant = 0;
        h->biXPelsPerMeter = h->biYPelsPerMeter = 3780;
        if (s->bpp == 16 && h->biSize >= sizeof(BITMAPINFOHEADER)) {
            h->biCompression = BI_BITFIELDS;
            u32 *m = (u32 *)bi->bmiColors;
            m[0] = s->masks[0];
            m[1] = s->masks[1];
            m[2] = s->masks[2];
        }
        UNLOCK();
        return s->h;
    }
    int bpp = h->biBitCount;
    if (!dib_bpp_ok(bpp)) {
        UNLOCK();
        return 0;
    }
    bool topdown = h->biHeight < 0;
    int dh = h->biHeight < 0 ? -h->biHeight : h->biHeight;
    if (!h->biWidth)
        h->biWidth = s->w;
    int dw = h->biWidth;
    int rb = row_bytes(dw, bpp);
    h->biSizeImage = rb * dh;
    /* colour table */
    RGBQUAD pal[256];
    int npal = 0;
    if (bpp <= 8) {
        if (s->bpp == bpp && s->ncolors) {
            memcpy(pal, surf_palette(s), sizeof(RGBQUAD) * s->ncolors);
            npal = s->ncolors;
        } else {
            standard_palette(bpp, pal, &npal);
        }
        if (usage == DIB_RGB_COLORS)
            memcpy(bi->bmiColors, pal, npal * sizeof(RGBQUAD));
        h->biClrUsed = 0;
    } else if (bpp == 16 && h->biCompression == BI_BITFIELDS) {
        u32 *m = (u32 *)bi->bmiColors;
        if (!m[0]) {
            m[0] = 0xF800;
            m[1] = 0x07E0;
            m[2] = 0x001F;
        }
    }
    if (!bits) {
        UNLOCK();
        return s->h;
    }
    SURF dst;
    memset(&dst, 0, sizeof dst);
    dst.w = dw;
    dst.h = dh;
    dst.bpp = bpp;
    dst.ncolors = npal;
    memcpy(dst.pal, pal, sizeof(RGBQUAD) * npal);
    if (bpp == 16) {
        u32 *m = (u32 *)bi->bmiColors;
        if (h->biCompression == BI_BITFIELDS && m[1] == 0x07E0)
            dst.masks[1] = 0x07E0;
        else
            dst.masks[1] = 0x03E0;
    }
    int copied = 0;
    for (UINT row = 0; row < lines; row++) {
        int srow = s->h - 1 - (int)(start + row);     /* scan lines count from the bottom */
        if (srow < 0 || srow >= s->h)
            continue;
        u8 *out = (u8 *)bits + (topdown ? (dh - 1 - (int)row) : (int)row) * rb;
        dst.bits = out;
        dst.stride = rb;
        if (bpp == 32 && s->bpp == 32 && (!s->masks[0] || s->masks[0] == 0xFF0000) &&
            h->biCompression == BI_RGB) {
            /* same layout: copy the row as it is, alpha byte included */
            int n = dw < s->w ? dw : s->w;
            memcpy(out, s->bits + srow * s->stride, n * 4);
            copied++;
            continue;
        }
        if (bpp == 8 && s->bpp == 8) {
            /* the indices as they are: the colour table above is the bitmap's own */
            int n = dw < s->w ? dw : s->w;
            memcpy(out, s->bits + srow * s->stride, n);
            copied++;
            continue;
        }
        for (int x = 0; x < dw && x < s->w; x++) {
            COLORREF c = pixel_to_color(s, surf_get(s, x, srow));
            if (s->bpp == 1 && dc && s->ncolors < 2)
                c = surf_get(s, x, srow) ? RGB(255, 255, 255) : 0;
            surf_put(&dst, x, 0, color_to_pixel(NULL, &dst, c));
        }
        copied++;
    }
    UNLOCK();
    return copied;
}

/* ------------------------------------------------------------------ DIB to device */
void blit_generic(DC *ddc, int dx, int dy, int dw, int dh, SURF *src, DC *sdc, int sx, int sy, int sw, int sh,
                  DWORD rop, BOOL mirror_x, BOOL mirror_y);

int WINAPI StretchDIBits(HDC hdc, int dx, int dy, int dw, int dh, int sx, int sy, int sw, int sh, const void *bits,
                         const BITMAPINFO *bi, UINT usage, DWORD rop)
{
    DIBINFO d;
    LOCK();
    DC *dc = dc_get(hdc);
    if (!dc || !bi || !dib_parse(bi, usage, dc, &d)) {
        UNLOCK();
        return 0;
    }
    SURF src;
    void *tmp;
    if (!bits || !dib_view(&d, bits, &src, &tmp)) {
        UNLOCK();
        return 0;
    }
    /* DIB source coordinates have their origin at the bottom-left */
    int top_sy = d.topdown ? sy : d.h - sy - sh;
    blit_generic(dc, dx, dy, dw, dh, &src, NULL, sx, top_sy, sw, sh, rop, FALSE, FALSE);
    if (tmp)
        HeapFree(GetProcessHeap(), 0, tmp);
    UNLOCK();
    return sh;
}

int WINAPI SetDIBitsToDevice(HDC hdc, int dx, int dy, DWORD w, DWORD h, int sx, int sy, UINT start, UINT lines,
                             const void *bits, const BITMAPINFO *bi, UINT usage)
{
    DIBINFO d;
    LOCK();
    DC *dc = dc_get(hdc);
    if (!dc || !bi || !dib_parse(bi, usage, dc, &d)) {
        UNLOCK();
        return 0;
    }
    /* the buffer holds `lines` scan lines starting at scan line `start` */
    DIBINFO part = d;
    if (!(d.compression == BI_RLE8 || d.compression == BI_RLE4))
        part.h = lines;
    SURF src;
    void *tmp;
    if (!bits || !dib_view(&part, bits, &src, &tmp)) {
        UNLOCK();
        return 0;
    }
    /* map the requested source rectangle (bottom-up coordinates) onto the partial buffer */
    int ys_top;
    if (d.topdown)
        ys_top = sy - (int)start;
    else
        ys_top = (int)(start + lines) - (sy + (int)h);
    if (d.compression == BI_RLE8 || d.compression == BI_RLE4)
        ys_top = d.topdown ? sy : d.h - sy - (int)h;
    blit_generic(dc, dx, dy, w, h, &src, NULL, sx, ys_top, w, h, SRCCOPY, FALSE, FALSE);
    if (tmp)
        HeapFree(GetProcessHeap(), 0, tmp);
    UNLOCK();
    return lines;
}
