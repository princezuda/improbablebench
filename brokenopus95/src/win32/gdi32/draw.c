/* Lines, shapes, polygons, arcs, flood fill and paths. */
#include "gdi.h"

/* ------------------------------------------------------------------ x87 maths */
static double f_sin(double x) { double r; __asm__("fsin" : "=t"(r) : "0"(x)); return r; }
static double f_cos(double x) { double r; __asm__("fcos" : "=t"(r) : "0"(x)); return r; }
static double f_sqrt(double x) { double r; __asm__("fsqrt" : "=t"(r) : "0"(x)); return r; }
static double f_atan2(double y, double x) { double r; __asm__("fpatan" : "=t"(r) : "0"(x), "u"(y) : "st(1)"); return r; }
#define PI 3.14159265358979323846
static void InflateRect_(RECT *r, int dx, int dy)
{
    r->left -= dx;
    r->right += dx;
    r->top -= dy;
    r->bottom += dy;
}
static int iround(double v) { return v < 0 ? (int)(v - 0.5) : (int)(v + 0.5); }

/* ------------------------------------------------------------------ clipping helpers */
static inline bool clip_pt(DC *dc, int x, int y)
{
    RGN *g = dc->eff;
    if (x < g->box.left || x >= g->box.right || y < g->box.top || y >= g->box.bottom)
        return false;
    if (g->n == 1)
        return true;
    return InfRgnPtIn(g, x, y);
}

static void to_surface(DC *dc, int x, int y, int *sx, int *sy)
{
    POINT p = { x, y };
    lp_to_dp(dc, &p);
    *sx = p.x + dc->origin.x;
    *sy = p.y + dc->origin.y;
}

typedef struct {
    DC *dc;
    SURF *s;
    u32 pix, bkpix;
    int rop2;
    int style, width;
    bool opaque;
    int pattern_pos;
    int minx, miny, maxx, maxy;
} PENCTX;

static bool pen_setup(DC *dc, PENCTX *pc)
{
    GOBJ *o = gdi_get(dc->pen, -1);
    if (!o || (o->type != GT_PEN && o->type != GT_EXTPEN))
        return false;
    PEN *p = &o->u.pen;
    if (p->style == PS_NULL)
        return false;
    dc_update_clip(dc);
    pc->dc = dc;
    pc->s = dc->surf;
    pc->pix = color_to_pixel(dc, dc->surf, p->color);
    pc->bkpix = color_to_pixel(dc, dc->surf, dc->bk);
    pc->rop2 = dc->rop2;
    pc->style = p->style;
    pc->width = p->width <= 1 ? 1 : lx_to_dx(dc, p->width);
    if (pc->width < 1)
        pc->width = 1;
    if (pc->width > 1)
        pc->style = PS_SOLID;   /* wide pens are always solid on Windows 95 */
    pc->opaque = dc->bkmode == OPAQUE;
    pc->pattern_pos = 0;
    pc->minx = pc->miny = 0x7FFFFFFF;
    pc->maxx = pc->maxy = -0x7FFFFFFF;
    return true;
}

static void plot(PENCTX *pc, int x, int y, u32 pix)
{
    if (!clip_pt(pc->dc, x, y))
        return;
    SURF *s = pc->s;
    if (pc->rop2 == R2_COPYPEN)
        surf_put(s, x, y, pix);
    else {
        u32 m = s->bpp >= 24 ? 0xFFFFFF : (1u << s->bpp) - 1;
        surf_put(s, x, y, rop2_apply(pc->rop2, pix, surf_get(s, x, y)) & m);
    }
    if (x < pc->minx) pc->minx = x;
    if (y < pc->miny) pc->miny = y;
    if (x > pc->maxx) pc->maxx = x;
    if (y > pc->maxy) pc->maxy = y;
}

static const u8 dash_patterns[5][24] = {
    { 1 },                                                                  /* solid */
    { 18, 6, 0 },                                                           /* dash */
    { 3, 3, 0 },                                                            /* dot */
    { 9, 6, 3, 6, 0 },                                                      /* dashdot */
    { 9, 3, 3, 3, 3, 3, 0 },                                                /* dashdotdot */
};

static bool pattern_on(PENCTX *pc)
{
    if (pc->style == PS_SOLID || pc->style == PS_INSIDEFRAME || pc->style > PS_DASHDOTDOT)
        return true;
    const u8 *pat = dash_patterns[pc->style];
    int total = 0;
    for (int i = 0; pat[i]; i++)
        total += pat[i];
    int pos = pc->pattern_pos % total;
    pc->pattern_pos++;
    for (int i = 0; pat[i]; i++) {
        if (pos < pat[i])
            return !(i & 1);
        pos -= pat[i];
    }
    return true;
}

static void pen_point(PENCTX *pc, int x, int y)
{
    bool on = pattern_on(pc);
    if (!on) {
        if (pc->opaque)
            plot(pc, x, y, pc->bkpix);
        return;
    }
    if (pc->width == 1) {
        plot(pc, x, y, pc->pix);
        return;
    }
    int h = pc->width / 2;
    for (int dy = -h; dy < pc->width - h; dy++)
        for (int dx = -h; dx < pc->width - h; dx++)
            if (dx * dx + dy * dy <= (h + 1) * (h + 1) - 1 || pc->width <= 3)
                plot(pc, x + dx, y + dy, pc->pix);
}

/* Bresenham, excluding the end point (as LineTo does) */
static void raster_line(PENCTX *pc, int x0, int y0, int x1, int y1, bool last)
{
    int dx = iabs(x1 - x0), dy = -iabs(y1 - y0);
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    /* guard against absurd coordinates */
    if (dx > 65536 || -dy > 65536)
        return;
    for (;;) {
        if (x0 == x1 && y0 == y1) {
            if (last)
                pen_point(pc, x0, y0);
            break;
        }
        pen_point(pc, x0, y0);
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

static void pen_done(PENCTX *pc)
{
    if (pc->minx <= pc->maxx)
        surf_mark_dirty(pc->s, pc->minx, pc->miny, pc->maxx + 1, pc->maxy + 1);
}

/* ------------------------------------------------------------------ paths (recording) */
typedef struct PATH {
    POINT *pts;
    BYTE *types;
    int n, cap;
    bool open;
} PATH;
static PATH *dc_path(DC *dc);
static void path_add(DC *dc, int x, int y, BYTE type);

/* ------------------------------------------------------------------ lines */
BOOL WINAPI LineTo(HDC h, int x, int y)
{
    LOCK();
    DC *dc = dc_get(h);
    if (!dc) {
        UNLOCK();
        return FALSE;
    }
    if (dc_path(dc)) {
        path_add(dc, x, y, PT_LINETO);
        dc->cur.x = x;
        dc->cur.y = y;
        UNLOCK();
        return TRUE;
    }
    PENCTX pc;
    if (pen_setup(dc, &pc)) {
        int x0, y0, x1, y1;
        to_surface(dc, dc->cur.x, dc->cur.y, &x0, &y0);
        to_surface(dc, x, y, &x1, &y1);
        raster_line(&pc, x0, y0, x1, y1, false);
        pen_done(&pc);
    }
    dc->cur.x = x;
    dc->cur.y = y;
    UNLOCK();
    return TRUE;
}

BOOL WINAPI Polyline(HDC h, const POINT *p, int n)
{
    LOCK();
    DC *dc = dc_get(h);
    if (!dc || n < 2) {
        UNLOCK();
        return dc != NULL;
    }
    if (dc_path(dc)) {
        path_add(dc, p[0].x, p[0].y, PT_MOVETO);
        for (int i = 1; i < n; i++)
            path_add(dc, p[i].x, p[i].y, PT_LINETO);
        UNLOCK();
        return TRUE;
    }
    PENCTX pc;
    if (pen_setup(dc, &pc)) {
        for (int i = 0; i + 1 < n; i++) {
            int x0, y0, x1, y1;
            to_surface(dc, p[i].x, p[i].y, &x0, &y0);
            to_surface(dc, p[i + 1].x, p[i + 1].y, &x1, &y1);
            raster_line(&pc, x0, y0, x1, y1, false);
        }
        pen_done(&pc);
    }
    UNLOCK();
    return TRUE;
}

BOOL WINAPI PolylineTo(HDC h, const POINT *p, DWORD n)
{
    DC *dc = dc_get(h);
    if (!dc)
        return FALSE;
    for (DWORD i = 0; i < n; i++)
        LineTo(h, p[i].x, p[i].y);
    return TRUE;
}

BOOL WINAPI PolyPolyline(HDC h, const POINT *p, const DWORD *counts, DWORD n)
{
    for (DWORD i = 0; i < n; i++) {
        Polyline(h, p, counts[i]);
        p += counts[i];
    }
    return TRUE;
}

BOOL WINAPI SetPixelV(HDC h, int x, int y, COLORREF c)
{
    LOCK();
    DC *dc = dc_get(h);
    if (dc && dc->surf) {
        dc_update_clip(dc);
        int sx, sy;
        to_surface(dc, x, y, &sx, &sy);
        if (clip_pt(dc, sx, sy)) {
            surf_put(dc->surf, sx, sy, color_to_pixel(dc, dc->surf, c));
            surf_mark_dirty(dc->surf, sx, sy, sx + 1, sy + 1);
        }
    }
    UNLOCK();
    return dc != NULL;
}

COLORREF WINAPI SetPixel(HDC h, int x, int y, COLORREF c)
{
    SetPixelV(h, x, y, c);
    return c & 0xFFFFFF;
}

COLORREF surf_color(SURF *s, int x, int y);

COLORREF WINAPI GetPixel(HDC h, int x, int y)
{
    LOCK();
    DC *dc = dc_get(h);
    COLORREF r = CLR_INVALID;
    if (dc && dc->surf) {
        dc_update_clip(dc);
        int sx, sy;
        to_surface(dc, x, y, &sx, &sy);
        if (sx >= 0 && sy >= 0 && sx < dc->surf->w && sy < dc->surf->h && InfRgnPtIn(dc->vis, sx, sy)) {
            SURF *s = dc->surf;
            if (s->bpp == 1 && s->ncolors < 2)
                r = surf_get(s, sx, sy) ? RGB(255, 255, 255) : 0;
            else
                r = surf_color(s, sx, sy);
        }
    }
    UNLOCK();
    return r;
}

/* ------------------------------------------------------------------ polygon scan conversion */
int poly_spans(const POINT *pts, const int *counts, int npolys, int mode, int y, int *xs, int max)
{
    int n = 0;
    struct { int x; int dir; } isect[512];
    double fy = y + 0.5;
    int base = 0;
    for (int p = 0; p < npolys; p++) {
        int c = counts[p];
        for (int i = 0; i < c; i++) {
            const POINT *a = &pts[base + i], *b = &pts[base + (i + 1) % c];
            if (a->y == b->y)
                continue;
            int dir = a->y < b->y ? 1 : -1;
            const POINT *lo = dir > 0 ? a : b, *hi = dir > 0 ? b : a;
            if (fy < lo->y || fy >= hi->y)
                continue;
            double x = lo->x + (fy - lo->y) * (double)(hi->x - lo->x) / (double)(hi->y - lo->y);
            if (n < 512) {
                isect[n].x = iround(x);
                isect[n].dir = dir;
                n++;
            }
        }
        base += c;
    }
    /* sort intersections by x */
    for (int i = 1; i < n; i++) {
        int j = i;
        while (j > 0 && isect[j - 1].x > isect[j].x) {
            int tx = isect[j].x, td = isect[j].dir;
            isect[j] = isect[j - 1];
            isect[j - 1].x = tx;
            isect[j - 1].dir = td;
            j--;
        }
    }
    int out = 0;
    if (mode == WINDING) {
        int wind = 0;
        for (int i = 0; i < n; i++) {
            int before = wind;
            wind += isect[i].dir;
            if (before == 0 && wind != 0 && out + 1 < max)
                xs[out++] = isect[i].x;
            else if (before != 0 && wind == 0 && out < max)
                xs[out++] = isect[i].x;
        }
        if (out & 1)
            out--;
    } else {
        for (int i = 0; i + 1 < n && out + 1 < max; i += 2) {
            xs[out++] = isect[i].x;
            xs[out++] = isect[i + 1].x;
        }
    }
    return out;
}

static void fill_polys(DC *dc, POINT *sp, const int *counts, int npolys)
{
    if (brush_is_null(dc))
        return;
    int total = 0;
    for (int i = 0; i < npolys; i++)
        total += counts[i];
    int miny = 0x7FFFFFFF, maxy = -0x7FFFFFFF;
    for (int i = 0; i < total; i++) {
        if (sp[i].y < miny) miny = sp[i].y;
        if (sp[i].y > maxy) maxy = sp[i].y;
    }
    dc_update_clip(dc);
    if (miny < dc->eff->box.top) miny = dc->eff->box.top;
    if (maxy > dc->eff->box.bottom) maxy = dc->eff->box.bottom;
    int xs[512];
    for (int y = miny; y < maxy; y++) {
        int n = poly_spans(sp, counts, npolys, dc->polyfill, y, xs, 512);
        for (int i = 0; i + 1 < n; i += 2)
            if (xs[i + 1] > xs[i])
                dc_fill_spans_brush(dc, y, xs[i], xs[i + 1], dc->rop2);
    }
}

static void outline_polys(DC *dc, POINT *sp, const int *counts, int npolys)
{
    PENCTX pc;
    if (!pen_setup(dc, &pc))
        return;
    int base = 0;
    for (int p = 0; p < npolys; p++) {
        int c = counts[p];
        for (int i = 0; i < c; i++)
            raster_line(&pc, sp[base + i].x, sp[base + i].y, sp[base + (i + 1) % c].x, sp[base + (i + 1) % c].y,
                        false);
        base += c;
    }
    pen_done(&pc);
}

BOOL WINAPI PolyPolygon(HDC h, const POINT *p, const INT *counts, int npolys)
{
    LOCK();
    DC *dc = dc_get(h);
    if (!dc) {
        UNLOCK();
        return FALSE;
    }
    int total = 0;
    for (int i = 0; i < npolys; i++)
        total += counts[i];
    if (dc_path(dc)) {
        const POINT *q = p;
        for (int k = 0; k < npolys; k++) {
            for (int i = 0; i < counts[k]; i++)
                path_add(dc, q[i].x, q[i].y, i == 0 ? PT_MOVETO : (i == counts[k] - 1 ? PT_LINETO | PT_CLOSEFIGURE
                                                                                       : PT_LINETO));
            q += counts[k];
        }
        UNLOCK();
        return TRUE;
    }
    POINT *sp = HeapAlloc(GetProcessHeap(), 0, (total + 1) * sizeof(POINT));
    for (int i = 0; i < total; i++)
        to_surface(dc, p[i].x, p[i].y, (int *)&sp[i].x, (int *)&sp[i].y);
    fill_polys(dc, sp, counts, npolys);
    outline_polys(dc, sp, counts, npolys);
    HeapFree(GetProcessHeap(), 0, sp);
    UNLOCK();
    return TRUE;
}

BOOL WINAPI Polygon(HDC h, const POINT *p, int n)
{
    if (n < 2)
        return FALSE;
    INT c = n;
    return PolyPolygon(h, p, &c, 1);
}

/* ------------------------------------------------------------------ rectangles and ellipses */
static void norm_rect(DC *dc, int l, int t, int r, int b, RECT *out)
{
    int x0, y0, x1, y1;
    to_surface(dc, l, t, &x0, &y0);
    to_surface(dc, r, b, &x1, &y1);
    SetRect(out, imin(x0, x1), imin(y0, y1), imax(x0, x1), imax(y0, y1));
}

BOOL WINAPI Rectangle(HDC h, int l, int t, int r, int b)
{
    LOCK();
    DC *dc = dc_get(h);
    if (!dc) {
        UNLOCK();
        return FALSE;
    }
    if (dc_path(dc)) {
        path_add(dc, l, t, PT_MOVETO);
        path_add(dc, r, t, PT_LINETO);
        path_add(dc, r, b, PT_LINETO);
        path_add(dc, l, b, PT_LINETO | PT_CLOSEFIGURE);
        UNLOCK();
        return TRUE;
    }
    RECT rc;
    norm_rect(dc, l, t, r, b, &rc);
    GOBJ *po = gdi_get(dc->pen, -1);
    bool has_pen = po && po->u.pen.style != PS_NULL;
    RECT in = rc;
    if (has_pen)
        InflateRect_(&in, -1, -1);
    else {
        /* with a null pen the rectangle is one pixel smaller */
        in.right--;
        in.bottom--;
    }
    if (in.right > in.left && in.bottom > in.top && !brush_is_null(dc))
        dc_fill_rect(dc, &in, 1, 0, dc->rop2);
    if (has_pen) {
        PENCTX pc;
        if (pen_setup(dc, &pc)) {
            int x1 = rc.right - 1, y1 = rc.bottom - 1;
            if (pc.width > 1 && po->u.pen.style == PS_INSIDEFRAME) {
                /* keep a wide frame inside the rectangle */
            }
            raster_line(&pc, rc.left, rc.top, x1, rc.top, false);
            raster_line(&pc, x1, rc.top, x1, y1, false);
            raster_line(&pc, x1, y1, rc.left, y1, false);
            raster_line(&pc, rc.left, y1, rc.left, rc.top, false);
            pen_done(&pc);
        }
    }
    UNLOCK();
    return TRUE;
}

/* span table for an ellipse inscribed in rc: x0[y], x1[y] */
static void ellipse_rows(const RECT *rc, int *x0, int *x1)
{
    int w = rc->right - rc->left, h = rc->bottom - rc->top;
    double a = w / 2.0, b = h / 2.0, cx = rc->left + a;
    for (int y = 0; y < h; y++) {
        double dy = (y + 0.5) - b;
        double v = 1.0 - (dy * dy) / (b * b);
        double half = v > 0 ? a * f_sqrt(v) : 0;
        x0[y] = iround(cx - half);
        x1[y] = iround(cx + half);
    }
}

static void ellipse_outline(PENCTX *pc, const RECT *rc, int *x0, int *x1)
{
    int h = rc->bottom - rc->top;
    int pl = 0, pr = 0;
    for (int y = 0; y < h; y++) {
        int py = rc->top + y;
        int l = x0[y], r = x1[y] - 1;
        if (r < l) {
            int c = (l + r + 1) / 2;
            l = r = c;
        }
        if (y == 0 || y == h - 1) {
            for (int x = l; x <= r; x++)
                pen_point(pc, x, py);
        } else {
            pen_point(pc, l, py);
            if (r != l)
                pen_point(pc, r, py);
        }
        if (y > 0) {
            if (iabs(pl - l) > 1)
                raster_line(pc, pl, py - 1, l, py, false);
            if (iabs(pr - r) > 1)
                raster_line(pc, pr, py - 1, r, py, false);
        }
        pl = l;
        pr = r;
    }
}

BOOL WINAPI Ellipse(HDC h, int l, int t, int r, int b)
{
    LOCK();
    DC *dc = dc_get(h);
    if (!dc) {
        UNLOCK();
        return FALSE;
    }
    RECT rc;
    norm_rect(dc, l, t, r, b, &rc);
    int hh = rc.bottom - rc.top;
    if (hh <= 0 || rc.right <= rc.left || hh > 16384) {
        UNLOCK();
        return TRUE;
    }
    int *x0 = HeapAlloc(GetProcessHeap(), 0, hh * 2 * sizeof(int));
    int *x1 = x0 + hh;
    ellipse_rows(&rc, x0, x1);
    if (!brush_is_null(dc)) {
        dc_update_clip(dc);
        for (int y = 0; y < hh; y++)
            if (x1[y] > x0[y])
                dc_fill_spans_brush(dc, rc.top + y, x0[y], x1[y], dc->rop2);
    }
    PENCTX pc;
    if (pen_setup(dc, &pc)) {
        ellipse_outline(&pc, &rc, x0, x1);
        pen_done(&pc);
    }
    HeapFree(GetProcessHeap(), 0, x0);
    UNLOCK();
    return TRUE;
}

BOOL WINAPI RoundRect(HDC h, int l, int t, int r, int b, int ew, int eh)
{
    LOCK();
    DC *dc = dc_get(h);
    if (!dc) {
        UNLOCK();
        return FALSE;
    }
    RECT rc;
    norm_rect(dc, l, t, r, b, &rc);
    int W = rc.right - rc.left, H = rc.bottom - rc.top;
    ew = iabs(lx_to_dx(dc, ew));
    eh = iabs(ly_to_dy(dc, eh));
    if (ew > W) ew = W;
    if (eh > H) eh = H;
    if (ew < 2 || eh < 2 || H > 16384) {
        UNLOCK();
        return Rectangle(h, l, t, r, b);
    }
    int *x0 = HeapAlloc(GetProcessHeap(), 0, (H + eh) * 2 * sizeof(int));
    int *x1 = x0 + H + eh;
    RECT er = { 0, 0, ew, eh };
    int *e0 = HeapAlloc(GetProcessHeap(), 0, eh * 2 * sizeof(int));
    int *e1 = e0 + eh;
    ellipse_rows(&er, e0, e1);
    int top_h = eh / 2, bot_h = eh - top_h;
    for (int y = 0; y < H; y++) {
        int ey = -1;
        if (y < top_h)
            ey = y;
        else if (y >= H - bot_h)
            ey = eh - (H - y);
        if (ey < 0 || ey >= eh) {
            x0[y] = rc.left;
            x1[y] = rc.right;
        } else {
            x0[y] = rc.left + e0[ey];
            x1[y] = rc.right - (ew - e1[ey]);
        }
    }
    if (!brush_is_null(dc)) {
        dc_update_clip(dc);
        for (int y = 0; y < H; y++)
            if (x1[y] > x0[y])
                dc_fill_spans_brush(dc, rc.top + y, x0[y], x1[y], dc->rop2);
    }
    PENCTX pc;
    if (pen_setup(dc, &pc)) {
        ellipse_outline(&pc, &rc, x0, x1);
        pen_done(&pc);
    }
    HeapFree(GetProcessHeap(), 0, e0);
    HeapFree(GetProcessHeap(), 0, x0);
    UNLOCK();
    return TRUE;
}

/* ------------------------------------------------------------------ arcs */
static double angle_of(double cx, double cy, double x, double y) { return f_atan2(-(y - cy), x - cx); }

static int arc_points(const RECT *rc, int xs, int ys, int xe, int ye, bool ccw, POINT *out, int max)
{
    double cx = (rc->left + rc->right) / 2.0, cy = (rc->top + rc->bottom) / 2.0;
    double a = (rc->right - rc->left) / 2.0, b = (rc->bottom - rc->top) / 2.0;
    double t0 = angle_of(cx, cy, xs, ys), t1 = angle_of(cx, cy, xe, ye);
    if (ccw) {
        while (t1 <= t0)
            t1 += 2 * PI;
    } else {
        while (t1 >= t0)
            t1 -= 2 * PI;
    }
    int n = (int)(iabs((int)((t1 - t0) * (a + b) / 2)) / 2) + 8;
    if (n > max - 1)
        n = max - 1;
    for (int i = 0; i <= n; i++) {
        double t = t0 + (t1 - t0) * i / n;
        out[i].x = iround(cx + a * f_cos(t));
        out[i].y = iround(cy - b * f_sin(t));
    }
    return n + 1;
}

static BOOL arc_common(HDC h, int l, int t, int r, int b, int xs, int ys, int xe, int ye, int kind)
{
    LOCK();
    DC *dc = dc_get(h);
    if (!dc) {
        UNLOCK();
        return FALSE;
    }
    RECT rc;
    norm_rect(dc, l, t, r, b, &rc);
    int sxs, sys, sxe, sye;
    to_surface(dc, xs, ys, &sxs, &sys);
    to_surface(dc, xe, ye, &sxe, &sye);
    static POINT pts[2050];
    int n = arc_points(&rc, sxs, sys, sxe, sye, dc->arcdir == AD_COUNTERCLOCKWISE, pts, 2048);
    if (kind == 2) {
        /* pie: add the centre */
        pts[n].x = (rc.left + rc.right) / 2;
        pts[n].y = (rc.top + rc.bottom) / 2;
        n++;
    }
    if (kind) {
        int c = n;
        fill_polys(dc, pts, &c, 1);
        outline_polys(dc, pts, &c, 1);
    } else {
        PENCTX pc;
        if (pen_setup(dc, &pc)) {
            for (int i = 0; i + 1 < n; i++)
                raster_line(&pc, pts[i].x, pts[i].y, pts[i + 1].x, pts[i + 1].y, false);
            pen_done(&pc);
        }
    }
    UNLOCK();
    return TRUE;
}

BOOL WINAPI Arc(HDC h, int l, int t, int r, int b, int xs, int ys, int xe, int ye)
{
    return arc_common(h, l, t, r, b, xs, ys, xe, ye, 0);
}
BOOL WINAPI Chord(HDC h, int l, int t, int r, int b, int xs, int ys, int xe, int ye)
{
    return arc_common(h, l, t, r, b, xs, ys, xe, ye, 1);
}
BOOL WINAPI Pie(HDC h, int l, int t, int r, int b, int xs, int ys, int xe, int ye)
{
    return arc_common(h, l, t, r, b, xs, ys, xe, ye, 2);
}
BOOL WINAPI ArcTo(HDC h, int l, int t, int r, int b, int xs, int ys, int xe, int ye)
{
    BOOL ok = arc_common(h, l, t, r, b, xs, ys, xe, ye, 0);
    DC *dc = dc_get(h);
    if (dc) {
        dc->cur.x = xe;
        dc->cur.y = ye;
    }
    return ok;
}
BOOL WINAPI AngleArc(HDC h, int x, int y, DWORD r, FLOAT start, FLOAT sweep)
{
    double a0 = start * PI / 180, a1 = (start + sweep) * PI / 180;
    int xs = iround(x + r * f_cos(a0)), ys = iround(y - r * f_sin(a0));
    int xe = iround(x + r * f_cos(a1)), ye = iround(y - r * f_sin(a1));
    LineTo(h, xs, ys);
    return ArcTo(h, x - r, y - r, x + r, y + r, xs, ys, xe, ye);
}

/* ------------------------------------------------------------------ bezier */
static int bezier_flatten(const POINT *p, POINT *out, int max)
{
    int n = 0;
    for (int i = 0; i <= 16 && n < max; i++) {
        double t = i / 16.0, u = 1 - t;
        double x = u * u * u * p[0].x + 3 * u * u * t * p[1].x + 3 * u * t * t * p[2].x + t * t * t * p[3].x;
        double y = u * u * u * p[0].y + 3 * u * u * t * p[1].y + 3 * u * t * t * p[2].y + t * t * t * p[3].y;
        out[n].x = iround(x);
        out[n].y = iround(y);
        n++;
    }
    return n;
}

BOOL WINAPI PolyBezier(HDC h, const POINT *p, DWORD n)
{
    if (n < 4)
        return FALSE;
    POINT seg[17];
    for (DWORD i = 0; i + 3 < n; i += 3) {
        int k = bezier_flatten(p + i, seg, 17);
        Polyline(h, seg, k);
    }
    return TRUE;
}

BOOL WINAPI PolyBezierTo(HDC h, const POINT *p, DWORD n)
{
    DC *dc = dc_get(h);
    if (!dc || n < 3)
        return FALSE;
    POINT q[4];
    q[0] = dc->cur;
    for (DWORD i = 0; i + 2 < n; i += 3) {
        q[1] = p[i];
        q[2] = p[i + 1];
        q[3] = p[i + 2];
        POINT seg[17];
        int k = bezier_flatten(q, seg, 17);
        Polyline(h, seg, k);
        q[0] = q[3];
    }
    dc->cur = q[0];
    return TRUE;
}

BOOL WINAPI PolyDraw(HDC h, const POINT *p, const BYTE *t, int n)
{
    for (int i = 0; i < n; i++) {
        if ((t[i] & ~PT_CLOSEFIGURE) == PT_MOVETO)
            MoveToEx(h, p[i].x, p[i].y, NULL);
        else
            LineTo(h, p[i].x, p[i].y);
    }
    return TRUE;
}

BOOL WINAPI LineDDA(int x0, int y0, int x1, int y1, LINEDDAPROC f, LPARAM d)
{
    int dx = iabs(x1 - x0), dy = -iabs(y1 - y0);
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx + dy;
    for (int guard = 0; guard < 1000000; guard++) {
        if (x0 == x1 && y0 == y1)
            break;
        f(x0, y0, d);
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
    return TRUE;
}

/* ------------------------------------------------------------------ regions as drawing */
static void fill_rgn_with(DC *dc, RGN *g, HBRUSH br, int rop2)
{
    HBRUSH old = dc->brush;
    if (br)
        dc->brush = br;
    RGN *s = InfRgnNew();
    InfRgnCopy(s, g);
    /* region is in logical (== device for MM_TEXT) coordinates */
    InfRgnOffset(s, dc->origin.x - dc->wndorg.x + dc->vporg.x, dc->origin.y - dc->wndorg.y + dc->vporg.y);
    for (int i = 0; i < s->n; i++)
        dc_fill_rect(dc, &s->r[i], 1, 0, rop2);
    InfRgnFree(s);
    dc->brush = old;
}

BOOL WINAPI FillRgn(HDC h, HRGN r, HBRUSH br)
{
    LOCK();
    DC *dc = dc_get(h);
    RGN *g = InfRgnFromHandle(r);
    if (dc && g)
        fill_rgn_with(dc, g, br, R2_COPYPEN);
    UNLOCK();
    return dc && g;
}

BOOL WINAPI PaintRgn(HDC h, HRGN r)
{
    LOCK();
    DC *dc = dc_get(h);
    RGN *g = InfRgnFromHandle(r);
    if (dc && g)
        fill_rgn_with(dc, g, NULL, dc->rop2);
    UNLOCK();
    return dc && g;
}

BOOL WINAPI InvertRgn(HDC h, HRGN r)
{
    LOCK();
    DC *dc = dc_get(h);
    RGN *g = InfRgnFromHandle(r);
    if (dc && g) {
        RGN *s = InfRgnNew();
        InfRgnCopy(s, g);
        InfRgnOffset(s, dc->origin.x, dc->origin.y);
        for (int i = 0; i < s->n; i++)
            dc_fill_rect(dc, &s->r[i], 0, 0xFFFFFFFF, R2_NOT);
        InfRgnFree(s);
    }
    UNLOCK();
    return dc && g;
}

BOOL WINAPI FrameRgn(HDC h, HRGN r, HBRUSH br, int w, int hh)
{
    LOCK();
    DC *dc = dc_get(h);
    RGN *g = InfRgnFromHandle(r);
    if (dc && g) {
        /* frame = region minus region shrunk by (w, h) */
        RGN *inner = InfRgnNew();
        InfRgnCopy(inner, g);
        RGN *t = InfRgnNew();
        InfRgnCopy(t, g);
        InfRgnOffset(t, w, 0);
        InfRgnCombine(inner, inner, t, RGN_AND);
        InfRgnCopy(t, g);
        InfRgnOffset(t, -w, 0);
        InfRgnCombine(inner, inner, t, RGN_AND);
        InfRgnCopy(t, g);
        InfRgnOffset(t, 0, hh);
        InfRgnCombine(inner, inner, t, RGN_AND);
        InfRgnCopy(t, g);
        InfRgnOffset(t, 0, -hh);
        InfRgnCombine(inner, inner, t, RGN_AND);
        InfRgnCombine(t, g, inner, RGN_DIFF);
        fill_rgn_with(dc, t, br, R2_COPYPEN);
        InfRgnFree(t);
        InfRgnFree(inner);
    }
    UNLOCK();
    return dc && g;
}

/* ------------------------------------------------------------------ flood fill */
BOOL WINAPI ExtFloodFill(HDC h, int x, int y, COLORREF c, UINT type)
{
    LOCK();
    DC *dc = dc_get(h);
    if (!dc || !dc->surf) {
        UNLOCK();
        return FALSE;
    }
    dc_update_clip(dc);
    SURF *s = dc->surf;
    int sx, sy;
    to_surface(dc, x, y, &sx, &sy);
    if (!clip_pt(dc, sx, sy)) {
        UNLOCK();
        return FALSE;
    }
    u32 target = color_to_pixel(dc, s, c);
    u32 seed = surf_get(s, sx, sy);
    bool border = type == FLOODFILLBORDER;
    if ((border && seed == target) || (!border && seed != target)) {
        UNLOCK();
        return FALSE;
    }
    /* mark visited pixels in a bitmap so pattern brushes terminate */
    int W = s->w, Hh = s->h;
    u8 *seen = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (W * Hh + 7) / 8);
    int cap = 4096, top = 0;
    POINT *stack = HeapAlloc(GetProcessHeap(), 0, cap * sizeof(POINT));
    stack[top].x = sx;
    stack[top].y = sy;
    top++;
#define SEEN(px, py) (seen[((py) * W + (px)) >> 3] & (1 << (((py) * W + (px)) & 7)))
#define MARK(px, py) (seen[((py) * W + (px)) >> 3] |= (1 << (((py) * W + (px)) & 7)))
#define INSIDE(px, py) (clip_pt(dc, px, py) && !SEEN(px, py) &&                                                     \
                        (border ? surf_get(s, px, py) != target : surf_get(s, px, py) == target))
    int minx = sx, maxx = sx, miny = sy, maxy = sy;
    while (top > 0) {
        POINT p = stack[--top];
        int lx = p.x, rx = p.x;
        if (!INSIDE(p.x, p.y))
            continue;
        while (lx > 0 && INSIDE(lx - 1, p.y))
            lx--;
        while (rx + 1 < W && INSIDE(rx + 1, p.y))
            rx++;
        for (int i = lx; i <= rx; i++)
            MARK(i, p.y);
        dc_fill_spans_brush(dc, p.y, lx, rx + 1, R2_COPYPEN);
        if (lx < minx) minx = lx;
        if (rx > maxx) maxx = rx;
        if (p.y < miny) miny = p.y;
        if (p.y > maxy) maxy = p.y;
        for (int dy = -1; dy <= 1; dy += 2) {
            int ny = p.y + dy;
            if (ny < 0 || ny >= Hh)
                continue;
            for (int i = lx; i <= rx; i++) {
                if (INSIDE(i, ny)) {
                    if (top + 1 >= cap) {
                        cap *= 2;
                        stack = HeapReAlloc(GetProcessHeap(), 0, stack, cap * sizeof(POINT));
                    }
                    stack[top].x = i;
                    stack[top].y = ny;
                    top++;
                    while (i <= rx && INSIDE(i, ny))
                        i++;
                }
            }
        }
    }
#undef INSIDE
#undef MARK
#undef SEEN
    HeapFree(GetProcessHeap(), 0, stack);
    HeapFree(GetProcessHeap(), 0, seen);
    surf_mark_dirty(s, minx, miny, maxx + 1, maxy + 1);
    UNLOCK();
    return TRUE;
}

BOOL WINAPI FloodFill(HDC h, int x, int y, COLORREF c) { return ExtFloodFill(h, x, y, c, FLOODFILLBORDER); }

/* ------------------------------------------------------------------ paths */
#define MAXPATHS 64
static struct { HDC dc; PATH p; } paths[MAXPATHS];

static PATH *dc_path_slot(DC *dc, bool create)
{
    for (int i = 0; i < MAXPATHS; i++)
        if (paths[i].dc == dc->self)
            return &paths[i].p;
    if (!create)
        return NULL;
    for (int i = 0; i < MAXPATHS; i++)
        if (!paths[i].dc) {
            paths[i].dc = dc->self;
            memset(&paths[i].p, 0, sizeof(PATH));
            return &paths[i].p;
        }
    return NULL;
}

static PATH *dc_path(DC *dc)
{
    PATH *p = dc->path_state == 1 ? dc_path_slot(dc, false) : NULL;
    return p;
}

static void path_add(DC *dc, int x, int y, BYTE type)
{
    PATH *p = dc_path_slot(dc, true);
    if (!p)
        return;
    if (p->n + 1 >= p->cap) {
        p->cap = p->cap ? p->cap * 2 : 64;
        p->pts = InfSharedRealloc(p->pts, p->cap * sizeof(POINT));
        p->types = InfSharedRealloc(p->types, p->cap);
    }
    if (p->n == 0 && (type & ~PT_CLOSEFIGURE) != PT_MOVETO) {
        p->pts[p->n].x = dc->cur.x;
        p->pts[p->n].y = dc->cur.y;
        p->types[p->n++] = PT_MOVETO;
    }
    p->pts[p->n].x = x;
    p->pts[p->n].y = y;
    p->types[p->n++] = type;
}

static void path_free(DC *dc)
{
    for (int i = 0; i < MAXPATHS; i++)
        if (paths[i].dc == dc->self) {
            InfSharedFree(paths[i].p.pts);
            InfSharedFree(paths[i].p.types);
            paths[i].dc = NULL;
        }
}

BOOL WINAPI BeginPath(HDC h)
{
    LOCK();
    DC *dc = dc_get(h);
    if (dc) {
        path_free(dc);
        dc_path_slot(dc, true);
        dc->path_state = 1;
    }
    UNLOCK();
    return dc != NULL;
}

BOOL WINAPI EndPath(HDC h)
{
    DC *dc = dc_get(h);
    if (!dc || dc->path_state != 1)
        return FALSE;
    dc->path_state = 2;
    return TRUE;
}

BOOL WINAPI AbortPath(HDC h)
{
    LOCK();
    DC *dc = dc_get(h);
    if (dc) {
        path_free(dc);
        dc->path_state = 0;
    }
    UNLOCK();
    return dc != NULL;
}

BOOL WINAPI CloseFigure(HDC h)
{
    DC *dc = dc_get(h);
    PATH *p = dc ? dc_path_slot(dc, false) : NULL;
    if (p && p->n)
        p->types[p->n - 1] |= PT_CLOSEFIGURE;
    return p != NULL;
}

/* split the path into polygons (surface coordinates) */
static int path_polys(DC *dc, PATH *p, POINT **pts_out, int *counts, int maxpolys)
{
    POINT *sp = HeapAlloc(GetProcessHeap(), 0, (p->n + 1) * sizeof(POINT));
    int np = 0, k = 0;
    for (int i = 0; i < p->n; i++) {
        if ((p->types[i] & ~PT_CLOSEFIGURE) == PT_MOVETO && i) {
            if (np < maxpolys)
                np++;
        }
        to_surface(dc, p->pts[i].x, p->pts[i].y, (int *)&sp[k].x, (int *)&sp[k].y);
        k++;
        if (np < maxpolys)
            counts[np]++;
    }
    *pts_out = sp;
    return p->n ? np + 1 : 0;
}

static BOOL path_draw(HDC h, bool fill, bool stroke)
{
    LOCK();
    DC *dc = dc_get(h);
    PATH *p = dc ? dc_path_slot(dc, false) : NULL;
    if (!p) {
        UNLOCK();
        return FALSE;
    }
    int counts[64] = { 0 };
    POINT *sp;
    int np = path_polys(dc, p, &sp, counts, 64);
    if (fill)
        fill_polys(dc, sp, counts, np);
    if (stroke) {
        PENCTX pc;
        if (pen_setup(dc, &pc)) {
            int base = 0;
            for (int k = 0; k < np; k++) {
                for (int i = 0; i + 1 < counts[k]; i++)
                    raster_line(&pc, sp[base + i].x, sp[base + i].y, sp[base + i + 1].x, sp[base + i + 1].y, false);
                if (fill || (p->types[base + counts[k] - 1] & PT_CLOSEFIGURE))
                    raster_line(&pc, sp[base + counts[k] - 1].x, sp[base + counts[k] - 1].y, sp[base].x, sp[base].y,
                                false);
                base += counts[k];
            }
            pen_done(&pc);
        }
    }
    HeapFree(GetProcessHeap(), 0, sp);
    path_free(dc);
    dc->path_state = 0;
    UNLOCK();
    return TRUE;
}

BOOL WINAPI FillPath(HDC h) { return path_draw(h, true, false); }
BOOL WINAPI StrokePath(HDC h) { return path_draw(h, false, true); }
BOOL WINAPI StrokeAndFillPath(HDC h) { return path_draw(h, true, true); }
BOOL WINAPI FlattenPath(HDC h) { return TRUE; }
BOOL WINAPI WidenPath(HDC h) { return TRUE; }

HRGN WINAPI PathToRegion(HDC h)
{
    LOCK();
    DC *dc = dc_get(h);
    PATH *p = dc ? dc_path_slot(dc, false) : NULL;
    HRGN r = NULL;
    if (p && p->n) {
        int counts[64] = { 0 };
        int np = 0;
        for (int i = 0; i < p->n; i++) {
            if ((p->types[i] & ~PT_CLOSEFIGURE) == PT_MOVETO && i && np < 63)
                np++;
            counts[np]++;
        }
        r = CreatePolyPolygonRgn(p->pts, counts, np + 1, dc->polyfill);
        path_free(dc);
        dc->path_state = 0;
    }
    UNLOCK();
    return r;
}

BOOL WINAPI SelectClipPath(HDC h, int mode)
{
    HRGN r = PathToRegion(h);
    if (!r)
        return FALSE;
    ExtSelectClipRgn(h, r, mode);
    DeleteObject(r);
    return TRUE;
}

int WINAPI GetPath(HDC h, LPPOINT pts, LPBYTE types, int n)
{
    DC *dc = dc_get(h);
    PATH *p = dc ? dc_path_slot(dc, false) : NULL;
    if (!p)
        return -1;
    if (!n)
        return p->n;
    int k = n < p->n ? n : p->n;
    memcpy(pts, p->pts, k * sizeof(POINT));
    memcpy(types, p->types, k);
    return k;
}

BOOL WINAPI SetMiterLimit(HDC h, FLOAT l, PFLOAT old)
{
    if (old)
        *old = 10.0f;
    return TRUE;
}
BOOL WINAPI GetMiterLimit(HDC h, PFLOAT l)
{
    *l = 10.0f;
    return TRUE;
}
