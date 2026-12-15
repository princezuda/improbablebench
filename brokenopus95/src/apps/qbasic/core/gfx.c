/* Graphics statements: coordinates (VIEW/WINDOW), PSET, LINE, CIRCLE,
 * PAINT, DRAW, GET/PUT image arrays, POINT and PMAP. */
#include "qb.h"
#include "vmint.h"

#define PI2 6.28318530717958647692

static int gmode_ok(VM *vm)
{
    if (vm->scr->mode == 0) {
        vm_raise(vm, E_ILLFUNC);
        return 0;
    }
    return 1;
}

static int color_mask(Screen *s) { return s->ncolors >= 256 ? 255 : s->ncolors - 1; }

void gfx_reset_view(Screen *s)
{
    s->vx1 = 0;
    s->vy1 = 0;
    s->vx2 = s->w - 1;
    s->vy2 = s->h - 1;
    s->view_on = 0;
    s->vscreen = 0;
    s->win_on = 0;
    s->lastx = s->w / 2;
    s->lasty = s->h / 2;
    s->dangle = 0;
    s->dscale = 4;
    s->dturn = 0;
}

static int iround(double v)
{
    if (v > 1e7)
        return 10000000;
    if (v < -1e7)
        return -10000000;
    return (int)qb_round_even(v);
}

static void to_phys_f(Screen *s, double x, double y, double *fx, double *fy)
{
    if (s->win_on) {
        *fx = s->vx1 + (x - s->wx1) * (s->vx2 - s->vx1) / (s->wx2 - s->wx1);
        if (s->win_screen)
            *fy = s->vy1 + (y - s->wy1) * (s->vy2 - s->vy1) / (s->wy2 - s->wy1);
        else
            *fy = s->vy2 - (y - s->wy1) * (s->vy2 - s->vy1) / (s->wy2 - s->wy1);
    } else if (s->view_on && !s->vscreen) {
        *fx = x + s->vx1;
        *fy = y + s->vy1;
    } else {
        *fx = x;
        *fy = y;
    }
}

static void to_phys(Screen *s, double x, double y, int *px, int *py)
{
    double fx, fy;
    to_phys_f(s, x, y, &fx, &fy);
    *px = iround(fx);
    *py = iround(fy);
}

static void to_logical(Screen *s, double px, double py, double *x, double *y)
{
    if (s->win_on) {
        *x = s->wx1 + (px - s->vx1) * (s->wx2 - s->wx1) / (s->vx2 - s->vx1);
        if (s->win_screen)
            *y = s->wy1 + (py - s->vy1) * (s->wy2 - s->wy1) / (s->vy2 - s->vy1);
        else
            *y = s->wy1 + (s->vy2 - py) * (s->wy2 - s->wy1) / (s->vy2 - s->vy1);
    } else if (s->view_on && !s->vscreen) {
        *x = px - s->vx1;
        *y = py - s->vy1;
    } else {
        *x = px;
        *y = py;
    }
}

void gfx_pset_phys(Screen *s, int x, int y, int c)
{
    if (x < s->vx1 || x > s->vx2 || y < s->vy1 || y > s->vy2)
        return;
    s->pix[s->apage][(size_t)y * s->w + x] = (uint8_t)(c & color_mask(s));
}

int gfx_get_phys(Screen *s, int x, int y)
{
    if (x < s->vx1 || x > s->vx2 || y < s->vy1 || y > s->vy2)
        return -1;
    return s->pix[s->apage][(size_t)y * s->w + x];
}

static int get_color(VM *vm, Val *v, int def)
{
    if (!has(v))
        return def;
    int32_t c;
    if (!arg_long(vm, v, &c))
        return def;
    if (c < 0) {
        vm_raise(vm, E_ILLFUNC);
        return def;
    }
    return c;
}

/* point argument: STEP flag relative to the last point */
static void point_arg(VM *vm, int step, Val *x, Val *y, double *ox, double *oy)
{
    Screen *s = vm->scr;
    double px = arg_num(vm, x), py = arg_num(vm, y);
    if (step) {
        px += s->lastx;
        py += s->lasty;
    }
    *ox = px;
    *oy = py;
}

void gfx_pset(VM *vm, Val *a, int n, int preset)
{
    if (!gmode_ok(vm))
        return;
    Screen *s = vm->scr;
    double x, y;
    point_arg(vm, a[0].i, &a[1], &a[2], &x, &y);
    int c = get_color(vm, &a[3], preset ? 0 : s->fg);
    int px, py;
    to_phys(s, x, y, &px, &py);
    gfx_pset_phys(s, px, py, c);
    s->lastx = x;
    s->lasty = y;
    s->dirty++;
}

static void hline(Screen *s, int x1, int x2, int y, int c)
{
    if (x1 > x2) {
        int t = x1;
        x1 = x2;
        x2 = t;
    }
    if (y < s->vy1 || y > s->vy2)
        return;
    if (x1 < s->vx1)
        x1 = s->vx1;
    if (x2 > s->vx2)
        x2 = s->vx2;
    if (x1 > x2)
        return;
    memset(s->pix[s->apage] + (size_t)y * s->w + x1, c & color_mask(s), x2 - x1 + 1);
}

static void line_phys(Screen *s, int x1, int y1, int x2, int y2, int c, int style, int *bit)
{
    int dx = x2 > x1 ? x2 - x1 : x1 - x2, dy = y2 > y1 ? y2 - y1 : y1 - y2;
    int sx = x1 < x2 ? 1 : -1, sy = y1 < y2 ? 1 : -1;
    int err = dx - dy;
    for (;;) {
        if (style == 0xFFFF || (style & (0x8000 >> (*bit & 15))))
            gfx_pset_phys(s, x1, y1, c);
        (*bit)++;
        if (x1 == x2 && y1 == y2)
            break;
        int e2 = 2 * err;
        if (e2 > -dy) {
            err -= dy;
            x1 += sx;
        }
        if (e2 < dx) {
            err += dx;
            y1 += sy;
        }
    }
}

void gfx_line(VM *vm, Val *a, int n)
{
    if (!gmode_ok(vm))
        return;
    Screen *s = vm->scr;
    int flags = a[0].i;
    double x1 = s->lastx, y1 = s->lasty, x2, y2;
    if (flags & 1) {
        x1 = arg_num(vm, &a[1]);
        y1 = arg_num(vm, &a[2]);
        if (flags & 2) {
            x1 += s->lastx;
            y1 += s->lasty;
        }
    }
    x2 = arg_num(vm, &a[3]);
    y2 = arg_num(vm, &a[4]);
    if (flags & 4) {
        x2 += x1;
        y2 += y1;
    }
    int c = get_color(vm, &a[5], s->fg);
    int style = 0xFFFF;
    if (has(&a[6])) {
        int32_t st;
        arg_long(vm, &a[6], &st);
        style = st & 0xFFFF;
    }
    if (vm->err)
        return;
    int px1, py1, px2, py2;
    to_phys(s, x1, y1, &px1, &py1);
    to_phys(s, x2, y2, &px2, &py2);
    int bit = 0;
    if (flags & 16) {
        if (py1 > py2) {
            int t = py1;
            py1 = py2;
            py2 = t;
        }
        for (int y = py1; y <= py2; y++)
            hline(s, px1, px2, y, c);
    } else if (flags & 8) {
        line_phys(s, px1, py1, px2, py1, c, style, &bit);
        line_phys(s, px2, py1, px2, py2, c, style, &bit);
        line_phys(s, px2, py2, px1, py2, c, style, &bit);
        line_phys(s, px1, py2, px1, py1, c, style, &bit);
    } else
        line_phys(s, px1, py1, px2, py2, c, style, &bit);
    s->lastx = x2;
    s->lasty = y2;
    s->dirty++;
}

/* ---------------------------------------------------------------- CIRCLE */
static double default_aspect(Screen *s) { return (4.0 / 3.0) * ((double)s->h / s->w); }

void gfx_circle(VM *vm, Val *a, int n)
{
    if (!gmode_ok(vm))
        return;
    Screen *s = vm->scr;
    double cx, cy;
    point_arg(vm, a[0].i, &a[1], &a[2], &cx, &cy);
    double r = arg_num(vm, &a[3]);
    int c = get_color(vm, &a[4], s->fg);
    int arc = has(&a[5]) || has(&a[6]);
    double st = has(&a[5]) ? arg_num(vm, &a[5]) : 0;
    double en = has(&a[6]) ? arg_num(vm, &a[6]) : PI2;
    double aspect = has(&a[7]) ? arg_num(vm, &a[7]) : default_aspect(s);
    if (vm->err)
        return;
    if (qb_fabs(st) > PI2 + 1e-6 || qb_fabs(en) > PI2 + 1e-6) {
        vm_raise(vm, E_ILLFUNC);
        return;
    }
    double pcx, pcy;
    to_phys_f(s, cx, cy, &pcx, &pcy);
    /* radius measured along x in logical units */
    double rx = r, ry;
    if (s->win_on)
        rx = r * (s->vx2 - s->vx1) / (s->wx2 - s->wx1);
    if (rx < 0)
        rx = -rx;
    if (aspect < 0)
        aspect = -aspect;
    if (aspect <= 1) {
        ry = rx * aspect;
    } else {
        ry = rx;
        rx = rx / aspect;
    }
    int icx = iround(pcx), icy = iround(pcy);
    if (!arc) {
        /* midpoint ellipse */
        long long a2 = (long long)(rx + 0.5), b2 = (long long)(ry + 0.5);
        if (a2 == 0 && b2 == 0) {
            gfx_pset_phys(s, icx, icy, c);
        } else if (b2 == 0) {
            hline(s, icx - (int)a2, icx + (int)a2, icy, c);
        } else if (a2 == 0) {
            for (int y = icy - (int)b2; y <= icy + (int)b2; y++)
                gfx_pset_phys(s, icx, y, c);
        } else {
            long long A = a2 * a2, B = b2 * b2;
            long long x = 0, y = b2;
            long long d1 = 4 * B - 4 * A * b2 + A;
            while (B * 2 * x < A * 2 * y) {
                gfx_pset_phys(s, icx + (int)x, icy + (int)y, c);
                gfx_pset_phys(s, icx - (int)x, icy + (int)y, c);
                gfx_pset_phys(s, icx + (int)x, icy - (int)y, c);
                gfx_pset_phys(s, icx - (int)x, icy - (int)y, c);
                if (d1 < 0)
                    d1 += 4 * B * (2 * x + 3);
                else {
                    d1 += 4 * B * (2 * x + 3) + 4 * A * (-2 * y + 2);
                    y--;
                }
                x++;
            }
            long long d2 = B * (2 * x + 1) * (2 * x + 1) + 4 * A * (y - 1) * (y - 1) - 4 * A * B;
            while (y >= 0) {
                gfx_pset_phys(s, icx + (int)x, icy + (int)y, c);
                gfx_pset_phys(s, icx - (int)x, icy + (int)y, c);
                gfx_pset_phys(s, icx + (int)x, icy - (int)y, c);
                gfx_pset_phys(s, icx - (int)x, icy - (int)y, c);
                if (d2 > 0)
                    d2 += 4 * A * (-2 * y + 3);
                else {
                    d2 += 4 * B * (2 * x + 2) + 4 * A * (-2 * y + 3);
                    x++;
                }
                y--;
            }
        }
    } else {
        int lst = st < 0, len = en < 0;
        double a0 = qb_fabs(st), a1 = qb_fabs(en);
        if (a1 < a0)
            a1 += PI2;
        double rmax = rx > ry ? rx : ry;
        int steps = (int)((a1 - a0) * (rmax + 1)) + 2;
        if (steps > 20000)
            steps = 20000;
        int px = 0, py = 0, bit = 0;
        for (int i = 0; i <= steps; i++) {
            double t = a0 + (a1 - a0) * i / steps;
            int x = iround(pcx + rx * qb_cos(t)), y = iround(pcy - ry * qb_sin(t));
            if (i)
                line_phys(s, px, py, x, y, c, 0xFFFF, &bit);
            px = x;
            py = y;
        }
        if (lst)
            line_phys(s, icx, icy, iround(pcx + rx * qb_cos(a0)), iround(pcy - ry * qb_sin(a0)), c, 0xFFFF, &bit);
        if (len)
            line_phys(s, icx, icy, iround(pcx + rx * qb_cos(a1)), iround(pcy - ry * qb_sin(a1)), c, 0xFFFF, &bit);
    }
    s->lastx = cx;
    s->lasty = cy;
    s->dirty++;
}

/* ----------------------------------------------------------------- PAINT */
typedef struct { int x, y; } Pt;

static int tile_color(Screen *s, const uint8_t *tile, int tlen, int x, int y)
{
    if (s->ncolors == 256) {
        int rows = tlen / 8 ? tlen / 8 : 1;
        int i = (y % rows) * 8 + (x & 7);
        return i < tlen ? tile[i] : tile[0];
    }
    if (s->ncolors == 2) {
        int b = tile[y % tlen];
        return (b >> (7 - (x & 7))) & 1;
    }
    if (s->ncolors == 4) {
        int b = tile[y % tlen];
        return (b >> (6 - 2 * (x & 3))) & 3;
    }
    /* 16 colours: 4 plane bytes per row */
    int rows = tlen / 4 ? tlen / 4 : 1;
    int base = (y % rows) * 4, c = 0;
    for (int p = 0; p < 4; p++) {
        int b = base + p < tlen ? tile[base + p] : 0;
        if (b & (0x80 >> (x & 7)))
            c |= 1 << p;
    }
    return c;
}

static void flood(Screen *s, int x0, int y0, int paint, int border, const uint8_t *tile, int tlen)
{
    if (x0 < s->vx1 || x0 > s->vx2 || y0 < s->vy1 || y0 > s->vy2)
        return;
    uint8_t *pix = s->pix[s->apage];
    int w = s->w;
    uint8_t *seen = qb_alloc((size_t)s->w * s->h);
    int cap = 1024, n = 0;
    Pt *st = qb_alloc(cap * sizeof(Pt));
    st[n].x = x0;
    st[n].y = y0;
    n++;
    while (n) {
        Pt p = st[--n];
        int x = p.x, y = p.y;
        if (seen[(size_t)y * w + x] || pix[(size_t)y * w + x] == border)
            continue;
        int l = x, r = x;
        while (l > s->vx1 && pix[(size_t)y * w + l - 1] != border && !seen[(size_t)y * w + l - 1])
            l--;
        while (r < s->vx2 && pix[(size_t)y * w + r + 1] != border && !seen[(size_t)y * w + r + 1])
            r++;
        for (int i = l; i <= r; i++) {
            seen[(size_t)y * w + i] = 1;
            pix[(size_t)y * w + i] = (uint8_t)(tile ? tile_color(s, tile, tlen, i, y) : paint);
        }
        for (int dy = -1; dy <= 1; dy += 2) {
            int ny = y + dy;
            if (ny < s->vy1 || ny > s->vy2)
                continue;
            int in = 0;
            for (int i = l; i <= r; i++) {
                int ok = pix[(size_t)ny * w + i] != border && !seen[(size_t)ny * w + i];
                if (ok && !in) {
                    if (n >= cap) {
                        cap *= 2;
                        st = qb_realloc(st, cap * sizeof(Pt));
                    }
                    st[n].x = i;
                    st[n].y = ny;
                    n++;
                }
                in = ok;
            }
        }
    }
    qb_free(st);
    qb_free(seen);
    s->dirty++;
}

void gfx_paint(VM *vm, Val *a, int n)
{
    if (!gmode_ok(vm))
        return;
    Screen *s = vm->scr;
    double x, y;
    point_arg(vm, a[0].i, &a[1], &a[2], &x, &y);
    int paint = s->fg;
    const uint8_t *tile = 0;
    int tlen = 0;
    if (a[3].t == T_STR) {
        tile = (const uint8_t *)qs_ptr(a[3].s);
        tlen = qs_len(a[3].s);
        if (!tlen)
            tile = 0;
    } else
        paint = get_color(vm, &a[3], s->fg);
    int border = tile ? s->fg : paint;
    if (has(&a[4]))
        border = get_color(vm, &a[4], border);
    if (vm->err)
        return;
    int px, py;
    to_phys(s, x, y, &px, &py);
    flood(s, px, py, paint & color_mask(s), border & color_mask(s), tile, tlen);
    s->lastx = x;
    s->lasty = y;
}

/* ------------------------------------------------------------------ DRAW */
typedef struct { const char *s; int n, i; } Src;

static void skip_sp(Src *p)
{
    while (p->i < p->n && (p->s[p->i] == ' ' || p->s[p->i] == ';' || p->s[p->i] == '\t'))
        p->i++;
}

/* registered variable reference from VARPTR$: CHR$(3)+index */
static int varref_value(VM *vm, Src *p, double *out, QStr **sout)
{
    if (p->i + 1 >= p->n)
        return 0;
    int k = (unsigned char)p->s[p->i + 1];
    p->i += 2;
    if (k < 0 || k >= vm->vref_n)
        return 0;
    uint8_t *ptr = vm->vref[k].p;
    int t = vm->vref[k].t;
    Val v;
    load_val(&v, ptr, t, 0);
    if (sout) {
        if (v.t == T_STR) {
            *sout = v.s;
            return 1;
        }
        return 0;
    }
    *out = val_num(&v);
    val_free(&v);
    return 1;
}

static int draw_num(VM *vm, Src *p, double *v)
{
    skip_sp(p);
    if (p->i < p->n && p->s[p->i] == '=') {
        p->i++;
        if (p->i < p->n && p->s[p->i] == 3)
            return varref_value(vm, p, v, 0);
        return 0;
    }
    int neg = 0, any = 0;
    if (p->i < p->n && (p->s[p->i] == '-' || p->s[p->i] == '+')) {
        neg = p->s[p->i] == '-';
        p->i++;
    }
    double r = 0;
    while (p->i < p->n && qb_isdigit(p->s[p->i])) {
        r = r * 10 + (p->s[p->i] - '0');
        p->i++;
        any = 1;
    }
    if (!any)
        return 0;
    *v = neg ? -r : r;
    return 1;
}

static void draw_exec(VM *vm, const char *str, int len, int depth)
{
    Screen *s = vm->scr;
    Src p = { str, len, 0 };
    while (p.i < p.n && !vm->err) {
        skip_sp(&p);
        if (p.i >= p.n)
            break;
        int nodraw = 0, noupdate = 0;
        for (;;) {
            int ch = qb_toupper((unsigned char)p.s[p.i]);
            if (ch == 'B') {
                nodraw = 1;
                p.i++;
            } else if (ch == 'N') {
                noupdate = 1;
                p.i++;
            } else
                break;
            skip_sp(&p);
            if (p.i >= p.n)
                return;
        }
        int ch = qb_toupper((unsigned char)p.s[p.i++]);
        double v = 1;
        double dx = 0, dy = 0;
        int move = 0, absolute = 0;
        switch (ch) {
        case 'U': if (!draw_num(vm, &p, &v)) v = 1; dy = -v; move = 1; break;
        case 'D': if (!draw_num(vm, &p, &v)) v = 1; dy = v; move = 1; break;
        case 'L': if (!draw_num(vm, &p, &v)) v = 1; dx = -v; move = 1; break;
        case 'R': if (!draw_num(vm, &p, &v)) v = 1; dx = v; move = 1; break;
        case 'E': if (!draw_num(vm, &p, &v)) v = 1; dx = v; dy = -v; move = 1; break;
        case 'F': if (!draw_num(vm, &p, &v)) v = 1; dx = v; dy = v; move = 1; break;
        case 'G': if (!draw_num(vm, &p, &v)) v = 1; dx = -v; dy = v; move = 1; break;
        case 'H': if (!draw_num(vm, &p, &v)) v = 1; dx = -v; dy = -v; move = 1; break;
        case 'M': {
            skip_sp(&p);
            int rel = p.i < p.n && (p.s[p.i] == '+' || p.s[p.i] == '-');
            double x, y;
            if (!draw_num(vm, &p, &x)) {
                vm_raise(vm, E_ILLFUNC);
                return;
            }
            skip_sp(&p);
            if (p.i < p.n && p.s[p.i] == ',')
                p.i++;
            if (!draw_num(vm, &p, &y)) {
                vm_raise(vm, E_ILLFUNC);
                return;
            }
            if (rel) {
                dx = x;
                dy = y;
                move = 1;
            } else {
                dx = x;
                dy = y;
                absolute = 1;
            }
            break;
        }
        case 'A':
            if (draw_num(vm, &p, &v))
                s->dangle = ((int)v) & 3;
            break;
        case 'T': {
            skip_sp(&p);
            if (p.i < p.n && qb_toupper(p.s[p.i]) == 'A')
                p.i++;
            if (draw_num(vm, &p, &v))
                s->dturn = (int)v;
            break;
        }
        case 'C':
            if (draw_num(vm, &p, &v))
                s->fg = ((int)v) & color_mask(s);
            break;
        case 'S':
            if (draw_num(vm, &p, &v))
                s->dscale = (int)v;
            break;
        case 'P': {
            double pc, bc;
            if (!draw_num(vm, &p, &pc))
                pc = s->fg;
            skip_sp(&p);
            if (p.i < p.n && p.s[p.i] == ',')
                p.i++;
            if (!draw_num(vm, &p, &bc))
                bc = pc;
            int px, py;
            to_phys(s, s->lastx, s->lasty, &px, &py);
            flood(s, px, py, (int)pc & color_mask(s), (int)bc & color_mask(s), 0, 0);
            break;
        }
        case 'X': {
            skip_sp(&p);
            QStr *sub = 0;
            if (p.i < p.n && p.s[p.i] == 3 && varref_value(vm, &p, 0, &sub)) {
                if (depth < 16)
                    draw_exec(vm, qs_ptr(sub), qs_len(sub), depth + 1);
                qs_unref(sub);
            } else {
                vm_raise(vm, E_ILLFUNC);
                return;
            }
            break;
        }
        default:
            vm_raise(vm, E_ILLFUNC);
            return;
        }
        if (move || absolute) {
            double nx, ny;
            if (absolute) {
                nx = dx;
                ny = dy;
            } else {
                double sc = s->dscale > 0 ? s->dscale / 4.0 : 1;
                double ddx = dx * sc, ddy = dy * sc;
                if (ch != 'M' || 1) {
                    int ang = s->dangle * 90 + s->dturn;
                    if (ang % 360) {
                        double th = ang * (PI2 / 360.0);
                        double c = qb_cos(th), sn = qb_sin(th);
                        double rx = ddx * c + ddy * sn, ry = -ddx * sn + ddy * c;
                        ddx = rx;
                        ddy = ry;
                    }
                }
                nx = s->lastx + ddx;
                ny = s->lasty + ddy;
            }
            if (!nodraw) {
                int x1, y1, x2, y2, bit = 0;
                to_phys(s, s->lastx, s->lasty, &x1, &y1);
                to_phys(s, nx, ny, &x2, &y2);
                line_phys(s, x1, y1, x2, y2, s->fg, 0xFFFF, &bit);
            }
            if (!noupdate) {
                s->lastx = nx;
                s->lasty = ny;
            }
        }
    }
    s->dirty++;
}

void gfx_draw(VM *vm, QStr *str)
{
    if (!gmode_ok(vm))
        return;
    draw_exec(vm, qs_ptr(str), qs_len(str), 0);
}

/* --------------------------------------------------------------- GET/PUT */
static int bits_per_pixel(Screen *s)
{
    switch (s->ncolors) {
    case 2: return 1;
    case 4: return s->mode == 10 ? 1 : 2;
    case 256: return 8;
    }
    return 1;
}

static int planes(Screen *s) { return s->ncolors == 16 ? 4 : s->mode == 10 ? 2 : 1; }

/* the array element named by the arguments: pointer and bytes left */
static uint8_t *array_target(VM *vm, Val *aref, Val *idx, int ni, int *avail)
{
    QArray *a;
    memcpy(&a, aref->p, sizeof a);
    if (!a) {
        vm_raise(vm, E_SUBSCRIPT);
        return 0;
    }
    if (a->t == T_STR) {
        vm_raise(vm, E_TYPEMISMATCH);
        return 0;
    }
    long long lin = 0, mul = 1;
    if (ni) {
        if (ni != a->nd) {
            vm_raise(vm, E_SUBSCRIPT);
            return 0;
        }
        for (int d = 0; d < ni; d++) {
            int32_t k;
            if (!arg_long(vm, &idx[d], &k))
                return 0;
            k -= a->lb[d];
            if (k < 0 || k >= a->ext[d]) {
                vm_raise(vm, E_SUBSCRIPT);
                return 0;
            }
            lin += k * mul;
            mul *= a->ext[d];
        }
    }
    *avail = (int)((a->count - lin) * a->esz);
    return a->data + lin * a->esz;
}

void gfx_get(VM *vm, Val *a, int n)
{
    if (!gmode_ok(vm))
        return;
    Screen *s = vm->scr;
    int flags = a[0].i;
    double x1 = arg_num(vm, &a[1]), y1 = arg_num(vm, &a[2]);
    if (flags & 1) {
        x1 += s->lastx;
        y1 += s->lasty;
    }
    double x2 = arg_num(vm, &a[3]), y2 = arg_num(vm, &a[4]);
    if (flags & 2) {
        x2 += x1;
        y2 += y1;
    }
    int avail;
    uint8_t *dst = array_target(vm, &a[5], &a[6], n - 6, &avail);
    if (!dst || vm->err)
        return;
    int px1, py1, px2, py2;
    to_phys(s, x1, y1, &px1, &py1);
    to_phys(s, x2, y2, &px2, &py2);
    if (px1 > px2) { int t = px1; px1 = px2; px2 = t; }
    if (py1 > py2) { int t = py1; py1 = py2; py2 = t; }
    if (px1 < s->vx1 || py1 < s->vy1 || px2 > s->vx2 || py2 > s->vy2) {
        vm_raise(vm, E_ILLFUNC);
        return;
    }
    int w = px2 - px1 + 1, h = py2 - py1 + 1;
    int bpp = bits_per_pixel(s), np = planes(s);
    int rowbytes = (w * bpp + 7) / 8;
    int need = 4 + rowbytes * np * h;
    if (need > avail) {
        vm_raise(vm, E_ILLFUNC);
        return;
    }
    int16_t hw = (int16_t)(np > 1 ? w : w * bpp), hh = (int16_t)h;
    memcpy(dst, &hw, 2);
    memcpy(dst + 2, &hh, 2);
    uint8_t *o = dst + 4;
    uint8_t *pix = s->pix[s->apage];
    memset(o, 0, (size_t)rowbytes * np * h);
    for (int y = 0; y < h; y++) {
        const uint8_t *row = pix + (size_t)(py1 + y) * s->w + px1;
        if (bpp == 8) {
            memcpy(o, row, w);
            o += w;
            continue;
        }
        for (int p = 0; p < np; p++) {
            for (int x = 0; x < w; x++) {
                int c = row[x];
                if (np > 1) {
                    if (c & (1 << p))
                        o[x >> 3] |= (uint8_t)(0x80 >> (x & 7));
                } else if (bpp == 2) {
                    o[x >> 2] |= (uint8_t)((c & 3) << (6 - 2 * (x & 3)));
                } else if (c & 1)
                    o[x >> 3] |= (uint8_t)(0x80 >> (x & 7));
            }
            o += rowbytes;
        }
    }
}

void gfx_put(VM *vm, Val *a, int n)
{
    if (!gmode_ok(vm))
        return;
    Screen *s = vm->scr;
    double x = arg_num(vm, &a[1]), y = arg_num(vm, &a[2]);
    if (a[0].i) {
        x += s->lastx;
        y += s->lasty;
    }
    int act = a[3].i ? a[3].i : 5;
    int avail;
    uint8_t *src = array_target(vm, &a[4], &a[5], n - 5, &avail);
    if (!src || vm->err)
        return;
    if (avail < 4) {
        vm_raise(vm, E_ILLFUNC);
        return;
    }
    int16_t hw, hh;
    memcpy(&hw, src, 2);
    memcpy(&hh, src + 2, 2);
    int bpp = bits_per_pixel(s), np = planes(s);
    int w = np > 1 ? hw : hw / bpp, h = hh;
    if (w <= 0 || h <= 0)
        return;
    int rowbytes = (w * bpp + 7) / 8;
    if (4 + rowbytes * np * h > avail) {
        vm_raise(vm, E_ILLFUNC);
        return;
    }
    int px, py;
    to_phys(s, x, y, &px, &py);
    if (px < s->vx1 || py < s->vy1 || px + w - 1 > s->vx2 || py + h - 1 > s->vy2) {
        vm_raise(vm, E_ILLFUNC);
        return;
    }
    const uint8_t *in = src + 4;
    uint8_t *pix = s->pix[s->apage];
    int mask = color_mask(s);
    for (int yy = 0; yy < h; yy++) {
        uint8_t *row = pix + (size_t)(py + yy) * s->w + px;
        for (int xx = 0; xx < w; xx++) {
            int c = 0;
            if (bpp == 8)
                c = in[xx];
            else if (np > 1) {
                for (int p = 0; p < np; p++)
                    if (in[p * rowbytes + (xx >> 3)] & (0x80 >> (xx & 7)))
                        c |= 1 << p;
            } else if (bpp == 2)
                c = (in[xx >> 2] >> (6 - 2 * (xx & 3))) & 3;
            else
                c = (in[xx >> 3] >> (7 - (xx & 7))) & 1;
            int d = row[xx];
            switch (act) {
            case 1: d = c; break;
            case 2: d = (~c) & mask; break;
            case 3: d &= c; break;
            case 4: d |= c; break;
            default: d ^= c; break;
            }
            row[xx] = (uint8_t)(d & mask);
        }
        in += bpp == 8 ? w : rowbytes * np;
    }
    s->lastx = x;
    s->lasty = y;
    s->dirty++;
}

/* ------------------------------------------------------------ VIEW/WINDOW */
void gfx_view(VM *vm, Val *a, int n)
{
    if (!gmode_ok(vm))
        return;
    Screen *s = vm->scr;
    if (n == 0) {
        int win = s->win_on, ws = s->win_screen;
        double wx1 = s->wx1, wy1 = s->wy1, wx2 = s->wx2, wy2 = s->wy2;
        s->vx1 = 0;
        s->vy1 = 0;
        s->vx2 = s->w - 1;
        s->vy2 = s->h - 1;
        s->view_on = 0;
        s->vscreen = 0;
        s->win_on = win;
        s->win_screen = ws;
        s->wx1 = wx1, s->wy1 = wy1, s->wx2 = wx2, s->wy2 = wy2;
        return;
    }
    int32_t x1, y1, x2, y2;
    arg_long(vm, &a[1], &x1);
    arg_long(vm, &a[2], &y1);
    arg_long(vm, &a[3], &x2);
    arg_long(vm, &a[4], &y2);
    if (vm->err)
        return;
    if (x1 > x2) { int32_t t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { int32_t t = y1; y1 = y2; y2 = t; }
    if (x1 < 0 || y1 < 0 || x2 >= s->w || y2 >= s->h) {
        vm_raise(vm, E_ILLFUNC);
        return;
    }
    s->vx1 = 0, s->vy1 = 0, s->vx2 = s->w - 1, s->vy2 = s->h - 1;
    if (has(&a[6])) {
        int b = get_color(vm, &a[6], 0);
        int bit = 0;
        int bx1 = x1 - 1, by1 = y1 - 1, bx2 = x2 + 1, by2 = y2 + 1;
        line_phys(s, bx1, by1, bx2, by1, b, 0xFFFF, &bit);
        line_phys(s, bx2, by1, bx2, by2, b, 0xFFFF, &bit);
        line_phys(s, bx2, by2, bx1, by2, b, 0xFFFF, &bit);
        line_phys(s, bx1, by2, bx1, by1, b, 0xFFFF, &bit);
    }
    s->vx1 = x1;
    s->vy1 = y1;
    s->vx2 = x2;
    s->vy2 = y2;
    s->view_on = 1;
    s->vscreen = a[0].i;
    if (has(&a[5])) {
        int f = get_color(vm, &a[5], 0);
        for (int y = y1; y <= y2; y++)
            hline(s, x1, x2, y, f);
    }
    s->lastx = s->win_on ? (s->wx1 + s->wx2) / 2 : (s->vscreen ? (x1 + x2) / 2 : (x2 - x1) / 2);
    s->lasty = s->win_on ? (s->wy1 + s->wy2) / 2 : (s->vscreen ? (y1 + y2) / 2 : (y2 - y1) / 2);
    s->dirty++;
}

void gfx_window(VM *vm, Val *a, int n)
{
    if (!gmode_ok(vm))
        return;
    Screen *s = vm->scr;
    if (n == 0) {
        s->win_on = 0;
        s->lastx = (s->vx2 - s->vx1) / 2;
        s->lasty = (s->vy2 - s->vy1) / 2;
        return;
    }
    double x1 = arg_num(vm, &a[1]), y1 = arg_num(vm, &a[2]), x2 = arg_num(vm, &a[3]), y2 = arg_num(vm, &a[4]);
    if (vm->err)
        return;
    if (x1 == x2 || y1 == y2) {
        vm_raise(vm, E_ILLFUNC);
        return;
    }
    if (x1 > x2) { double t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { double t = y1; y1 = y2; y2 = t; }
    s->win_on = 1;
    s->win_screen = a[0].i;
    s->wx1 = x1;
    s->wy1 = y1;
    s->wx2 = x2;
    s->wy2 = y2;
    s->lastx = (x1 + x2) / 2;
    s->lasty = (y1 + y2) / 2;
}

double gfx_point(VM *vm, Val *a, int n)
{
    Screen *s = vm->scr;
    if (s->mode == 0) {
        vm_raise(vm, E_ILLFUNC);
        return 0;
    }
    if (n == 1) {
        int32_t k;
        arg_int(vm, &a[0], &k);
        int px, py;
        to_phys(s, s->lastx, s->lasty, &px, &py);
        switch (k) {
        case 0: return px;
        case 1: return py;
        case 2: return s->lastx;
        case 3: return s->lasty;
        }
        vm_raise(vm, E_ILLFUNC);
        return 0;
    }
    double x = arg_num(vm, &a[0]), y = arg_num(vm, &a[1]);
    int px, py;
    to_phys(s, x, y, &px, &py);
    return gfx_get_phys(s, px, py);
}

double gfx_pmap(VM *vm, double v, int fn)
{
    Screen *s = vm->scr;
    double x, y;
    switch (fn) {
    case 0: to_phys_f(s, v, 0, &x, &y); return iround(x);
    case 1: to_phys_f(s, 0, v, &x, &y); return iround(y);
    case 2: to_logical(s, v, 0, &x, &y); return x;
    case 3: to_logical(s, 0, v, &x, &y); return y;
    }
    vm_raise(vm, E_ILLFUNC);
    return 0;
}
