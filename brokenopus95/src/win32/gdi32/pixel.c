/* Pixels, colours, raster operations and brush patterns for every surface
 * format GDI supports (1, 4, 8, 16, 24 and 32 bits per pixel). */
#include "gdi.h"

u32 surf_get(SURF *s, int x, int y)
{
    u8 *row = s->bits + y * s->stride;
    switch (s->bpp) {
    case 32: return ((u32 *)row)[x];
    case 24: return row[x * 3] | (row[x * 3 + 1] << 8) | (row[x * 3 + 2] << 16);
    case 16: return ((u16 *)row)[x];
    case 8: return row[x];
    case 4: return (x & 1) ? (row[x >> 1] & 15) : (row[x >> 1] >> 4);
    case 1: return (row[x >> 3] >> (7 - (x & 7))) & 1;
    }
    return 0;
}

void surf_put(SURF *s, int x, int y, u32 p)
{
    u8 *row = s->bits + y * s->stride;
    switch (s->bpp) {
    case 32: ((u32 *)row)[x] = p; break;
    case 24:
        row[x * 3] = p;
        row[x * 3 + 1] = p >> 8;
        row[x * 3 + 2] = p >> 16;
        break;
    case 16: ((u16 *)row)[x] = (u16)p; break;
    case 8: row[x] = (u8)p; break;
    case 4:
        if (x & 1)
            row[x >> 1] = (row[x >> 1] & 0xF0) | (p & 15);
        else
            row[x >> 1] = (row[x >> 1] & 0x0F) | ((p & 15) << 4);
        break;
    case 1:
        if (p & 1)
            row[x >> 3] |= 0x80 >> (x & 7);
        else
            row[x >> 3] &= ~(0x80 >> (x & 7));
        break;
    }
}

static int nearest_pal(const RGBQUAD *pal, int n, int r, int g, int b)
{
    int best = 0, bd = 0x7FFFFFFF;
    for (int i = 0; i < n; i++) {
        int dr = pal[i].rgbRed - r, dg = pal[i].rgbGreen - g, db = pal[i].rgbBlue - b;
        int d = dr * dr * 3 + dg * dg * 4 + db * db * 2;
        if (d < bd) {
            bd = d;
            best = i;
            if (!d)
                break;
        }
    }
    return best;
}

static COLORREF resolve(DC *dc, COLORREF c)
{
    if ((c >> 24) == 1) {
        /* PALETTEINDEX */
        GOBJ *o = dc ? gdi_get(dc->palette, GT_PALETTE) : NULL;
        int i = c & 0xFFFF;
        if (o && i < o->u.pal->n) {
            PALETTEENTRY *e = &o->u.pal->e[i];
            return RGB(e->peRed, e->peGreen, e->peBlue);
        }
        return 0;
    }
    return c & 0xFFFFFF;
}

u32 color_to_pixel(DC *dc, SURF *s, COLORREF c)
{
    if (s->devpal && s->bpp == 8)
        return pal_color_to_index(dc, c);       /* the 256-colour screen: through the palettes */
    c = resolve(dc, c);
    int r = GetRValue(c), g = GetGValue(c), b = GetBValue(c);
    switch (s->bpp) {
    case 32:
    case 24:
        return (r << 16) | (g << 8) | b;
    case 16:
        if (s->masks[1] == 0x07E0)
            return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
        return ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3);
    case 1: {
        /* monochrome: exact match of the background colour, else brightness */
        if (s->ncolors >= 2) {
            return nearest_pal(s->pal, 2, r, g, b);
        }
        return (r + g + b) >= 3 * 128 ? 1 : 0;
    }
    default:
        return nearest_pal(s->pal, s->ncolors ? s->ncolors : 1, r, g, b);
    }
}

COLORREF pixel_to_color(SURF *s, u32 p)
{
    switch (s->bpp) {
    case 32:
    case 24:
        return RGB((p >> 16) & 0xFF, (p >> 8) & 0xFF, p & 0xFF);
    case 16:
        if (s->masks[1] == 0x07E0) {
            int r = (p >> 11) & 31, g = (p >> 5) & 63, b = p & 31;
            return RGB((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2));
        } else {
            int r = (p >> 10) & 31, g = (p >> 5) & 31, b = p & 31;
            return RGB((r << 3) | (r >> 2), (g << 3) | (g >> 2), (b << 3) | (b >> 2));
        }
    case 1:
        if (s->ncolors >= 2)
            return RGB(s->pal[p & 1].rgbRed, s->pal[p & 1].rgbGreen, s->pal[p & 1].rgbBlue);
        return (p & 1) ? RGB(255, 255, 255) : 0;
    default: {
        int i = p & 0xFF;
        const RGBQUAD *pal = surf_palette(s);
        if (s->devpal)
            return RGB(pal[i].rgbRed, pal[i].rgbGreen, pal[i].rgbBlue);
        if (i >= s->ncolors)
            i = 0;
        return RGB(pal[i].rgbRed, pal[i].rgbGreen, pal[i].rgbBlue);
    }
    }
}

u32 rop2_apply(int rop2, u32 p, u32 d)
{
    switch (rop2) {
    case R2_BLACK: return 0;
    case R2_NOTMERGEPEN: return ~(p | d);
    case R2_MASKNOTPEN: return ~p & d;
    case R2_NOTCOPYPEN: return ~p;
    case R2_MASKPENNOT: return p & ~d;
    case R2_NOT: return ~d;
    case R2_XORPEN: return p ^ d;
    case R2_NOTMASKPEN: return ~(p & d);
    case R2_MASKPEN: return p & d;
    case R2_NOTXORPEN: return ~(p ^ d);
    case R2_NOP: return d;
    case R2_MERGENOTPEN: return ~p | d;
    case R2_COPYPEN: return p;
    case R2_MERGEPENNOT: return p | ~d;
    case R2_MERGEPEN: return p | d;
    case R2_WHITE: return 0xFFFFFFFF;
    }
    return p;
}

u32 rop3_apply(u32 rop, u32 d, u32 s, u32 p)
{
    u32 r = 0;
    rop = (rop >> 16) & 0xFF;
    if (rop & 0x01) r |= ~p & ~s & ~d;
    if (rop & 0x02) r |= ~p & ~s & d;
    if (rop & 0x04) r |= ~p & s & ~d;
    if (rop & 0x08) r |= ~p & s & d;
    if (rop & 0x10) r |= p & ~s & ~d;
    if (rop & 0x20) r |= p & ~s & d;
    if (rop & 0x40) r |= p & s & ~d;
    if (rop & 0x80) r |= p & s & d;
    return r;
}

static u32 surf_mask(SURF *s)
{
    switch (s->bpp) {
    case 32: return 0x00FFFFFF;
    case 24: return 0x00FFFFFF;
    case 16: return 0xFFFF;
    case 8: return 0xFF;
    case 4: return 0xF;
    default: return 1;
    }
}

/* horizontal run with a raster op */
void surf_hline(SURF *s, int x0, int x1, int y, u32 pix, int rop2)
{
    if (x0 < 0) x0 = 0;
    if (x1 > s->w) x1 = s->w;
    if (y < 0 || y >= s->h || x0 >= x1)
        return;
    u32 m = surf_mask(s);
    if (rop2 == R2_COPYPEN && s->bpp == 32) {
        u32 *row = (u32 *)(s->bits + y * s->stride);
        for (int x = x0; x < x1; x++)
            row[x] = pix;
        return;
    }
    if (rop2 == R2_COPYPEN && s->bpp == 8) {
        memset(s->bits + y * s->stride + x0, (int)(pix & 0xFF), x1 - x0);
        return;
    }
    if (rop2 == R2_NOP)
        return;
    for (int x = x0; x < x1; x++) {
        u32 d = surf_get(s, x, y);
        surf_put(s, x, y, rop2_apply(rop2, pix, d) & m);
    }
}

/* hatch patterns, 8 rows each, MSB = leftmost */
static const u8 hatches[6][8] = {
    { 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00 },     /* HS_HORIZONTAL */
    { 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08 },     /* HS_VERTICAL */
    { 0x80, 0x40, 0x20, 0x10, 0x08, 0x04, 0x02, 0x01 },     /* HS_FDIAGONAL */
    { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80 },     /* HS_BDIAGONAL */
    { 0x08, 0x08, 0x08, 0xFF, 0x08, 0x08, 0x08, 0x08 },     /* HS_CROSS */
    { 0x81, 0x42, 0x24, 0x18, 0x18, 0x24, 0x42, 0x81 },     /* HS_DIAGCROSS */
};

/* pattern value of the selected brush at surface position (x, y) */
u32 brush_pixel(DC *dc, SURF *s, int x, int y)
{
    GOBJ *o = gdi_get(dc->brush, GT_BRUSH);
    if (!o)
        return color_to_pixel(dc, s, RGB(255, 255, 255));
    BRUSH *b = &o->u.brush;
    int bx = x - dc->origin.x - dc->brushorg.x, by = y - dc->origin.y - dc->brushorg.y;
    switch (b->style) {
    case BS_SOLID:
        if (b->syscolor >= 0)
            return color_to_pixel(dc, s, InfSysColor(b->syscolor));
        return color_to_pixel(dc, s, b->color);
    case BS_HATCHED: {
        int hx = bx & 7, hy = by & 7;
        int h = b->hatch < 6 ? b->hatch : 0;
        bool on = (hatches[h][hy] >> (7 - hx)) & 1;
        return color_to_pixel(dc, s, on ? b->color : dc->bk);
    }
    case BS_PATTERN:
    case BS_DIBPATTERN:
    case BS_DIBPATTERNPT: {
        GOBJ *bo = gdi_get(b->pattern, GT_BITMAP);
        if (!bo)
            return color_to_pixel(dc, s, b->color);
        SURF *ps = &bo->u.bmp->s;
        int px = ((bx % ps->w) + ps->w) % ps->w, py = ((by % ps->h) + ps->h) % ps->h;
        u32 v = surf_get(ps, px, py);
        if (ps->bpp == 1 && b->style == BS_PATTERN && ps->ncolors < 2)
            return color_to_pixel(dc, s, v ? dc->bk : dc->text);
        return color_to_pixel(dc, s, pixel_to_color(ps, v));
    }
    default:
        return 0;
    }
}

bool brush_is_null(DC *dc)
{
    GOBJ *o = gdi_get(dc->brush, GT_BRUSH);
    return !o || o->u.brush.style == BS_NULL;
}

bool brush_is_solid(DC *dc, u32 *pix)
{
    GOBJ *o = gdi_get(dc->brush, GT_BRUSH);
    if (!o || o->u.brush.style != BS_SOLID)
        return false;
    *pix = brush_pixel(dc, dc->surf, 0, 0);
    return true;
}

/* fill a rectangle (surface coordinates) with a colour or the brush, clipped */
void dc_fill_rect(DC *dc, const RECT *rc, int use_brush, u32 pix, int rop2)
{
    SURF *s = dc->surf;
    if (!s)
        return;
    dc_update_clip(dc);
    RGN *clip = dc->eff;
    RECT r = *rc;
    if (!IntersectRect(&r, &r, &clip->box))
        return;
    u32 solid = pix;
    bool is_solid = !use_brush || brush_is_solid(dc, &solid);
    if (use_brush && brush_is_null(dc))
        return;
    for (int i = 0; i < clip->n; i++) {
        RECT c;
        if (!IntersectRect(&c, &r, &clip->r[i]))
            continue;
        if (is_solid) {
            if (s->bpp == 32 && rop2 == R2_COPYPEN) {
                for (int y = c.top; y < c.bottom; y++) {
                    u32 *row = (u32 *)(s->bits + y * s->stride);
                    for (int x = c.left; x < c.right; x++)
                        row[x] = solid;
                }
            } else {
                for (int y = c.top; y < c.bottom; y++)
                    surf_hline(s, c.left, c.right, y, solid, rop2);
            }
        } else {
            u32 m = s->bpp == 32 ? 0xFFFFFF : (1u << s->bpp) - 1;
            for (int y = c.top; y < c.bottom; y++)
                for (int x = c.left; x < c.right; x++) {
                    u32 p = brush_pixel(dc, s, x, y);
                    if (rop2 == R2_COPYPEN)
                        surf_put(s, x, y, p);
                    else
                        surf_put(s, x, y, rop2_apply(rop2, p, surf_get(s, x, y)) & m);
                }
        }
    }
    surf_mark_dirty(s, r.left, r.top, r.right, r.bottom);
}

/* one span of a filled shape using the brush (surface coordinates), clipped */
void dc_fill_spans_brush(DC *dc, int y, int x0, int x1, int rop2)
{
    RECT r = { x0, y, x1, y + 1 };
    dc_fill_rect(dc, &r, 1, 0, rop2);
}
