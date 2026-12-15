/* msctls_progress32: a sunken well filled with highlight-coloured blocks
 * (or one smooth bar with PBS_SMOOTH), horizontal or vertical. */
#include "cc.h"

typedef struct {
    int lo, hi, pos, step;
    COLORREF bar, bk;
} PROG;

static void prog_paint(HWND h, HDC dc, PROG *p)
{
    RECT rc;
    GetClientRect(h, &rc);
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    BOOL vert = (style & PBS_VERTICAL) != 0;
    RECT in = rc;
    DrawEdge(dc, &in, BDR_SUNKENOUTER, BF_RECT | BF_ADJUST);
    COLORREF bk = p->bk == CLR_DEFAULT ? GetSysColor(COLOR_3DFACE) : p->bk;
    COLORREF bar = p->bar == CLR_DEFAULT ? GetSysColor(COLOR_HIGHLIGHT) : p->bar;
    cc_fill(dc, &in, bk);
    InflateRect(&in, -1, -1);
    int range = p->hi - p->lo;
    if (range <= 0 || in.right <= in.left || in.bottom <= in.top)
        return;
    int len = vert ? in.bottom - in.top : in.right - in.left;
    int fill = MulDiv(p->pos - p->lo, len, range);
    if (fill <= 0)
        return;
    if (style & PBS_SMOOTH) {
        RECT f = in;
        if (vert)
            f.top = f.bottom - fill;
        else
            f.right = f.left + fill;
        cc_fill(dc, &f, bar);
        return;
    }
    /* blocks two-thirds as wide as the bar is tall, with a one pixel gap */
    int thick = vert ? in.right - in.left : in.bottom - in.top;
    int block = thick * 2 / 3;
    if (block < 2)
        block = 2;
    for (int off = 0; off < fill; off += block + 1) {
        RECT f = in;
        int e = CC_MIN(off + block, len);
        if (vert) {
            f.bottom = in.bottom - off;
            f.top = in.bottom - e;
        } else {
            f.left = in.left + off;
            f.right = in.left + e;
        }
        cc_fill(dc, &f, bar);
    }
}

static int prog_setpos(HWND h, PROG *p, int pos)
{
    int old = p->pos;
    if (pos < p->lo)
        pos = p->lo;
    if (pos > p->hi)
        pos = p->hi;
    if (pos != p->pos) {
        p->pos = pos;
        InvalidateRect(h, NULL, FALSE);
    }
    return old;
}

static LRESULT CALLBACK prog_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    PROG *p = CC_GETSTATE(h);
    if (!p && msg != WM_NCCREATE)
        return DefWindowProcA(h, msg, wp, lp);
    switch (msg) {
    case WM_NCCREATE:
        p = CC_ALLOC(sizeof *p);
        if (!p)
            return FALSE;
        p->hi = 100;
        p->step = 10;
        p->bar = p->bk = CLR_DEFAULT;
        CC_SETSTATE(h, p);
        /* the well is drawn in the client area: drop the default client edge */
        SetWindowLongA(h, GWL_EXSTYLE, GetWindowLongA(h, GWL_EXSTYLE) & ~WS_EX_CLIENTEDGE);
        break;
    case WM_NCDESTROY:
        CC_FREE(p);
        CC_SETSTATE(h, 0);
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
    case WM_PRINTCLIENT: {
        PAINTSTRUCT ps;
        HDC dc = wp ? (HDC)wp : BeginPaint(h, &ps);
        prog_paint(h, dc, p);
        if (!wp)
            EndPaint(h, &ps);
        return 0;
    }
    case PBM_SETRANGE: {
        LRESULT old = MAKELONG(p->lo, p->hi);
        p->lo = LOWORD(lp);
        p->hi = HIWORD(lp);
        prog_setpos(h, p, p->pos);
        InvalidateRect(h, NULL, FALSE);
        return old;
    }
    case PBM_SETRANGE32: {
        LRESULT old = MAKELONG(p->lo, p->hi);
        p->lo = (int)wp;
        p->hi = (int)lp;
        prog_setpos(h, p, p->pos);
        InvalidateRect(h, NULL, FALSE);
        return old;
    }
    case PBM_GETRANGE: {
        PBRANGE *r = (PBRANGE *)lp;
        if (r) {
            r->iLow = p->lo;
            r->iHigh = p->hi;
        }
        return wp ? p->lo : p->hi;
    }
    case PBM_SETPOS:
        return prog_setpos(h, p, (int)wp);
    case PBM_GETPOS:
        return p->pos;
    case PBM_DELTAPOS:
        return prog_setpos(h, p, p->pos + (int)wp);
    case PBM_SETSTEP: {
        int o = p->step;
        p->step = (int)wp;
        return o;
    }
    case PBM_STEPIT: {
        int o = p->pos, n = p->pos + p->step;
        if (n > p->hi)
            n = p->lo + (n - p->hi);   /* wraps like the original */
        if (n < p->lo)
            n = p->hi;
        p->pos = n;
        InvalidateRect(h, NULL, FALSE);
        return o;
    }
    case PBM_SETBARCOLOR: {
        COLORREF o = p->bar;
        p->bar = (COLORREF)lp;
        InvalidateRect(h, NULL, FALSE);
        return o;
    }
    case PBM_SETBKCOLOR: {
        COLORREF o = p->bk;
        p->bk = (COLORREF)lp;
        InvalidateRect(h, NULL, FALSE);
        return o;
    }
    case WM_GETDLGCODE:
        return DLGC_STATIC;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

void progress_register(void) { cc_register(PROGRESS_CLASSA, prog_proc, CS_HREDRAW | CS_VREDRAW, NULL, NULL, 0); }
