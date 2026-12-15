/* Scroll bars: the ones in a window's non-client area (WS_HSCROLL,
 * WS_VSCROLL) and the SCROLLBAR control share one implementation: geometry,
 * drawing, SetScrollInfo & co., and the modal tracking loop with
 * auto-repeat and thumb dragging. */
#include "user.h"

#define MIN_THUMB 8

/* ------------------------------------------------------------------ state */
static SBINFO **slot_for(WND *w, int bar)
{
    if (bar == SB_HORZ)
        return &w->hsb;
    if (bar == SB_VERT)
        return &w->vsb;
    return &w->hsb;     /* SB_CTL: the control keeps its data in the first slot */
}

static SBINFO *sb_get(WND *w, int bar, BOOL create)
{
    SBINFO **s = slot_for(w, bar);
    if (!*s && create) {
        *s = InfSharedZalloc(sizeof(SBINFO));
        if (*s) {
            (*s)->max = bar == SB_CTL ? 0 : 100;
        }
    }
    return *s;
}

void scroll_free(WND *w)
{
    if (w->hsb)
        InfSharedFree(w->hsb);
    if (w->vsb)
        InfSharedFree(w->vsb);
    w->hsb = w->vsb = NULL;
}

/* ------------------------------------------------------------------ geometry */
typedef struct {
    RECT bar;           /* the whole bar, window coordinates (NC) or client coordinates (control) */
    BOOL vert;
    int arrow;          /* arrow button length */
    int thumb_pos, thumb_len;   /* along the bar, relative to the bar start; len 0 = no thumb */
    int track_start, track_len;
} SBGEOM;

static BOOL is_ctl_vert(WND *w) { return (w->style & SBS_VERT) != 0; }

static void geom(WND *w, int bar, const RECT *r, SBGEOM *g)
{
    SBINFO *s = sb_get(w, bar, FALSE);
    g->bar = *r;
    g->vert = bar == SB_VERT || (bar == SB_CTL && is_ctl_vert(w));
    int len = g->vert ? rect_h(r) : rect_w(r);
    int thick = g->vert ? rect_w(r) : rect_h(r);
    g->arrow = thick;
    if (len < 2 * thick)
        g->arrow = len / 2;
    g->track_start = g->arrow;
    g->track_len = len - 2 * g->arrow;
    g->thumb_len = 0;
    g->thumb_pos = g->track_start;
    if (!s)
        return;
    int range = s->max - s->min;
    BOOL disabled = (s->flags & ESB_DISABLE_BOTH) == ESB_DISABLE_BOTH || range <= 0 ||
                    (s->page && s->page > (UINT)range);
    if (w->style & WS_DISABLED)
        disabled = TRUE;
    if (disabled || g->track_len < MIN_THUMB)
        return;
    int tl = s->page ? MulDiv(g->track_len, s->page, range + 1) : thick;
    if (tl < MIN_THUMB)
        tl = MIN_THUMB;
    if (tl > g->track_len)
        tl = g->track_len;
    int span = range - (s->page ? (int)s->page - 1 : 0);
    int pos = s->pos - s->min;
    if (span <= 0)
        span = 1;
    g->thumb_len = tl;
    g->thumb_pos = g->track_start + MulDiv(g->track_len - tl, imax(0, imin(pos, span)), span);
}

/* the bar's rectangle: window coordinates for NC bars, client coordinates for controls */
static BOOL bar_rect(WND *w, int bar, RECT *r)
{
    if (bar == SB_CTL) {
        SetRect(r, 0, 0, rect_w(&w->rc), rect_h(&w->rc));
        return TRUE;
    }
    RECT h, v;
    scroll_nc_rects(w, &h, &v);
    *r = bar == SB_HORZ ? h : v;
    return !IsRectEmpty(r);
}

/* window coordinates of the NC scroll bars, derived from the client rect and the styles */
void scroll_nc_rects(WND *w, RECT *h, RECT *v)
{
    SetRectEmpty(h);
    SetRectEmpty(v);
    RECT wr, cr;
    wnd_screen_rect(w, &wr);
    wnd_client_screen(w, &cr);
    OffsetRect(&cr, -wr.left, -wr.top);
    BOOL vs = (w->style & WS_VSCROLL) != 0, hs = (w->style & WS_HSCROLL) != 0;
    int cx = sys_metrics[SM_CXVSCROLL], cy = sys_metrics[SM_CYHSCROLL];
    if (vs)
        SetRect(v, cr.right, cr.top, cr.right + cx, cr.bottom);
    if (hs)
        SetRect(h, cr.left, cr.bottom, cr.right, cr.bottom + cy);
}

/* hit parts */
enum { SBH_NONE, SBH_ARROW1, SBH_PAGE1, SBH_THUMB, SBH_PAGE2, SBH_ARROW2 };

static int hit(const SBGEOM *g, POINT p)
{
    if (!PtInRect(&g->bar, p))
        return SBH_NONE;
    int along = g->vert ? p.y - g->bar.top : p.x - g->bar.left;
    int len = g->vert ? rect_h(&g->bar) : rect_w(&g->bar);
    if (along < g->arrow)
        return SBH_ARROW1;
    if (along >= len - g->arrow)
        return SBH_ARROW2;
    if (!g->thumb_len)
        return SBH_NONE;
    if (along < g->thumb_pos)
        return SBH_PAGE1;
    if (along < g->thumb_pos + g->thumb_len)
        return SBH_THUMB;
    return SBH_PAGE2;
}

/* ------------------------------------------------------------------ drawing */
static HBRUSH dither_brush(COLORREF a, COLORREF b, HBITMAP *bm_out)
{
    static const WORD pat[8] = { 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA };
    HBITMAP bm = CreateBitmap(8, 8, 1, 1, pat);
    HBRUSH br = CreatePatternBrush(bm);
    *bm_out = bm;
    return br;
}

static void part_rect(const SBGEOM *g, int part, RECT *r)
{
    *r = g->bar;
    int a, b;
    int len = g->vert ? rect_h(&g->bar) : rect_w(&g->bar);
    switch (part) {
    case SBH_ARROW1: a = 0; b = g->arrow; break;
    case SBH_ARROW2: a = len - g->arrow; b = len; break;
    case SBH_PAGE1: a = g->track_start; b = g->thumb_len ? g->thumb_pos : g->track_start + g->track_len; break;
    case SBH_THUMB: a = g->thumb_pos; b = g->thumb_pos + g->thumb_len; break;
    case SBH_PAGE2: a = g->thumb_len ? g->thumb_pos + g->thumb_len : g->track_start; b = g->track_start + g->track_len; break;
    default: SetRectEmpty(r); return;
    }
    if (g->vert) {
        r->top = g->bar.top + a;
        r->bottom = g->bar.top + b;
    } else {
        r->left = g->bar.left + a;
        r->right = g->bar.left + b;
    }
}

static void draw_bar(HDC dc, WND *w, int bar, const SBGEOM *g, int pressed, HBRUSH trackbrush)
{
    SBINFO *s = sb_get(w, bar, FALSE);
    UINT fl = s ? s->flags : 0;
    int range = s ? s->max - s->min : 0;
    BOOL disabled = (w->style & WS_DISABLED) || range <= 0 || (fl & ESB_DISABLE_BOTH) == ESB_DISABLE_BOTH ||
                    (s && s->page && s->page > (UINT)range);
    RECT r;
    part_rect(g, SBH_ARROW1, &r);
    if (!IsRectEmpty(&r))
        DrawFrameControl(dc, &r, DFC_SCROLL, (g->vert ? DFCS_SCROLLUP : DFCS_SCROLLLEFT) |
                                                 (pressed == SBH_ARROW1 ? DFCS_PUSHED | DFCS_FLAT : 0) |
                                                 ((disabled || (fl & ESB_DISABLE_LTUP)) ? DFCS_INACTIVE : 0));
    part_rect(g, SBH_ARROW2, &r);
    if (!IsRectEmpty(&r))
        DrawFrameControl(dc, &r, DFC_SCROLL, (g->vert ? DFCS_SCROLLDOWN : DFCS_SCROLLRIGHT) |
                                                 (pressed == SBH_ARROW2 ? DFCS_PUSHED | DFCS_FLAT : 0) |
                                                 ((disabled || (fl & ESB_DISABLE_RTDN)) ? DFCS_INACTIVE : 0));
    /* the track: a dither of highlight and face (darker where pressed) */
    HBITMAP bm;
    HBRUSH dither = dither_brush(0, 0, &bm);
    for (int part = SBH_PAGE1; part <= SBH_PAGE2; part += 2) {
        part_rect(g, part, &r);
        if (IsRectEmpty(&r))
            continue;
        if (trackbrush)
            FillRect(dc, &r, trackbrush);
        else {
            COLORREF ot = SetTextColor(dc, GetSysColor(pressed == part ? COLOR_3DDKSHADOW : COLOR_3DHILIGHT));
            COLORREF ob = SetBkColor(dc, GetSysColor(pressed == part ? COLOR_3DSHADOW : COLOR_SCROLLBAR));
            FillRect(dc, &r, dither);
            SetTextColor(dc, ot);
            SetBkColor(dc, ob);
        }
    }
    DeleteObject(dither);
    DeleteObject(bm);
    if (g->thumb_len) {
        part_rect(g, SBH_THUMB, &r);
        DrawEdge(dc, &r, EDGE_RAISED, BF_RECT | BF_MIDDLE);
    }
}

void scroll_draw_nc(HDC dc, HWND h, int bar)
{
    LOCK();
    WND *w = wnd_get(h);
    RECT r;
    if (!w || !bar_rect(w, bar, &r)) {
        UNLOCK();
        return;
    }
    SBGEOM g;
    geom(w, bar, &r, &g);
    draw_bar(dc, w, bar, &g, 0, NULL);
    UNLOCK();
}

static void redraw_bar(HWND h, int bar)
{
    LOCK();
    WND *w = wnd_get(h);
    BOOL vis = w && wnd_is_visible(w);
    UNLOCK();
    if (!vis)
        return;
    if (bar == SB_CTL) {
        InvalidateRect(h, NULL, FALSE);
        return;
    }
    HDC dc = GetDCEx(h, NULL, DCX_WINDOW | DCX_USESTYLE);
    if (dc) {
        scroll_draw_nc(dc, h, bar);
        ReleaseDC(h, dc);
    }
}

/* ------------------------------------------------------------------ API */
static void show_bar(HWND h, int bar, BOOL show)
{
    DWORD bits = bar == SB_HORZ ? WS_HSCROLL : bar == SB_VERT ? WS_VSCROLL : WS_HSCROLL | WS_VSCROLL;
    LOCK();
    WND *w = wnd_get(h);
    if (!w) {
        UNLOCK();
        return;
    }
    DWORD old = w->style;
    if (show)
        w->style |= bits;
    else
        w->style &= ~bits;
    BOOL changed = old != w->style;
    UNLOCK();
    if (changed)
        SetWindowPos(h, 0, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

int WINAPI SetScrollInfo(HWND h, int bar, LPCSCROLLINFO si, BOOL redraw)
{
    if (!si || (si->cbSize != sizeof(SCROLLINFO) && si->cbSize != sizeof(SCROLLINFO) - 4))
        return 0;
    LOCK();
    WND *w = wnd_get_valid(h);
    if (!w) {
        UNLOCK();
        return 0;
    }
    SBINFO *s = sb_get(w, bar, TRUE);
    if (!s) {
        UNLOCK();
        return 0;
    }
    if (si->fMask & SIF_RANGE) {
        s->min = si->nMin;
        s->max = si->nMax;
        if (s->max < s->min)
            s->max = s->min;
    }
    if (si->fMask & SIF_PAGE)
        s->page = si->nPage;
    int range = s->max - s->min;
    if (s->page > (UINT)range + 1)
        s->page = range + 1;
    if (si->fMask & SIF_POS)
        s->pos = si->nPos;
    int maxpos = s->max - (s->page ? (int)s->page - 1 : 0);
    if (s->pos > maxpos)
        s->pos = maxpos;
    if (s->pos < s->min)
        s->pos = s->min;
    int pos = s->pos;
    BOOL empty = range <= 0 || (s->page && (int)s->page > range);
    DWORD styles = w->style;
    UNLOCK();
    if (bar != SB_CTL && (si->fMask & (SIF_RANGE | SIF_PAGE))) {
        if (si->fMask & SIF_DISABLENOSCROLL) {
            if (!(styles & (bar == SB_HORZ ? WS_HSCROLL : WS_VSCROLL)))
                show_bar(h, bar, TRUE);
            EnableScrollBar(h, bar, empty ? ESB_DISABLE_BOTH : ESB_ENABLE_BOTH);
        } else
            show_bar(h, bar, !empty);
    }
    if (redraw)
        redraw_bar(h, bar);
    return pos;
}

BOOL WINAPI GetScrollInfo(HWND h, int bar, LPSCROLLINFO si)
{
    if (!si)
        return FALSE;
    LOCK();
    WND *w = wnd_get_valid(h);
    SBINFO *s = w ? sb_get(w, bar, FALSE) : NULL;
    if (!s) {
        UNLOCK();
        return FALSE;
    }
    if (si->fMask & SIF_RANGE) {
        si->nMin = s->min;
        si->nMax = s->max;
    }
    if (si->fMask & SIF_PAGE)
        si->nPage = s->page;
    if (si->fMask & SIF_POS)
        si->nPos = s->pos;
    if (si->fMask & SIF_TRACKPOS)
        si->nTrackPos = s->trackpos;
    UNLOCK();
    return TRUE;
}

int WINAPI SetScrollPos(HWND h, int bar, int pos, BOOL redraw)
{
    int old = GetScrollPos(h, bar);
    SCROLLINFO si = { sizeof si, SIF_POS, 0, 0, 0, pos, 0 };
    SetScrollInfo(h, bar, &si, redraw);
    return old;
}

int WINAPI GetScrollPos(HWND h, int bar)
{
    SCROLLINFO si = { sizeof si, SIF_POS, 0, 0, 0, 0, 0 };
    if (!GetScrollInfo(h, bar, &si))
        return 0;
    return si.nPos;
}

BOOL WINAPI SetScrollRange(HWND h, int bar, int mn, int mx, BOOL redraw)
{
    SCROLLINFO si = { sizeof si, SIF_RANGE, mn, mx, 0, 0, 0 };
    SetScrollInfo(h, bar, &si, redraw);
    return TRUE;
}

BOOL WINAPI GetScrollRange(HWND h, int bar, LPINT mn, LPINT mx)
{
    SCROLLINFO si = { sizeof si, SIF_RANGE, 0, 0, 0, 0, 0 };
    BOOL ok = GetScrollInfo(h, bar, &si);
    if (mn)
        *mn = ok ? si.nMin : 0;
    if (mx)
        *mx = ok ? si.nMax : 0;
    return TRUE;
}

BOOL WINAPI ShowScrollBar(HWND h, int bar, BOOL show)
{
    if (bar == SB_CTL) {
        ShowWindow(h, show ? SW_SHOW : SW_HIDE);
        return TRUE;
    }
    show_bar(h, bar, show);
    return TRUE;
}

BOOL WINAPI EnableScrollBar(HWND h, UINT bar, UINT arrows)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    if (!w) {
        UNLOCK();
        return FALSE;
    }
    BOOL changed = FALSE;
    for (int b = SB_HORZ; b <= SB_CTL; b++) {
        if (bar != SB_BOTH && (int)bar != b)
            continue;
        if (bar == SB_BOTH && b == SB_CTL)
            continue;
        SBINFO *s = sb_get(w, b, TRUE);
        if (s && s->flags != arrows) {
            s->flags = arrows;
            changed = TRUE;
        }
    }
    UNLOCK();
    if (changed) {
        if (bar == SB_BOTH) {
            redraw_bar(h, SB_HORZ);
            redraw_bar(h, SB_VERT);
        } else
            redraw_bar(h, bar);
    }
    return changed;
}

BOOL WINAPI GetScrollBarInfo(HWND h, LONG obj, PSCROLLBARINFO sbi)
{
    if (!sbi)
        return FALSE;
    int bar = obj == OBJID_HSCROLL ? SB_HORZ : obj == OBJID_VSCROLL ? SB_VERT : SB_CTL;
    LOCK();
    WND *w = wnd_get_valid(h);
    RECT r;
    if (!w || !bar_rect(w, bar, &r)) {
        UNLOCK();
        return FALSE;
    }
    SBGEOM g;
    geom(w, bar, &r, &g);
    RECT wr;
    if (bar == SB_CTL)
        wnd_client_screen(w, &wr);
    else
        wnd_screen_rect(w, &wr);
    sbi->rcScrollBar = r;
    OffsetRect(&sbi->rcScrollBar, wr.left, wr.top);
    sbi->dxyLineButton = g.arrow;
    sbi->xyThumbTop = g.thumb_pos;
    sbi->xyThumbBottom = g.thumb_pos + g.thumb_len;
    memset(sbi->rgstate, 0, sizeof sbi->rgstate);
    UNLOCK();
    return TRUE;
}

/* ------------------------------------------------------------------ tracking */
static const UINT part_code[] = { 0, SB_LINEUP, SB_PAGEUP, SB_THUMBTRACK, SB_PAGEDOWN, SB_LINEDOWN };

static void send_scroll(HWND target, HWND ctl, BOOL vert, UINT code, int pos)
{
    SendMessageA(target, vert ? WM_VSCROLL : WM_HSCROLL, MAKEWPARAM(code, pos), (LPARAM)ctl);
}

/* the shared modal loop: 'origin' converts screen points to the bar's coordinate space */
static void track(HWND h, int bar, POINT screen_pt)
{
    HWND target = h, ctl = NULL;
    if (bar == SB_CTL) {
        ctl = h;
        target = GetParent(h);
        if (!target)
            return;
    }
    LOCK();
    WND *w = wnd_get(h);
    RECT r;
    if (!w || !bar_rect(w, bar, &r)) {
        UNLOCK();
        return;
    }
    POINT origin;
    if (bar == SB_CTL)
        origin = wnd_client_origin(w);
    else {
        RECT wr;
        wnd_screen_rect(w, &wr);
        origin.x = wr.left;
        origin.y = wr.top;
    }
    SBGEOM g;
    geom(w, bar, &r, &g);
    SBINFO *s = sb_get(w, bar, FALSE);
    UINT fl = s ? s->flags : 0;
    UNLOCK();
    POINT p = { screen_pt.x - origin.x, screen_pt.y - origin.y };
    int part = hit(&g, p);
    if (part == SBH_NONE)
        return;
    if ((part == SBH_ARROW1 && (fl & ESB_DISABLE_LTUP)) || (part == SBH_ARROW2 && (fl & ESB_DISABLE_RTDN)))
        return;
    if (!g.thumb_len && part != SBH_ARROW1 && part != SBH_ARROW2)
        return;
    BOOL vert = g.vert;
    HDC dc = bar == SB_CTL ? GetDC(h) : GetDCEx(h, NULL, DCX_WINDOW | DCX_USESTYLE);
    SetCapture(h);
    QUEUE *q = queue_current();
    LOCK();
    q->modal++;
    UNLOCK();
    int grab = (vert ? p.y : p.x) - (vert ? g.bar.top : g.bar.left) - g.thumb_pos;
    int pressed = part;
    DWORD next = GetTickCount() + 400;
    if (part != SBH_THUMB) {
        LOCK();
        if ((w = wnd_get(h)))
            draw_bar(dc, w, bar, &g, pressed, NULL);
        UNLOCK();
        send_scroll(target, ctl, vert, part_code[part], 0);
    }
    int trackpos = s ? s->pos : 0;
    BOOL done = FALSE;
    while (!done && IsWindow(h)) {
        MSG m;
        BOOL got = msg_peek(&m, NULL, 0, 0, PM_REMOVE, FALSE, FALSE);
        if (!got) {
            DWORD now = GetTickCount();
            if (part != SBH_THUMB && pressed && (int)(now - next) >= 0) {
                /* auto-repeat; page parts stop once the thumb reaches the cursor */
                LOCK();
                w = wnd_get(h);
                if (w && bar_rect(w, bar, &r))
                    geom(w, bar, &r, &g);
                UNLOCK();
                POINT cp;
                GetCursorPos(&cp);
                cp.x -= origin.x;
                cp.y -= origin.y;
                if (hit(&g, cp) == part)
                    send_scroll(target, ctl, vert, part_code[part], 0);
                next = now + 50;
                continue;
            }
            MsgWaitForMultipleObjects(0, NULL, FALSE, 30, QS_ALLINPUT);
            continue;
        }
        if (m.message == WM_QUIT) {
            PostQuitMessage((int)m.wParam);
            break;
        }
        if (m.message == WM_LBUTTONUP || m.message == WM_NCLBUTTONUP) {
            done = TRUE;
            break;
        }
        if (m.message == WM_MOUSEMOVE || m.message == WM_NCMOUSEMOVE) {
            POINT cp = m.pt;
            cp.x -= origin.x;
            cp.y -= origin.y;
            LOCK();
            w = wnd_get(h);
            if (w && bar_rect(w, bar, &r))
                geom(w, bar, &r, &g);
            s = w ? sb_get(w, bar, FALSE) : NULL;
            UNLOCK();
            if (!w || !s)
                break;
            if (part == SBH_THUMB) {
                int along = (vert ? cp.y - g.bar.top : cp.x - g.bar.left) - grab;
                /* far from the bar: the thumb snaps back like the original */
                int off = vert ? cp.x - g.bar.left : cp.y - g.bar.top;
                int thick = vert ? rect_w(&g.bar) : rect_h(&g.bar);
                int span = s->max - s->min - (s->page ? (int)s->page - 1 : 0);
                int np;
                if (off < -3 * thick || off > 4 * thick)
                    np = s->pos;
                else {
                    int room = g.track_len - g.thumb_len;
                    int t = imax(0, imin(along - g.track_start, room));
                    np = s->min + (room > 0 ? MulDiv(t, span, room) : 0);
                }
                if (np != trackpos) {
                    trackpos = np;
                    LOCK();
                    if ((w = wnd_get(h)) && (s = sb_get(w, bar, FALSE))) {
                        s->trackpos = np;
                        /* draw the thumb at the tracking position */
                        int saved = s->pos;
                        s->pos = np;
                        geom(w, bar, &r, &g);
                        draw_bar(dc, w, bar, &g, 0, NULL);
                        s->pos = saved;
                    }
                    UNLOCK();
                    send_scroll(target, ctl, vert, SB_THUMBTRACK, np);
                }
            } else {
                int now = hit(&g, cp) == part ? part : 0;
                if (now != pressed) {
                    pressed = now;
                    LOCK();
                    if ((w = wnd_get(h)))
                        draw_bar(dc, w, bar, &g, pressed, NULL);
                    UNLOCK();
                }
            }
            continue;
        }
        if (m.message == WM_KEYDOWN && m.wParam == VK_ESCAPE) {
            done = TRUE;
            break;
        }
        if (m.message == WM_CANCELMODE || m.message == WM_CAPTURECHANGED)
            break;
        if (m.message >= WM_MOUSEFIRST && m.message <= WM_MOUSELAST)
            continue;
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    if (part == SBH_THUMB && IsWindow(h))
        send_scroll(target, ctl, vert, SB_THUMBPOSITION, trackpos);
    if (IsWindow(h))
        send_scroll(target, ctl, vert, SB_ENDSCROLL, 0);
    LOCK();
    q->modal--;
    UNLOCK();
    ReleaseCapture();
    if (IsWindow(h)) {
        LOCK();
        if ((w = wnd_get(h)) && bar_rect(w, bar, &r)) {
            geom(w, bar, &r, &g);
            draw_bar(dc, w, bar, &g, 0, NULL);
        }
        UNLOCK();
    }
    ReleaseDC(h, dc);
}

void scroll_nc_track(HWND h, int bar, POINT screen_pt) { track(h, bar, screen_pt); }

/* ------------------------------------------------------------------ the SCROLLBAR control */
LRESULT WINAPI ScrollBarWndProcA(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    BOOL sizebox = (style & (SBS_SIZEBOX | SBS_SIZEGRIP)) != 0;
    switch (msg) {
    case WM_CREATE: {
        LOCK();
        WND *w = wnd_get(h);
        if (w)
            sb_get(w, SB_CTL, TRUE);
        UNLOCK();
        /* alignment styles resize the control to the standard thickness */
        CREATESTRUCTA *cs = (CREATESTRUCTA *)lp;
        if (cs && !sizebox) {
            if (style & SBS_VERT) {
                if (style & SBS_LEFTALIGN)
                    MoveWindow(h, cs->x, cs->y, sys_metrics[SM_CXVSCROLL], cs->cy, FALSE);
                else if (style & SBS_RIGHTALIGN)
                    MoveWindow(h, cs->x + cs->cx - sys_metrics[SM_CXVSCROLL], cs->y, sys_metrics[SM_CXVSCROLL], cs->cy, FALSE);
            } else {
                if (style & SBS_TOPALIGN)
                    MoveWindow(h, cs->x, cs->y, cs->cx, sys_metrics[SM_CYHSCROLL], FALSE);
                else if (style & SBS_BOTTOMALIGN)
                    MoveWindow(h, cs->x, cs->y + cs->cy - sys_metrics[SM_CYHSCROLL], cs->cx, sys_metrics[SM_CYHSCROLL], FALSE);
            }
        }
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (sizebox) {
            RECT r;
            GetClientRect(h, &r);
            DrawFrameControl(dc, &r, DFC_SCROLL, DFCS_SCROLLSIZEGRIP);
        } else {
            HWND parent = GetParent(h);
            HBRUSH br = parent ? (HBRUSH)SendMessageA(parent, WM_CTLCOLORSCROLLBAR, (WPARAM)dc, (LPARAM)h) : NULL;
            LOCK();
            WND *w = wnd_get(h);
            if (w) {
                RECT r;
                bar_rect(w, SB_CTL, &r);
                SBGEOM g;
                geom(w, SB_CTL, &r, &g);
                /* the default colour answer means "use the dither" */
                if (br == GetSysColorBrush(COLOR_SCROLLBAR) || br == GetSysColorBrush(COLOR_BTNFACE))
                    br = NULL;
                draw_bar(dc, w, SB_CTL, &g, 0, br);
                if (GetFocus() == h && g.thumb_len) {
                    RECT t;
                    part_rect(&g, SBH_THUMB, &t);
                    InflateRect(&t, -2, -2);
                    DrawFocusRect(dc, &t);
                }
            }
            UNLOCK();
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        if (sizebox) {
            HWND top = GetAncestor(h, GA_ROOT);
            if (top) {
                POINT pt;
                GetCursorPos(&pt);
                SendMessageA(top, WM_SYSCOMMAND, SC_SIZE + WMSZ_BOTTOMRIGHT, MAKELPARAM(pt.x, pt.y));
            }
            return 0;
        }
        if (style & WS_TABSTOP)
            SetFocus(h);
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        ClientToScreen(h, &pt);
        track(h, SB_CTL, pt);
        return 0;
    }
    case WM_SETCURSOR:
        if (sizebox) {
            SetCursor(LoadCursorA(NULL, IDC_SIZENWSE));
            return TRUE;
        }
        break;
    case WM_KEYDOWN: {
        HWND parent = GetParent(h);
        BOOL vert = (style & SBS_VERT) != 0;
        UINT code = 0xFFFF;
        switch (wp) {
        case VK_UP: case VK_LEFT: code = SB_LINEUP; break;
        case VK_DOWN: case VK_RIGHT: code = SB_LINEDOWN; break;
        case VK_PRIOR: code = SB_PAGEUP; break;
        case VK_NEXT: code = SB_PAGEDOWN; break;
        case VK_HOME: code = SB_TOP; break;
        case VK_END: code = SB_BOTTOM; break;
        }
        if (code != 0xFFFF && parent) {
            send_scroll(parent, h, vert, code, 0);
            send_scroll(parent, h, vert, SB_ENDSCROLL, 0);
        }
        return 0;
    }
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_ENABLE:
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTARROWS;
    case SBM_SETPOS:
        return SetScrollPos(h, SB_CTL, (int)wp, (BOOL)lp);
    case SBM_GETPOS:
        return GetScrollPos(h, SB_CTL);
    case SBM_SETRANGE:
    case SBM_SETRANGEREDRAW: {
        int old = GetScrollPos(h, SB_CTL);
        SetScrollRange(h, SB_CTL, (int)wp, (int)lp, msg == SBM_SETRANGEREDRAW);
        return old;
    }
    case SBM_GETRANGE:
        GetScrollRange(h, SB_CTL, (LPINT)wp, (LPINT)lp);
        return 0;
    case SBM_ENABLE_ARROWS:
        return EnableScrollBar(h, SB_CTL, (UINT)wp);
    case SBM_SETSCROLLINFO:
        return SetScrollInfo(h, SB_CTL, (LPCSCROLLINFO)lp, (BOOL)wp);
    case SBM_GETSCROLLINFO:
        return GetScrollInfo(h, SB_CTL, (LPSCROLLINFO)lp);
    }
    return DefWindowProcA(h, msg, wp, lp);
}
