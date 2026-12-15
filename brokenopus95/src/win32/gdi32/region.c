/* Regions: y-x banded rectangle lists with the full set of Boolean
 * operations. Window visible regions, clipping and HRGN objects all use this. */
#include "gdi.h"

RGN *WINAPI InfRgnNew(void)
{
    RGN *g = InfSharedZalloc(sizeof *g);
    return g;
}

static void reserve(RGN *g, int n)
{
    if (n <= g->cap)
        return;
    int c = g->cap ? g->cap : 8;
    while (c < n)
        c *= 2;
    g->r = InfSharedRealloc(g->r, c * sizeof(RECT));
    g->cap = c;
}

static void update_box(RGN *g)
{
    if (!g->n) {
        SetRectEmpty(&g->box);
        return;
    }
    RECT b = g->r[0];
    for (int i = 1; i < g->n; i++) {
        if (g->r[i].left < b.left) b.left = g->r[i].left;
        if (g->r[i].top < b.top) b.top = g->r[i].top;
        if (g->r[i].right > b.right) b.right = g->r[i].right;
        if (g->r[i].bottom > b.bottom) b.bottom = g->r[i].bottom;
    }
    g->box = b;
}

void WINAPI InfRgnSetRect(RGN *g, int l, int t, int r, int b)
{
    if (l > r) { int x = l; l = r; r = x; }
    if (t > b) { int x = t; t = b; b = x; }
    if (l == r || t == b) {
        g->n = 0;
        SetRectEmpty(&g->box);
        return;
    }
    reserve(g, 1);
    g->n = 1;
    SetRect(&g->r[0], l, t, r, b);
    g->box = g->r[0];
}

RGN *WINAPI InfRgnNewRect(int l, int t, int r, int b)
{
    RGN *g = InfRgnNew();
    InfRgnSetRect(g, l, t, r, b);
    return g;
}

void WINAPI InfRgnFree(RGN *g)
{
    if (!g)
        return;
    InfSharedFree(g->r);
    InfSharedFree(g);
}

void WINAPI InfRgnSetEmpty(RGN *g)
{
    g->n = 0;
    SetRectEmpty(&g->box);
}

void WINAPI InfRgnCopy(RGN *d, const RGN *s)
{
    if (d == s)
        return;
    reserve(d, s->n);
    memcpy(d->r, s->r, s->n * sizeof(RECT));
    d->n = s->n;
    d->box = s->box;
}

void WINAPI InfRgnOffset(RGN *g, int dx, int dy)
{
    for (int i = 0; i < g->n; i++)
        OffsetRect(&g->r[i], dx, dy);
    if (g->n)
        OffsetRect(&g->box, dx, dy);
}

int WINAPI InfRgnType(const RGN *g) { return g->n == 0 ? NULLREGION : g->n == 1 ? SIMPLEREGION : COMPLEXREGION; }

BOOL WINAPI InfRgnPtIn(const RGN *g, int x, int y)
{
    if (x < g->box.left || x >= g->box.right || y < g->box.top || y >= g->box.bottom)
        return FALSE;
    for (int i = 0; i < g->n; i++)
        if (x >= g->r[i].left && x < g->r[i].right && y >= g->r[i].top && y < g->r[i].bottom)
            return TRUE;
    return FALSE;
}

BOOL WINAPI InfRgnRectIn(const RGN *g, const RECT *r)
{
    RECT t;
    if (!IntersectRect(&t, &g->box, r))
        return FALSE;
    for (int i = 0; i < g->n; i++)
        if (IntersectRect(&t, &g->r[i], r))
            return TRUE;
    return FALSE;
}

/* ------------------------------------------------------------------ combine */
static int cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

static void isort(int *v, int n)
{
    /* insertion sort is fine for the sizes regions have */
    for (int i = 1; i < n; i++) {
        int x = v[i], j = i - 1;
        while (j >= 0 && v[j] > x) {
            v[j + 1] = v[j];
            j--;
        }
        v[j + 1] = x;
    }
    (void)cmp_int;
}

/* x intervals of g covering the band [y0,y1), sorted and merged */
static int band_intervals(const RGN *g, int y0, int y1, int *xs, int max)
{
    int n = 0;
    for (int i = 0; i < g->n; i++) {
        const RECT *r = &g->r[i];
        if (r->top <= y0 && r->bottom >= y1) {
            if (n + 2 > max)
                break;
            /* insert keeping order by left */
            int k = n;
            while (k > 0 && xs[k - 2] > r->left) {
                xs[k] = xs[k - 2];
                xs[k + 1] = xs[k - 1];
                k -= 2;
            }
            xs[k] = r->left;
            xs[k + 1] = r->right;
            n += 2;
        }
    }
    /* merge overlaps */
    int m = 0;
    for (int i = 0; i < n; i += 2) {
        if (m && xs[i] <= xs[m - 1]) {
            if (xs[i + 1] > xs[m - 1])
                xs[m - 1] = xs[i + 1];
        } else {
            xs[m++] = xs[i];
            xs[m++] = xs[i + 1];
        }
    }
    return m;
}

static int combine_intervals(const int *a, int na, const int *b, int nb, int *out, int mode)
{
    /* sweep over all boundaries */
    int pts[512];
    int np = 0;
    for (int i = 0; i < na && np < 510; i++)
        pts[np++] = a[i];
    for (int i = 0; i < nb && np < 510; i++)
        pts[np++] = b[i];
    isort(pts, np);
    int n = 0;
    int ia = 0, ib = 0;
    (void)ia;
    (void)ib;
    for (int k = 0; k + 1 < np; k++) {
        int x0 = pts[k], x1 = pts[k + 1];
        if (x0 == x1)
            continue;
        int mid = x0;
        bool inA = false, inB = false;
        for (int i = 0; i < na; i += 2)
            if (mid >= a[i] && mid < a[i + 1]) {
                inA = true;
                break;
            }
        for (int i = 0; i < nb; i += 2)
            if (mid >= b[i] && mid < b[i + 1]) {
                inB = true;
                break;
            }
        bool in;
        switch (mode) {
        case RGN_AND: in = inA && inB; break;
        case RGN_OR: in = inA || inB; break;
        case RGN_XOR: in = inA != inB; break;
        case RGN_DIFF: in = inA && !inB; break;
        default: in = inA; break;
        }
        if (!in)
            continue;
        if (n && out[n - 1] == x0)
            out[n - 1] = x1;
        else if (n < 510) {
            out[n++] = x0;
            out[n++] = x1;
        }
    }
    return n;
}

int WINAPI InfRgnCombine(RGN *d, const RGN *a, const RGN *b, int mode)
{
    if (mode == RGN_COPY) {
        InfRgnCopy(d, a);
        return InfRgnType(d);
    }
    /* fast paths */
    if (mode == RGN_AND) {
        RECT t;
        if (!a->n || !b->n || !IntersectRect(&t, &a->box, &b->box)) {
            InfRgnSetEmpty(d);
            return NULLREGION;
        }
        if (a->n == 1 && b->n == 1) {
            InfRgnSetRect(d, t.left, t.top, t.right, t.bottom);
            return InfRgnType(d);
        }
    }
    if (mode == RGN_DIFF) {
        RECT t;
        if (!a->n) {
            InfRgnSetEmpty(d);
            return NULLREGION;
        }
        if (!b->n || !IntersectRect(&t, &a->box, &b->box)) {
            InfRgnCopy(d, a);
            return InfRgnType(d);
        }
    }
    if ((mode == RGN_OR || mode == RGN_XOR) && !a->n) {
        InfRgnCopy(d, b);
        return InfRgnType(d);
    }
    if ((mode == RGN_OR || mode == RGN_XOR) && !b->n) {
        InfRgnCopy(d, a);
        return InfRgnType(d);
    }
    int ny = 0;
    int cap = (a->n + b->n) * 2 + 2;
    int *ys = HeapAlloc(GetProcessHeap(), 0, cap * sizeof(int));
    for (int i = 0; i < a->n; i++) {
        ys[ny++] = a->r[i].top;
        ys[ny++] = a->r[i].bottom;
    }
    for (int i = 0; i < b->n; i++) {
        ys[ny++] = b->r[i].top;
        ys[ny++] = b->r[i].bottom;
    }
    isort(ys, ny);
    RGN tmp;
    memset(&tmp, 0, sizeof tmp);
    int prev_start = -1, prev_n = 0;
    int ia[512], ib[512], io[512];
    for (int k = 0; k + 1 < ny; k++) {
        int y0 = ys[k], y1 = ys[k + 1];
        if (y0 == y1)
            continue;
        int na = band_intervals(a, y0, y1, ia, 510);
        int nb = band_intervals(b, y0, y1, ib, 510);
        int no = combine_intervals(ia, na, ib, nb, io, mode);
        if (!no) {
            prev_start = -1;
            continue;
        }
        /* coalesce with the previous band when it has the same intervals */
        if (prev_start >= 0 && prev_n == no / 2 && tmp.r[prev_start].bottom == y0) {
            bool same = true;
            for (int i = 0; i < no / 2; i++)
                if (tmp.r[prev_start + i].left != io[i * 2] || tmp.r[prev_start + i].right != io[i * 2 + 1]) {
                    same = false;
                    break;
                }
            if (same) {
                for (int i = 0; i < no / 2; i++)
                    tmp.r[prev_start + i].bottom = y1;
                continue;
            }
        }
        reserve(&tmp, tmp.n + no / 2);
        prev_start = tmp.n;
        prev_n = no / 2;
        for (int i = 0; i < no; i += 2)
            SetRect(&tmp.r[tmp.n++], io[i], y0, io[i + 1], y1);
    }
    HeapFree(GetProcessHeap(), 0, ys);
    /* move result into d (d may alias a or b) */
    InfSharedFree(d->r);
    d->r = tmp.r;
    d->n = tmp.n;
    d->cap = tmp.cap;
    update_box(d);
    return InfRgnType(d);
}

void WINAPI InfRgnIntersectRect(RGN *g, const RECT *r)
{
    if (g->n == 1) {
        RECT t;
        if (IntersectRect(&t, &g->r[0], r))
            InfRgnSetRect(g, t.left, t.top, t.right, t.bottom);
        else
            InfRgnSetEmpty(g);
        return;
    }
    RGN rr;
    RECT one = *r;
    rr.n = 1;
    rr.cap = 1;
    rr.r = &one;
    rr.box = one;
    InfRgnCombine(g, g, &rr, RGN_AND);
}

void WINAPI InfRgnSubtractRect(RGN *g, const RECT *r)
{
    RGN rr;
    RECT one = *r;
    if (IsRectEmpty(&one))
        return;
    rr.n = 1;
    rr.cap = 1;
    rr.r = &one;
    rr.box = one;
    InfRgnCombine(g, g, &rr, RGN_DIFF);
}

void WINAPI InfRgnUnionRect(RGN *g, const RECT *r)
{
    RGN rr;
    RECT one = *r;
    if (IsRectEmpty(&one))
        return;
    rr.n = 1;
    rr.cap = 1;
    rr.r = &one;
    rr.box = one;
    InfRgnCombine(g, g, &rr, RGN_OR);
}

/* ------------------------------------------------------------------ HRGN API */
RGN *WINAPI InfRgnFromHandle(HRGN h)
{
    GOBJ *o = gdi_get(h, GT_REGION);
    return o ? o->u.rgn : NULL;
}

static HRGN new_hrgn(RGN **out)
{
    HRGN h = gdi_alloc(GT_REGION);
    if (!h)
        return NULL;
    RGN *g = InfRgnNew();
    gdi_objects[H2I(h)].u.rgn = g;
    if (out)
        *out = g;
    return h;
}

HRGN WINAPI InfRgnToHandle(const RGN *src)
{
    RGN *g;
    LOCK();
    HRGN h = new_hrgn(&g);
    if (h)
        InfRgnCopy(g, src);
    UNLOCK();
    return h;
}

HRGN WINAPI CreateRectRgn(int l, int t, int r, int b)
{
    RGN *g;
    LOCK();
    HRGN h = new_hrgn(&g);
    if (h)
        InfRgnSetRect(g, l, t, r, b);
    UNLOCK();
    return h;
}

HRGN WINAPI CreateRectRgnIndirect(const RECT *r) { return CreateRectRgn(r->left, r->top, r->right, r->bottom); }

/* build a region from per-row spans */
static HRGN rgn_from_spans(int top, int rows, const int *x0, const int *x1)
{
    RGN *g;
    LOCK();
    HRGN h = new_hrgn(&g);
    if (!h) {
        UNLOCK();
        return NULL;
    }
    for (int y = 0; y < rows; y++) {
        if (x1[y] <= x0[y])
            continue;
        if (g->n && g->r[g->n - 1].bottom == top + y && g->r[g->n - 1].left == x0[y] &&
            g->r[g->n - 1].right == x1[y] && (g->n == 1 || g->r[g->n - 2].top != g->r[g->n - 1].top)) {
            g->r[g->n - 1].bottom++;
            continue;
        }
        reserve(g, g->n + 1);
        SetRect(&g->r[g->n++], x0[y], top + y, x1[y], top + y + 1);
    }
    update_box(g);
    UNLOCK();
    return h;
}

static void ellipse_spans(int l, int t, int r, int b, int *x0, int *x1)
{
    int w = r - l, h = b - t;
    double a = w / 2.0, bb = h / 2.0, cx = l + a, cy = t + bb;
    for (int y = 0; y < h; y++) {
        double dy = (t + y + 0.5) - cy;
        double v = 1.0 - (dy * dy) / (bb * bb);
        if (v < 0) {
            x0[y] = x1[y] = 0;
            continue;
        }
        double s = 0, x = v;
        /* square root by Newton iteration (no C runtime) */
        s = x;
        for (int i = 0; i < 20 && s > 0; i++)
            s = 0.5 * (s + x / s);
        double half = a * s;
        x0[y] = (int)(cx - half + 0.5);
        x1[y] = (int)(cx + half + 0.5);
    }
}

HRGN WINAPI CreateEllipticRgn(int l, int t, int r, int b)
{
    if (r < l) { int x = l; l = r; r = x; }
    if (b < t) { int x = t; t = b; b = x; }
    int h = b - t;
    if (h <= 0 || r <= l)
        return CreateRectRgn(0, 0, 0, 0);
    int *x0 = HeapAlloc(GetProcessHeap(), 0, h * sizeof(int) * 2);
    int *x1 = x0 + h;
    ellipse_spans(l, t, r, b, x0, x1);
    HRGN g = rgn_from_spans(t, h, x0, x1);
    HeapFree(GetProcessHeap(), 0, x0);
    return g;
}

HRGN WINAPI CreateEllipticRgnIndirect(const RECT *r) { return CreateEllipticRgn(r->left, r->top, r->right, r->bottom); }

HRGN WINAPI CreateRoundRectRgn(int l, int t, int r, int b, int ew, int eh)
{
    if (r < l) { int x = l; l = r; r = x; }
    if (b < t) { int x = t; t = b; b = x; }
    int h = b - t;
    if (h <= 0)
        return CreateRectRgn(0, 0, 0, 0);
    if (ew > r - l) ew = r - l;
    if (eh > h) eh = h;
    if (ew < 2 || eh < 2)
        return CreateRectRgn(l, t, r, b);
    int *x0 = HeapAlloc(GetProcessHeap(), 0, (h + eh) * sizeof(int) * 2);
    int *x1 = x0 + h + eh;
    int *e0 = HeapAlloc(GetProcessHeap(), 0, eh * sizeof(int) * 2);
    int *e1 = e0 + eh;
    ellipse_spans(l, t, l + ew, t + eh, e0, e1);
    int half = eh / 2;
    for (int y = 0; y < h; y++) {
        int ey = y < half ? y : (y >= h - (eh - half) ? y - (h - eh) : -1);
        if (ey < 0) {
            x0[y] = l;
            x1[y] = r;
        } else {
            int left_in = e0[ey] - l;
            int right_in = (l + ew) - e1[ey];
            x0[y] = l + left_in;
            x1[y] = r - right_in;
        }
    }
    HRGN g = rgn_from_spans(t, h, x0, x1);
    HeapFree(GetProcessHeap(), 0, x0);
    HeapFree(GetProcessHeap(), 0, e0);
    return g;
}

/* polygon scan conversion with even-odd or winding fill */
int poly_spans(const POINT *pts, const int *counts, int npolys, int mode, int y, int *xs, int max);

HRGN WINAPI CreatePolyPolygonRgn(const POINT *pts, const INT *counts, int npolys, int mode)
{
    int total = 0;
    int miny = 0x7FFFFFFF, maxy = -0x7FFFFFFF;
    for (int i = 0; i < npolys; i++)
        total += counts[i];
    for (int i = 0; i < total; i++) {
        if (pts[i].y < miny) miny = pts[i].y;
        if (pts[i].y > maxy) maxy = pts[i].y;
    }
    RGN *g;
    LOCK();
    HRGN h = new_hrgn(&g);
    if (!h || total < 3) {
        UNLOCK();
        return h;
    }
    int xs[256];
    for (int y = miny; y < maxy; y++) {
        int n = poly_spans(pts, counts, npolys, mode, y, xs, 256);
        for (int i = 0; i + 1 < n; i += 2) {
            if (xs[i + 1] <= xs[i])
                continue;
            reserve(g, g->n + 1);
            SetRect(&g->r[g->n++], xs[i], y, xs[i + 1], y + 1);
        }
    }
    update_box(g);
    /* normalise into banded form */
    RGN *e = InfRgnNew();
    InfRgnCombine(g, g, e, RGN_OR);
    InfRgnFree(e);
    UNLOCK();
    return h;
}

HRGN WINAPI CreatePolygonRgn(const POINT *pts, int n, int mode)
{
    INT c = n;
    return CreatePolyPolygonRgn(pts, &c, 1, mode);
}

int WINAPI CombineRgn(HRGN d, HRGN a, HRGN b, int mode)
{
    LOCK();
    RGN *gd = InfRgnFromHandle(d), *ga = InfRgnFromHandle(a), *gb = InfRgnFromHandle(b);
    int r = ERROR;
    if (gd && ga && (gb || mode == RGN_COPY))
        r = InfRgnCombine(gd, ga, gb ? gb : ga, mode);
    UNLOCK();
    return r;
}

int WINAPI OffsetRgn(HRGN h, int dx, int dy)
{
    LOCK();
    RGN *g = InfRgnFromHandle(h);
    int r = ERROR;
    if (g) {
        InfRgnOffset(g, dx, dy);
        r = InfRgnType(g);
    }
    UNLOCK();
    return r;
}

int WINAPI GetRgnBox(HRGN h, LPRECT r)
{
    LOCK();
    RGN *g = InfRgnFromHandle(h);
    int t = ERROR;
    if (g) {
        *r = g->box;
        t = InfRgnType(g);
    }
    UNLOCK();
    return t;
}

BOOL WINAPI SetRectRgn(HRGN h, int l, int t, int r, int b)
{
    LOCK();
    RGN *g = InfRgnFromHandle(h);
    if (g)
        InfRgnSetRect(g, l, t, r, b);
    UNLOCK();
    return g != NULL;
}

BOOL WINAPI PtInRegion(HRGN h, int x, int y)
{
    LOCK();
    RGN *g = InfRgnFromHandle(h);
    BOOL r = g && InfRgnPtIn(g, x, y);
    UNLOCK();
    return r;
}

BOOL WINAPI RectInRegion(HRGN h, const RECT *rc)
{
    LOCK();
    RGN *g = InfRgnFromHandle(h);
    BOOL r = g && InfRgnRectIn(g, rc);
    UNLOCK();
    return r;
}

BOOL WINAPI EqualRgn(HRGN a, HRGN b)
{
    LOCK();
    RGN *ga = InfRgnFromHandle(a), *gb = InfRgnFromHandle(b);
    BOOL r = ga && gb && ga->n == gb->n && !memcmp(ga->r, gb->r, ga->n * sizeof(RECT));
    UNLOCK();
    return r;
}

DWORD WINAPI GetRegionData(HRGN h, DWORD n, LPRGNDATA data)
{
    LOCK();
    RGN *g = InfRgnFromHandle(h);
    DWORD need = g ? sizeof(RGNDATAHEADER) + g->n * sizeof(RECT) : 0;
    if (g && data && n >= need) {
        data->rdh.dwSize = sizeof(RGNDATAHEADER);
        data->rdh.iType = RDH_RECTANGLES;
        data->rdh.nCount = g->n;
        data->rdh.nRgnSize = g->n * sizeof(RECT);
        data->rdh.rcBound = g->box;
        memcpy(data->Buffer, g->r, g->n * sizeof(RECT));
    }
    UNLOCK();
    return need;
}

HRGN WINAPI ExtCreateRegion(const XFORM *x, DWORD n, const RGNDATA *data)
{
    RGN *g;
    LOCK();
    HRGN h = new_hrgn(&g);
    if (h) {
        const RECT *rs = (const RECT *)data->Buffer;
        for (DWORD i = 0; i < data->rdh.nCount; i++)
            InfRgnUnionRect(g, &rs[i]);
    }
    UNLOCK();
    return h;
}
