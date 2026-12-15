/* msctls_trackbar32: a sunken channel with a raised thumb, tick marks on
 * one side, both or none, an optional selection range, vertical and
 * horizontal forms. Geometry is worked out along the "u" axis (the channel
 * direction) and "v" axis (across it) and mapped to x/y at the end, so the
 * vertical form is the horizontal one transposed. */
#include "cc.h"

typedef struct {
    int lo, hi, pos;
    int line, page;
    int freq;
    int *tics;
    int ntics;
    int selstart, selend;
    int thumblen;
    BOOL dragging;
    int dragoff;
    int pending;            /* page direction held down: -1 / +1 / 0 */
    HWND notify;
    HWND tooltips, buddy[2];
    BOOL focus;
} TRACK;

#define TICLEN 4

static BOOL vert(HWND h) { return (GetWindowLongA(h, GWL_STYLE) & TBS_VERT) != 0; }

typedef struct {
    int ulen;               /* client length along the channel */
    int vlen;
    int ch0, ch1;           /* channel ends (u) */
    int chv0, chv1;         /* channel across (v) */
    int th_w, th_len;       /* thumb width along u, length along v */
    int th_v0;              /* thumb top (v) */
    BOOL tics_top, tics_bottom, point_top, point_bottom;
} GEOM;

static void geom(HWND h, TRACK *t, GEOM *g)
{
    RECT rc;
    GetClientRect(h, &rc);
    DWORD s = GetWindowLongA(h, GWL_STYLE);
    BOOL v = (s & TBS_VERT) != 0;
    g->ulen = v ? rc.bottom : rc.right;
    g->vlen = v ? rc.right : rc.bottom;
    BOOL notics = (s & TBS_NOTICKS) != 0;
    g->tics_top = !notics && ((s & TBS_BOTH) || (s & TBS_TOP));
    g->tics_bottom = !notics && ((s & TBS_BOTH) || !(s & TBS_TOP));
    g->point_top = !(s & TBS_BOTH) && (s & TBS_TOP);
    g->point_bottom = !(s & TBS_BOTH) && !(s & TBS_TOP);
    int len = (s & TBS_FIXEDLENGTH) && t->thumblen ? t->thumblen : 21;
    int avail = g->vlen - (g->tics_top ? TICLEN + 3 : 2) - (g->tics_bottom ? TICLEN + 3 : 2);
    if (len > avail)
        len = avail;
    if (len < 8)
        len = 8;
    g->th_len = len;
    g->th_w = len / 2 + 1;
    if (g->th_w < 5)
        g->th_w = 5;
    g->th_v0 = (g->tics_top ? TICLEN + 3 : 2);
    g->ch0 = g->th_w / 2 + 4;
    g->ch1 = g->ulen - g->th_w / 2 - 4;
    if (g->ch1 <= g->ch0)
        g->ch1 = g->ch0 + 1;
    /* the channel runs through the square part of the thumb */
    int square = g->th_len - ((g->point_top || g->point_bottom) ? g->th_w / 2 : 0);
    int c = g->th_v0 + (g->point_top ? g->th_w / 2 : 0) + square / 2;
    g->chv0 = c - 2;
    g->chv1 = c + 2;
    if (s & TBS_ENABLESELRANGE) {
        g->chv0 -= 2;
        g->chv1 += 2;
    }
}

static int pos_to_u(TRACK *t, GEOM *g, int pos)
{
    if (t->hi <= t->lo)
        return g->ch0;
    return g->ch0 + MulDiv(pos - t->lo, g->ch1 - g->ch0, t->hi - t->lo);
}

static int u_to_pos(TRACK *t, GEOM *g, int u)
{
    if (g->ch1 <= g->ch0)
        return t->lo;
    int p = t->lo + MulDiv(u - g->ch0, t->hi - t->lo, g->ch1 - g->ch0);
    return CC_MAX(t->lo, CC_MIN(t->hi, p));
}

static RECT mkrect(BOOL v, int u0, int v0, int u1, int v1)
{
    RECT r;
    if (v)
        SetRect(&r, v0, u0, v1, u1);
    else
        SetRect(&r, u0, v0, u1, v1);
    return r;
}

static POINT mkpt(BOOL v, int u, int w)
{
    POINT p;
    p.x = v ? w : u;
    p.y = v ? u : w;
    return p;
}

static RECT thumb_rect(HWND h, TRACK *t, GEOM *g)
{
    int u = pos_to_u(t, g, t->pos);
    return mkrect(vert(h), u - g->th_w / 2, g->th_v0, u - g->th_w / 2 + g->th_w, g->th_v0 + g->th_len);
}

static void line(HDC dc, BOOL v, int u0, int w0, int u1, int w1, COLORREF c)
{
    HPEN p = CreatePen(PS_SOLID, 1, c);
    HGDIOBJ o = SelectObject(dc, p);
    POINT a = mkpt(v, u0, w0), b = mkpt(v, u1, w1);
    MoveToEx(dc, a.x, a.y, NULL);
    LineTo(dc, b.x, b.y);
    SelectObject(dc, o);
    DeleteObject(p);
}

static void draw_thumb(HDC dc, HWND h, TRACK *t, GEOM *g)
{
    BOOL v = vert(h);
    DWORD s = GetWindowLongA(h, GWL_STYLE);
    if (s & TBS_NOTHUMB)
        return;
    int u = pos_to_u(t, g, t->pos);
    int u0 = u - g->th_w / 2, u1 = u0 + g->th_w - 1;
    int v0 = g->th_v0, v1 = g->th_v0 + g->th_len - 1;
    int pt = g->th_w / 2;       /* depth of the point */
    int sq0 = v0 + (g->point_top ? pt : 0), sq1 = v1 - (g->point_bottom ? pt : 0);
    COLORREF face = GetSysColor(COLOR_3DFACE), hi = GetSysColor(COLOR_3DHILIGHT), lt = GetSysColor(COLOR_3DLIGHT),
             sh = GetSysColor(COLOR_3DSHADOW), dk = GetSysColor(COLOR_3DDKSHADOW);
    /* body */
    HBRUSH fb = CreateSolidBrush(face);
    HGDIOBJ ob = SelectObject(dc, fb), op = SelectObject(dc, GetStockObject(NULL_PEN));
    POINT poly[6];
    int n = 0;
    poly[n++] = mkpt(v, u0, sq0);
    if (g->point_top)
        poly[n++] = mkpt(v, u0 + pt, v0);
    poly[n++] = mkpt(v, u1, sq0);
    poly[n++] = mkpt(v, u1, sq1);
    if (g->point_bottom)
        poly[n++] = mkpt(v, u0 + pt, v1);
    poly[n++] = mkpt(v, u0, sq1);
    Polygon(dc, poly, n);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(fb);
    /* edges: light left/top, dark right/bottom */
    line(dc, v, u0, sq0, u0, sq1 + 1, hi);
    line(dc, v, u0 + 1, sq0 + 1, u0 + 1, sq1, lt);
    if (!g->point_top)
        line(dc, v, u0, v0, u1, v0, hi);
    else {
        line(dc, v, u0, sq0, u0 + pt, v0 - 1, hi);
        line(dc, v, u0 + pt, v0, u1 + 1, sq0 + 1, dk);
        line(dc, v, u0 + pt, v0 + 1, u1, sq0 + 1, sh);
    }
    line(dc, v, u1, sq0, u1, sq1 + 1, dk);
    line(dc, v, u1 - 1, sq0 + (g->point_top ? 0 : 1), u1 - 1, sq1, sh);
    if (!g->point_bottom) {
        line(dc, v, u0, v1, u1 + 1, v1, dk);
        line(dc, v, u0 + 1, v1 - 1, u1, v1 - 1, sh);
    } else {
        line(dc, v, u0, sq1, u0 + pt, v1, hi);
        line(dc, v, u1, sq1, u0 + pt - 1, v1 + 1, dk);
        line(dc, v, u1 - 1, sq1, u0 + pt - 1, v1, sh);
    }
}

static void draw_tic(HDC dc, BOOL v, int u, GEOM *g, int len)
{
    COLORREF c = GetSysColor(COLOR_BTNTEXT);
    if (g->tics_bottom) {
        int w0 = g->th_v0 + g->th_len + 2;
        line(dc, v, u, w0, u, w0 + len, c);
    }
    if (g->tics_top) {
        int w1 = g->th_v0 - 2;
        line(dc, v, u, w1 - len, u, w1, c);
    }
}

static void track_paint(HWND h, HDC dc, TRACK *t)
{
    RECT rc;
    GetClientRect(h, &rc);
    DWORD s = GetWindowLongA(h, GWL_STYLE);
    BOOL v = (s & TBS_VERT) != 0;
    HBRUSH bg = (HBRUSH)SendMessageA(t->notify ? t->notify : GetParent(h), WM_CTLCOLORSTATIC, (WPARAM)dc, (LPARAM)h);
    FillRect(dc, &rc, bg ? bg : GetSysColorBrush(COLOR_3DFACE));
    GEOM g;
    geom(h, t, &g);
    RECT ch = mkrect(v, g.ch0 - 2, g.chv0, g.ch1 + 3, g.chv1);
    DrawEdge(dc, &ch, EDGE_SUNKEN, BF_RECT | BF_ADJUST);
    cc_fill_sys(dc, &ch, COLOR_WINDOW);
    if ((s & TBS_ENABLESELRANGE) && t->selend > t->selstart) {
        RECT sel = mkrect(v, pos_to_u(t, &g, t->selstart), g.chv0 + 2, pos_to_u(t, &g, t->selend) + 1, g.chv1 - 2);
        cc_fill_sys(dc, &sel, COLOR_HIGHLIGHT);
    }
    if (!(s & TBS_NOTICKS)) {
        draw_tic(dc, v, g.ch0, &g, TICLEN);
        draw_tic(dc, v, g.ch1, &g, TICLEN);
        if ((s & TBS_AUTOTICKS) && t->freq > 0)
            for (int p = t->lo + t->freq; p < t->hi; p += t->freq)
                draw_tic(dc, v, pos_to_u(t, &g, p), &g, TICLEN - 1);
        for (int i = 0; i < t->ntics; i++)
            if (t->tics[i] > t->lo && t->tics[i] < t->hi)
                draw_tic(dc, v, pos_to_u(t, &g, t->tics[i]), &g, TICLEN - 1);
        if ((s & TBS_ENABLESELRANGE) && t->selend > t->selstart) {
            draw_tic(dc, v, pos_to_u(t, &g, t->selstart), &g, TICLEN + 1);
            draw_tic(dc, v, pos_to_u(t, &g, t->selend), &g, TICLEN + 1);
        }
    }
    draw_thumb(dc, h, t, &g);
    if (t->focus) {
        SetTextColor(dc, RGB(0, 0, 0));
        SetBkColor(dc, RGB(255, 255, 255));
        DrawFocusRect(dc, &rc);
    }
}

static void notify(HWND h, TRACK *t, int code, int pos)
{
    HWND p = t->notify ? t->notify : GetParent(h);
    if (p)
        SendMessageA(p, vert(h) ? WM_VSCROLL : WM_HSCROLL, MAKEWPARAM(code, pos), (LPARAM)h);
}

static void set_pos(HWND h, TRACK *t, int pos, BOOL redraw)
{
    if (pos < t->lo)
        pos = t->lo;
    if (pos > t->hi)
        pos = t->hi;
    if (pos == t->pos)
        return;
    t->pos = pos;
    if (redraw)
        InvalidateRect(h, NULL, FALSE);
}

static void move_by(HWND h, TRACK *t, int delta, int code)
{
    int old = t->pos;
    set_pos(h, t, t->pos + delta, TRUE);
    if (t->pos != old)
        notify(h, t, code, t->pos);
}

static void page_step(HWND h, TRACK *t, POINT pt)
{
    GEOM g;
    geom(h, t, &g);
    int u = vert(h) ? pt.y : pt.x;
    int tu = pos_to_u(t, &g, t->pos);
    if (t->pending < 0 && u < tu - g.th_w / 2)
        move_by(h, t, -t->page, TB_PAGEUP);
    else if (t->pending > 0 && u > tu + g.th_w / 2)
        move_by(h, t, t->page, TB_PAGEDOWN);
}

static LRESULT CALLBACK track_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    TRACK *t = CC_GETSTATE(h);
    if (!t && msg != WM_NCCREATE)
        return DefWindowProcA(h, msg, wp, lp);
    switch (msg) {
    case WM_NCCREATE:
        t = CC_ALLOC(sizeof *t);
        if (!t)
            return FALSE;
        t->hi = 100;
        t->line = 1;
        t->page = 20;
        t->freq = 1;
        t->notify = ((CREATESTRUCTA *)lp)->hwndParent;
        CC_SETSTATE(h, t);
        break;
    case WM_NCDESTROY:
        CC_FREE(t->tics);
        CC_FREE(t);
        CC_SETSTATE(h, 0);
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
    case WM_PRINTCLIENT: {
        PAINTSTRUCT ps;
        HDC dc = wp ? (HDC)wp : BeginPaint(h, &ps);
        track_paint(h, dc, t);
        if (!wp)
            EndPaint(h, &ps);
        return 0;
    }
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        t->focus = msg == WM_SETFOCUS;
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_ENABLE:
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTARROWS;
    case WM_LBUTTONDOWN: {
        SetFocus(h);
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        GEOM g;
        geom(h, t, &g);
        RECT tr = thumb_rect(h, t, &g);
        InflateRect(&tr, 1, 1);
        SetCapture(h);
        if (PtInRect(&tr, pt)) {
            t->dragging = TRUE;
            t->dragoff = (vert(h) ? pt.y : pt.x) - pos_to_u(t, &g, t->pos);
        } else {
            int u = vert(h) ? pt.y : pt.x;
            t->pending = u < pos_to_u(t, &g, t->pos) ? -1 : 1;
            page_step(h, t, pt);
            SetTimer(h, 1, 400, NULL);
        }
        return 0;
    }
    case WM_TIMER:
        if (wp == 1 && t->pending) {
            SetTimer(h, 1, 100, NULL);
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(h, &pt);
            page_step(h, t, pt);
        }
        return 0;
    case WM_MOUSEMOVE:
        if (t->dragging) {
            GEOM g;
            geom(h, t, &g);
            int u = (vert(h) ? (short)HIWORD(lp) : (short)LOWORD(lp)) - t->dragoff;
            int np = u_to_pos(t, &g, u);
            if (np != t->pos) {
                set_pos(h, t, np, TRUE);
                notify(h, t, TB_THUMBTRACK, t->pos);
            }
        }
        return 0;
    case WM_LBUTTONUP:
    case WM_CAPTURECHANGED:
        if (t->dragging) {
            t->dragging = FALSE;
            notify(h, t, TB_THUMBPOSITION, t->pos);
            notify(h, t, TB_ENDTRACK, 0);
        } else if (t->pending) {
            t->pending = 0;
            KillTimer(h, 1);
            notify(h, t, TB_ENDTRACK, 0);
        }
        if (msg == WM_LBUTTONUP && GetCapture() == h)
            ReleaseCapture();
        return 0;
    case WM_KEYDOWN: {
        BOOL v = vert(h);
        switch (wp) {
        case VK_LEFT:
        case VK_UP:
            move_by(h, t, -t->line, TB_LINEUP);
            break;
        case VK_RIGHT:
        case VK_DOWN:
            move_by(h, t, t->line, TB_LINEDOWN);
            break;
        case VK_PRIOR:
            move_by(h, t, -t->page, TB_PAGEUP);
            break;
        case VK_NEXT:
            move_by(h, t, t->page, TB_PAGEDOWN);
            break;
        case VK_HOME:
            move_by(h, t, t->lo - t->pos, TB_TOP);
            break;
        case VK_END:
            move_by(h, t, t->hi - t->pos, TB_BOTTOM);
            break;
        default:
            return 0;
        }
        (void)v;
        return 0;
    }
    case WM_KEYUP:
        if (wp == VK_LEFT || wp == VK_RIGHT || wp == VK_UP || wp == VK_DOWN || wp == VK_PRIOR || wp == VK_NEXT ||
            wp == VK_HOME || wp == VK_END)
            notify(h, t, TB_ENDTRACK, 0);
        return 0;
    case TBM_GETPOS:
        return t->pos;
    case TBM_SETPOS:
        set_pos(h, t, (int)lp, wp != 0);
        if (!wp)
            InvalidateRect(h, NULL, FALSE);
        return 0;
    case TBM_GETRANGEMIN:
        return t->lo;
    case TBM_GETRANGEMAX:
        return t->hi;
    case TBM_SETRANGE:
        t->lo = (short)LOWORD(lp);
        t->hi = (short)HIWORD(lp);
        goto range;
    case TBM_SETRANGEMIN:
        t->lo = (int)lp;
        goto range;
    case TBM_SETRANGEMAX:
        t->hi = (int)lp;
    range:
        if (t->hi < t->lo)
            t->hi = t->lo;
        if (t->page > (t->hi - t->lo) / 5 + 1)
            t->page = (t->hi - t->lo) / 5 > 0 ? (t->hi - t->lo) / 5 : 1;
        set_pos(h, t, t->pos, FALSE);
        if (wp)
            InvalidateRect(h, NULL, FALSE);
        return 0;
    case TBM_SETTICFREQ:
        t->freq = (int)wp;
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case TBM_SETTIC: {
        int *n = CC_REALLOC(t->tics, (t->ntics + 1) * sizeof(int));
        if (!n)
            return FALSE;
        t->tics = n;
        t->tics[t->ntics++] = (int)lp;
        /* keep them sorted so TBM_GETTIC indexes in order */
        for (int i = t->ntics - 1; i > 0 && t->tics[i] < t->tics[i - 1]; i--) {
            int x = t->tics[i];
            t->tics[i] = t->tics[i - 1];
            t->tics[i - 1] = x;
        }
        InvalidateRect(h, NULL, FALSE);
        return TRUE;
    }
    case TBM_CLEARTICS:
        CC_FREE(t->tics);
        t->tics = NULL;
        t->ntics = 0;
        if (wp)
            InvalidateRect(h, NULL, FALSE);
        return 0;
    case TBM_GETNUMTICS: {
        DWORD s = GetWindowLongA(h, GWL_STYLE);
        if (s & TBS_NOTICKS)
            return 0;
        int n = 2 + t->ntics;
        if ((s & TBS_AUTOTICKS) && t->freq > 0)
            n = 2 + (t->hi - t->lo - 1) / t->freq;
        return n;
    }
    case TBM_GETTIC:
        return wp < (WPARAM)t->ntics ? t->tics[wp] : -1;
    case TBM_GETPTICS:
        return (LRESULT)t->tics;
    case TBM_GETTICPOS: {
        if (wp >= (WPARAM)t->ntics)
            return -1;
        GEOM g;
        geom(h, t, &g);
        return pos_to_u(t, &g, t->tics[wp]);
    }
    case TBM_SETPAGESIZE: {
        int o = t->page;
        t->page = (int)lp;
        return o;
    }
    case TBM_GETPAGESIZE:
        return t->page;
    case TBM_SETLINESIZE: {
        int o = t->line;
        t->line = (int)lp;
        return o;
    }
    case TBM_GETLINESIZE:
        return t->line;
    case TBM_SETSEL:
        t->selstart = (short)LOWORD(lp);
        t->selend = (short)HIWORD(lp);
        if (wp)
            InvalidateRect(h, NULL, FALSE);
        return 0;
    case TBM_SETSELSTART:
        t->selstart = (int)lp;
        if (wp)
            InvalidateRect(h, NULL, FALSE);
        return 0;
    case TBM_SETSELEND:
        t->selend = (int)lp;
        if (wp)
            InvalidateRect(h, NULL, FALSE);
        return 0;
    case TBM_GETSELSTART:
        return t->selstart;
    case TBM_GETSELEND:
        return t->selend;
    case TBM_CLEARSEL:
        t->selstart = t->selend = 0;
        if (wp)
            InvalidateRect(h, NULL, FALSE);
        return 0;
    case TBM_GETTHUMBRECT: {
        GEOM g;
        geom(h, t, &g);
        if (lp)
            *(RECT *)lp = thumb_rect(h, t, &g);
        return 0;
    }
    case TBM_GETCHANNELRECT: {
        GEOM g;
        geom(h, t, &g);
        /* reported in horizontal terms, like the original */
        if (lp)
            SetRect((RECT *)lp, g.ch0 - 2, g.chv0, g.ch1 + 3, g.chv1);
        return 0;
    }
    case TBM_SETTHUMBLENGTH:
        t->thumblen = (int)wp;
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case TBM_GETTHUMBLENGTH: {
        GEOM g;
        geom(h, t, &g);
        return g.th_len;
    }
    case TBM_SETTOOLTIPS:
        t->tooltips = (HWND)wp;
        return 0;
    case TBM_GETTOOLTIPS:
        return (LRESULT)t->tooltips;
    case TBM_SETBUDDY: {
        int i = wp ? 0 : 1;
        HWND o = t->buddy[i];
        t->buddy[i] = (HWND)lp;
        return (LRESULT)o;
    }
    case TBM_GETBUDDY:
        return (LRESULT)t->buddy[wp ? 0 : 1];
    case WM_SIZE:
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

void trackbar_register(void) { cc_register(TRACKBAR_CLASSA, track_proc, CS_DBLCLKS, NULL, NULL, 0); }
