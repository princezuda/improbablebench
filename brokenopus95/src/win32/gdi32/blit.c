/* BitBlt, StretchBlt, PatBlt, MaskBlt: every ternary raster operation, any
 * source and destination format, monochrome conversion rules, clipping,
 * mirroring and overlapping copies within one surface. */
#include "gdi.h"

COLORREF surf_color(SURF *s, int x, int y);

static bool rop_uses_src(DWORD rop)
{
    u32 r = (rop >> 16) & 0xFF;
    return ((r >> 2) & 0x33) != (r & 0x33);
}

static bool rop_uses_pat(DWORD rop)
{
    u32 r = (rop >> 16) & 0xFF;
    return ((r >> 4) & 0x0F) != (r & 0x0F);
}

static u32 dest_mask(SURF *s)
{
    return s->bpp >= 24 ? 0xFFFFFF : (1u << s->bpp) - 1;
}

/* convert a source pixel to a destination pixel following GDI's rules
 * (lut8: a <= 8 bpp source's index translation into a 256-colour destination) */
static u32 convert(DC *ddc, SURF *dst, SURF *src, DC *sdc, int sx, int sy, const u8 *lut8)
{
    u32 sp = surf_get(src, sx, sy);
    if (lut8)
        return lut8[sp & 0xFF];
    if (src->bpp == dst->bpp && src->bpp >= 16 && (src->bpp != 32 || !src->masks[0] || src->masks[0] == 0xFF0000))
        return sp;
    if (src->bpp == 1 && src->ncolors < 2) {
        /* monochrome source: 0 -> text colour, 1 -> background colour */
        if (dst->bpp == 1 && dst->ncolors < 2)
            return sp;
        return color_to_pixel(ddc, dst, sp ? ddc->bk : ddc->text);
    }
    COLORREF c = surf_color(src, sx, sy);
    if (dst->bpp == 1 && dst->ncolors < 2) {
        /* colour to monochrome: pixels matching the source background become white */
        COLORREF bk = sdc ? (sdc->bk & 0xFFFFFF) : RGB(255, 255, 255);
        if (sdc)
            return (c & 0xFFFFFF) == bk ? 1 : 0;
        return (GetRValue(c) + GetGValue(c) + GetBValue(c)) >= 384 ? 1 : 0;
    }
    return color_to_pixel(ddc, dst, c);
}

/* Fast SRCCOPY into a 32-bit surface from a palette (1/4/8), 16, 24 or
 * standard 32-bit source, with nearest-neighbour stretching and mirroring:
 * one table lookup per pixel instead of the general conversion. This is the
 * path games take every frame (StretchDIBits / BitBlt of an 8-bit DIB). */
static bool fast32_src_ok(SURF *src)
{
    switch (src->bpp) {
    case 1: case 4: case 8: case 24: return true;
    case 16: return true;
    case 32: return !src->masks[0] || src->masks[0] == 0xFF0000;
    }
    return false;
}

static inline u32 fast32_pixel(SURF *src, const u8 *row, int x, const u32 *lut)
{
    switch (src->bpp) {
    case 8: return lut[row[x]];
    case 4: return lut[(x & 1) ? (row[x >> 1] & 15) : (row[x >> 1] >> 4)];
    case 1: return lut[(row[x >> 3] >> (7 - (x & 7))) & 1];
    case 24: return row[x * 3] | (row[x * 3 + 1] << 8) | (row[x * 3 + 2] << 16);
    case 32: return ((const u32 *)row)[x] & 0xFFFFFF;
    default: {
        u32 p = ((const u16 *)row)[x];
        if (src->masks[1] == 0x07E0) {
            u32 r = (p >> 11) & 31, g = (p >> 5) & 63, b = p & 31;
            return (((r << 3) | (r >> 2)) << 16) | (((g << 2) | (g >> 4)) << 8) | ((b << 3) | (b >> 2));
        }
        u32 r = (p >> 10) & 31, g = (p >> 5) & 31, b = p & 31;
        return (((r << 3) | (r >> 2)) << 16) | (((g << 3) | (g >> 2)) << 8) | ((b << 3) | (b >> 2));
    }
    }
}

static void fast32_lut(DC *ddc, SURF *dst, SURF *src, u32 *lut)
{
    int n = src->bpp <= 8 ? 1 << src->bpp : 0;
    for (int i = 0; i < n; i++) {
        if (src->bpp == 1 && src->ncolors < 2)
            lut[i] = color_to_pixel(ddc, dst, i ? ddc->bk : ddc->text);
        else {
            COLORREF c = pixel_to_color(src, i);
            lut[i] = (GetRValue(c) << 16) | (GetGValue(c) << 8) | GetBValue(c);
        }
    }
}

static void fast32_rect(SURF *dst, SURF *src, const RECT *c, POINT a, int sx, int sy, int sw, int sh, int DW, int DH,
                        bool stretch, bool mirror_x, bool mirror_y, const u32 *lut)
{
    int w = c->right - c->left;
    static int xmap_buf[4096];
    int *xmap = w <= 4096 ? xmap_buf : NULL;
    if (!xmap)
        return;
    for (int i = 0; i < w; i++) {
        int rx = c->left + i - a.x;
        int xx = stretch ? (int)((long long)rx * sw / DW) : rx;
        if (mirror_x)
            xx = sw - 1 - xx;
        xmap[i] = xx + sx;
    }
    for (int y = c->top; y < c->bottom; y++) {
        int ry = y - a.y;
        int yy = stretch ? (int)((long long)ry * sh / DH) : ry;
        if (mirror_y)
            yy = sh - 1 - yy;
        yy += sy;
        if (yy < 0 || yy >= src->h)
            continue;
        const u8 *row = src->bits + yy * src->stride;
        u32 *out = (u32 *)(dst->bits + y * dst->stride) + c->left;
        for (int i = 0; i < w; i++) {
            int xx = xmap[i];
            if (xx >= 0 && xx < src->w)
                out[i] = fast32_pixel(src, row, xx, lut);
        }
    }
}

/* the same into a 256-colour surface (the palettised screen or a bitmap
 * compatible with it): an index table for <= 8 bpp sources, the system
 * palette's colour match for deeper ones */
static void fast8_rect(SURF *dst, SURF *src, const RECT *c, POINT a, int sx, int sy, int sw, int sh, int DW, int DH,
                       bool stretch, bool mirror_x, bool mirror_y, const u8 *lut8)
{
    int w = c->right - c->left;
    static int xmap_buf[4096];
    int *xmap = w <= 4096 ? xmap_buf : NULL;
    if (!xmap)
        return;
    for (int i = 0; i < w; i++) {
        int rx = c->left + i - a.x;
        int xx = stretch ? (int)((long long)rx * sw / DW) : rx;
        if (mirror_x)
            xx = sw - 1 - xx;
        xmap[i] = xx + sx;
    }
    for (int y = c->top; y < c->bottom; y++) {
        int ry = y - a.y;
        int yy = stretch ? (int)((long long)ry * sh / DH) : ry;
        if (mirror_y)
            yy = sh - 1 - yy;
        yy += sy;
        if (yy < 0 || yy >= src->h)
            continue;
        const u8 *row = src->bits + yy * src->stride;
        u8 *out = dst->bits + y * dst->stride + c->left;
        if (lut8 && src->bpp == 8) {
            for (int i = 0; i < w; i++) {
                int xx = xmap[i];
                if (xx >= 0 && xx < src->w)
                    out[i] = lut8[row[xx]];
            }
        } else if (lut8) {
            for (int i = 0; i < w; i++) {
                int xx = xmap[i];
                if (xx >= 0 && xx < src->w)
                    out[i] = lut8[surf_get(src, xx, yy)];
            }
        } else {
            for (int i = 0; i < w; i++) {
                int xx = xmap[i];
                if (xx >= 0 && xx < src->w)
                    out[i] = pal_rgb_to_index(fast32_pixel(src, row, xx, NULL));
            }
        }
    }
}

/* the workhorse: dest rectangle in logical units of ddc, source in pixels */
void blit_generic(DC *ddc, int dx, int dy, int dw, int dh, SURF *src, DC *sdc, int sx, int sy, int sw, int sh,
                  DWORD rop, BOOL mirror_x, BOOL mirror_y)
{
    SURF *dst = ddc->surf;
    if (!dst || !dw || !dh)
        return;
    /* destination rectangle in surface coordinates */
    POINT a = { dx, dy }, b = { dx + dw, dy + dh };
    lp_to_dp(ddc, &a);
    lp_to_dp(ddc, &b);
    if (b.x < a.x) {
        int t = a.x; a.x = b.x; b.x = t;
        mirror_x = !mirror_x;
    }
    if (b.y < a.y) {
        int t = a.y; a.y = b.y; b.y = t;
        mirror_y = !mirror_y;
    }
    if (sw < 0) {
        sx += sw;
        sw = -sw;
        mirror_x = !mirror_x;
    }
    if (sh < 0) {
        sy += sh;
        sh = -sh;
        mirror_y = !mirror_y;
    }
    a.x += ddc->origin.x;
    b.x += ddc->origin.x;
    a.y += ddc->origin.y;
    b.y += ddc->origin.y;
    int DW = b.x - a.x, DH = b.y - a.y;
    if (DW <= 0 || DH <= 0)
        return;
    dc_update_clip(ddc);
    RGN *clip = ddc->eff;
    RECT dr = { a.x, a.y, b.x, b.y };
    RECT bound;
    if (!IntersectRect(&bound, &dr, &clip->box))
        return;
    bool use_src = src && rop_uses_src(rop);
    bool use_pat = rop_uses_pat(rop);
    u32 m = dest_mask(dst);
    bool stretch = use_src && (sw != DW || sh != DH);
    u32 pat_solid = 0;
    bool pat_is_solid = use_pat && brush_is_solid(ddc, &pat_solid);

    /* overlapping copy within one surface: snapshot the source first, in its own format */
    SURF tmp;
    void *tmpbuf = NULL;
    if (use_src && src->bits == dst->bits && src->stride == dst->stride) {
        int rb = ((sw * src->bpp + 31) / 32) * 4;
        tmpbuf = HeapAlloc(GetProcessHeap(), 0, rb * (sh ? sh : 1) + 4);
        if (!tmpbuf)
            return;
        tmp = *src;
        tmp.w = sw;
        tmp.h = sh;
        tmp.stride = rb;
        tmp.bits = tmpbuf;
        tmp.is_screen = FALSE;
        int bytes = src->bpp >= 8 ? src->bpp / 8 : 0;
        for (int y = 0; y < sh; y++) {
            int yy = sy + y;
            if (bytes && yy >= 0 && yy < src->h && sx >= 0 && sx + sw <= src->w) {
                memcpy(tmp.bits + y * rb, src->bits + yy * src->stride + sx * bytes, sw * bytes);
                continue;
            }
            for (int x = 0; x < sw; x++) {
                int xx = sx + x;
                u32 v = (xx >= 0 && yy >= 0 && xx < src->w && yy < src->h) ? surf_get(src, xx, yy) : 0;
                surf_put(&tmp, x, y, v);
            }
        }
        src = &tmp;
        sx = 0;
        sy = 0;
    }

    DWORD r8 = (rop >> 16) & 0xFF;
    u32 lut[256];
    bool fast32 = r8 == 0xCC && use_src && dst->bpp == 32 && fast32_src_ok(src) && (bound.right - bound.left) <= 4096;
    if (fast32)
        fast32_lut(ddc, dst, src, lut);
    /* a 256-colour destination: a <= 8 bpp source goes through one index table */
    u8 lut8buf[256];
    const u8 *lut8 = NULL;
    if (use_src && dst->devpal && dst->bpp == 8 && src->bpp <= 8) {
        pal_xlat(ddc, src, lut8buf);
        lut8 = lut8buf;
    }
    bool fast8 = r8 == 0xCC && use_src && dst->devpal && dst->bpp == 8 && fast32_src_ok(src) &&
                 (bound.right - bound.left) <= 4096;
    for (int i = 0; i < clip->n; i++) {
        RECT c;
        if (!IntersectRect(&c, &bound, &clip->r[i]))
            continue;
        /* fast path: plain 32bpp copy, no scaling or mirroring */
        if (r8 == 0xCC && use_src && !stretch && !mirror_x && !mirror_y && dst->bpp == 32 && src->bpp == 32 &&
            (!src->masks[0] || src->masks[0] == 0xFF0000)) {
            int x0 = c.left, x1 = c.right;
            int ox = sx + (x0 - a.x);
            if (ox < 0) { x0 -= ox; ox = 0; }
            if (ox + (x1 - x0) > src->w) x1 = x0 + (src->w - ox);
            if (x1 <= x0)
                continue;
            for (int y = c.top; y < c.bottom; y++) {
                int yy = sy + (y - a.y);
                if (yy < 0 || yy >= src->h)
                    continue;
                memcpy((u32 *)(dst->bits + y * dst->stride) + x0, (u32 *)(src->bits + yy * src->stride) + ox,
                       (x1 - x0) * 4);
            }
            continue;
        }
        if (fast32) {
            fast32_rect(dst, src, &c, a, sx, sy, sw, sh, DW, DH, stretch, mirror_x, mirror_y, lut);
            continue;
        }
        if (fast8) {
            fast8_rect(dst, src, &c, a, sx, sy, sw, sh, DW, DH, stretch, mirror_x, mirror_y, lut8);
            continue;
        }
        /* fast path: solid pattern fill */
        if (!use_src && pat_is_solid && (r8 == 0xF0 || r8 == 0x0F || r8 == 0x5A)) {
            for (int y = c.top; y < c.bottom; y++)
                surf_hline(dst, c.left, c.right, y, r8 == 0x0F ? (~pat_solid & m) : pat_solid,
                           r8 == 0x5A ? R2_XORPEN : R2_COPYPEN);
            continue;
        }
        if (!use_src && !use_pat && (r8 == 0x00 || r8 == 0xFF || r8 == 0x55)) {
            u32 v = r8 == 0x00 ? color_to_pixel(ddc, dst, 0) : color_to_pixel(ddc, dst, RGB(255, 255, 255));
            for (int y = c.top; y < c.bottom; y++)
                surf_hline(dst, c.left, c.right, y, r8 == 0x55 ? 0xFFFFFFFF : v, r8 == 0x55 ? R2_NOT : R2_COPYPEN);
            continue;
        }
        for (int y = c.top; y < c.bottom; y++) {
            int ry = y - a.y;
            int yy = use_src ? (stretch ? (int)((long long)ry * sh / DH) : ry) : 0;
            if (mirror_y)
                yy = sh - 1 - yy;
            yy += sy;
            if (use_src && (yy < 0 || yy >= src->h))
                continue;
            for (int x = c.left; x < c.right; x++) {
                int rx = x - a.x;
                u32 s = 0, p = 0, d = 0;
                if (use_src) {
                    int xx = stretch ? (int)((long long)rx * sw / DW) : rx;
                    if (mirror_x)
                        xx = sw - 1 - xx;
                    xx += sx;
                    if (xx < 0 || xx >= src->w)
                        continue;
                    s = convert(ddc, dst, src, sdc, xx, yy, lut8);
                }
                if (use_pat)
                    p = pat_is_solid ? pat_solid : brush_pixel(ddc, dst, x, y);
                if (r8 == 0xCC) {
                    surf_put(dst, x, y, s);
                    continue;
                }
                d = surf_get(dst, x, y);
                surf_put(dst, x, y, rop3_apply(rop, d, s, p) & m);
            }
        }
    }
    if (tmpbuf)
        HeapFree(GetProcessHeap(), 0, tmpbuf);
    surf_mark_dirty(dst, bound.left, bound.top, bound.right, bound.bottom);
}

static bool src_setup(DC *sdc, int sx, int sy, int sw, int sh, SURF **s, int *psx, int *psy, int *psw, int *psh)
{
    if (!sdc)
        return false;
    dc_update_clip(sdc);
    POINT a = { sx, sy }, b = { sx + sw, sy + sh };
    lp_to_dp(sdc, &a);
    lp_to_dp(sdc, &b);
    *s = sdc->surf;
    *psx = a.x + sdc->origin.x;
    *psy = a.y + sdc->origin.y;
    *psw = b.x - a.x;
    *psh = b.y - a.y;
    return *s != NULL;
}

BOOL WINAPI BitBlt(HDC hd, int x, int y, int w, int h, HDC hs, int sx, int sy, DWORD rop)
{
    LOCK();
    DC *dd = dc_get(hd);
    DC *sd = hs ? dc_get(hs) : NULL;
    if (!dd) {
        UNLOCK();
        return FALSE;
    }
    SURF *src = NULL;
    int psx = 0, psy = 0, psw = w, psh = h;
    if (rop_uses_src(rop)) {
        if (!src_setup(sd, sx, sy, w, h, &src, &psx, &psy, &psw, &psh)) {
            UNLOCK();
            return FALSE;
        }
        /* BitBlt never stretches: device sizes of the destination rule */
        POINT a = { x, y }, b = { x + w, y + h };
        lp_to_dp(dd, &a);
        lp_to_dp(dd, &b);
        if (psw != b.x - a.x)
            psw = b.x - a.x;
        if (psh != b.y - a.y)
            psh = b.y - a.y;
    }
    blit_generic(dd, x, y, w, h, src, sd, psx, psy, psw, psh, rop, FALSE, FALSE);
    UNLOCK();
    return TRUE;
}

BOOL WINAPI StretchBlt(HDC hd, int x, int y, int w, int h, HDC hs, int sx, int sy, int sw, int sh, DWORD rop)
{
    LOCK();
    DC *dd = dc_get(hd);
    DC *sd = hs ? dc_get(hs) : NULL;
    if (!dd) {
        UNLOCK();
        return FALSE;
    }
    SURF *src = NULL;
    int psx = 0, psy = 0, psw = sw, psh = sh;
    if (rop_uses_src(rop) && !src_setup(sd, sx, sy, sw, sh, &src, &psx, &psy, &psw, &psh)) {
        UNLOCK();
        return FALSE;
    }
    blit_generic(dd, x, y, w, h, src, sd, psx, psy, psw, psh, rop, FALSE, FALSE);
    UNLOCK();
    return TRUE;
}

BOOL WINAPI PatBlt(HDC hd, int x, int y, int w, int h, DWORD rop)
{
    LOCK();
    DC *dd = dc_get(hd);
    if (dd)
        blit_generic(dd, x, y, w, h, NULL, NULL, 0, 0, 0, 0, rop, FALSE, FALSE);
    UNLOCK();
    return dd != NULL;
}

BOOL WINAPI MaskBlt(HDC hd, int x, int y, int w, int h, HDC hs, int sx, int sy, HBITMAP mask, int mx, int my,
                    DWORD rop)
{
    if (!mask)
        return BitBlt(hd, x, y, w, h, hs, sx, sy, rop & 0xFFFFFF);
    /* foreground rop where the mask is 1, background rop where it is 0 */
    LOCK();
    DC *dd = dc_get(hd), *sd = hs ? dc_get(hs) : NULL;
    GOBJ *mo = gdi_get(mask, GT_BITMAP);
    if (!dd || !mo) {
        UNLOCK();
        return FALSE;
    }
    DWORD fg = rop & 0x00FFFFFF, bg = ((rop >> 8) & 0x00FF0000) | (rop & 0xFFFF);
    SURF *ms = &mo->u.bmp->s;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            int mxx = mx + i, myy = my + j;
            bool on = mxx >= 0 && myy >= 0 && mxx < ms->w && myy < ms->h && surf_get(ms, mxx, myy);
            SURF *src = NULL;
            int psx = 0, psy = 0, psw = 1, psh = 1;
            DWORD r = on ? fg : bg;
            if (rop_uses_src(r) && !src_setup(sd, sx + i, sy + j, 1, 1, &src, &psx, &psy, &psw, &psh))
                continue;
            blit_generic(dd, x + i, y + j, 1, 1, src, sd, psx, psy, 1, 1, r, FALSE, FALSE);
        }
    UNLOCK();
    return TRUE;
}

BOOL WINAPI PlgBlt(HDC hd, const POINT *pts, HDC hs, int sx, int sy, int w, int h, HBITMAP mask, int mx, int my)
{
    return StretchBlt(hd, pts[0].x, pts[0].y, pts[1].x - pts[0].x, pts[2].y - pts[0].y, hs, sx, sy, w, h, SRCCOPY);
}

/* transparent blit (msimg32 / Win98, some apps probe for it) */
BOOL WINAPI GdiTransparentBlt(HDC hd, int x, int y, int w, int h, HDC hs, int sx, int sy, int sw, int sh, UINT key)
{
    LOCK();
    DC *dd = dc_get(hd), *sd = dc_get(hs);
    if (!dd || !sd) {
        UNLOCK();
        return FALSE;
    }
    SURF *src;
    int psx, psy, psw, psh;
    src_setup(sd, sx, sy, sw, sh, &src, &psx, &psy, &psw, &psh);
    POINT a = { x, y };
    lp_to_dp(dd, &a);
    a.x += dd->origin.x;
    a.y += dd->origin.y;
    dc_update_clip(dd);
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            int xx = psx + i * psw / w, yy = psy + j * psh / h;
            if (xx < 0 || yy < 0 || xx >= src->w || yy >= src->h)
                continue;
            COLORREF c = surf_color(src, xx, yy);
            if ((c & 0xFFFFFF) == (key & 0xFFFFFF))
                continue;
            int px = a.x + i, py = a.y + j;
            if (InfRgnPtIn(dd->eff, px, py))
                surf_put(dd->surf, px, py, color_to_pixel(dd, dd->surf, c));
        }
    surf_mark_dirty(dd->surf, a.x, a.y, a.x + w, a.y + h);
    UNLOCK();
    return TRUE;
}

/* for USER: copy screen pixels when a window moves, clipped to `clip` */
void WINAPI InfBlitSurface(SURF *dst, int dx, int dy, SURF *src, int sx, int sy, int w, int h, const RGN *clip)
{
    /* the screen is 32 bpp, or 8 bpp in the 256-colour mode */
    int bytes = dst->bpp / 8;
    if (dst->bpp != src->bpp || (bytes != 4 && bytes != 1) || w <= 0 || h <= 0)
        return;
    u8 *tmp = HeapAlloc(GetProcessHeap(), 0, w * h * bytes);
    if (!tmp)
        return;
    for (int y = 0; y < h; y++) {
        int yy = sy + y;
        u8 *t = tmp + y * w * bytes;
        if (yy < 0 || yy >= src->h) {
            memset(t, 0, w * bytes);
            continue;
        }
        const u8 *row = src->bits + yy * src->stride;
        for (int x = 0; x < w; x++) {
            int xx = sx + x;
            if (bytes == 4)
                ((u32 *)t)[x] = (xx >= 0 && xx < src->w) ? ((const u32 *)row)[xx] : 0;
            else
                t[x] = (xx >= 0 && xx < src->w) ? row[xx] : 0;
        }
    }
    for (int i = 0; i < clip->n; i++) {
        RECT c, d = { dx, dy, dx + w, dy + h };
        if (!IntersectRect(&c, &d, &clip->r[i]))
            continue;
        for (int y = c.top; y < c.bottom; y++)
            memcpy(dst->bits + y * dst->stride + c.left * bytes, tmp + ((y - dy) * w + (c.left - dx)) * bytes,
                   (c.right - c.left) * bytes);
        surf_mark_dirty(dst, c.left, c.top, c.right, c.bottom);
    }
    HeapFree(GetProcessHeap(), 0, tmp);
}
