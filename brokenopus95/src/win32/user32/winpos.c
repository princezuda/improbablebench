/* Window positions: SetWindowPos with exposure handling and bit copying,
 * ShowWindow, minimise/maximise, activation, focus, coordinate mapping and
 * the move/size loop. */
#include "user.h"

void screen_copy(const RGN *dst, int dx, int dy);
void paint_now(HWND h, UINT flags);
BOOL user_pump_one(HWND filter_hwnd, BOOL wait, MSG *out);

/* ------------------------------------------------------------------ coordinates */
BOOL WINAPI GetWindowRect(HWND h, LPRECT r)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    if (w && r)
        wnd_screen_rect(w, r);
    UNLOCK();
    return w != NULL;
}

BOOL WINAPI GetClientRect(HWND h, LPRECT r)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    if (w && r)
        SetRect(r, 0, 0, rect_w(&w->rc), rect_h(&w->rc));
    UNLOCK();
    return w != NULL;
}

static POINT origin_of(HWND h)
{
    POINT o = { 0, 0 };
    if (!h || h == desktop_hwnd)
        return o;
    WND *w = wnd_get(h);
    if (w)
        o = wnd_client_origin(w);
    return o;
}

BOOL WINAPI ClientToScreen(HWND h, LPPOINT p)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    if (w && p) {
        POINT o = wnd_client_origin(w);
        p->x += o.x;
        p->y += o.y;
    }
    UNLOCK();
    return w != NULL;
}

BOOL WINAPI ScreenToClient(HWND h, LPPOINT p)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    if (w && p) {
        POINT o = wnd_client_origin(w);
        p->x -= o.x;
        p->y -= o.y;
    }
    UNLOCK();
    return w != NULL;
}

int WINAPI MapWindowPoints(HWND from, HWND to, LPPOINT pts, UINT n)
{
    LOCK();
    POINT a = origin_of(from), b = origin_of(to);
    UNLOCK();
    int dx = a.x - b.x, dy = a.y - b.y;
    for (UINT i = 0; i < n; i++) {
        pts[i].x += dx;
        pts[i].y += dy;
    }
    return MAKELONG(LOWORD(dx), LOWORD(dy));
}

/* ------------------------------------------------------------------ hit testing */
static BOOL pt_in_window(WND *w, POINT pt)
{
    RECT r;
    wnd_screen_rect(w, &r);
    if (!PtInRect(&r, pt))
        return FALSE;
    if (w->wrgn && !InfRgnPtIn(w->wrgn, pt.x - r.left, pt.y - r.top))
        return FALSE;
    return TRUE;
}

/* deepest visible window under a screen point, below 'parent' */
WND *win_from_point(WND *parent, POINT pt, BOOL skip_disabled, BOOL use_hittest)
{
    for (WND *c = parent->child; c; c = c->next) {
        if (!(c->style & WS_VISIBLE))
            continue;
        if ((c->exstyle & WS_EX_TRANSPARENT) && (c->style & WS_CHILD))
            continue;
        if (!pt_in_window(c, pt))
            continue;
        if ((c->style & WS_DISABLED) && skip_disabled)
            return c;
        if (c->style & WS_MINIMIZE)
            return c;
        RECT cr;
        wnd_client_screen(c, &cr);
        if (PtInRect(&cr, pt) && c->child) {
            WND *d = win_from_point(c, pt, skip_disabled, use_hittest);
            if (d)
                return d;
        }
        return c;
    }
    return NULL;
}

HWND WINAPI WindowFromPoint(POINT pt)
{
    LOCK();
    WND *w = win_from_point(desktop_wnd, pt, FALSE, FALSE);
    HWND h = w ? w->self : desktop_hwnd;
    /* static controls and group boxes answer HTTRANSPARENT: look at the sibling underneath */
    UNLOCK();
    for (int guard = 0; w && guard < 8; guard++) {
        LRESULT ht = 0;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (GetWindowThreadProcessId(h, NULL) != GetCurrentThreadId())
            break;
        ht = SendMessageA(h, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y));
        if (ht != HTTRANSPARENT)
            break;
        LOCK();
        w = wnd_get(h);
        WND *next = NULL;
        if (w)
            for (WND *s = w->next; s; s = s->next)
                if ((s->style & WS_VISIBLE) && pt_in_window(s, pt)) {
                    next = s;
                    break;
                }
        if (!next && w)
            next = w->parent;
        h = next ? next->self : desktop_hwnd;
        w = next;
        UNLOCK();
    }
    return h;
}

HWND WINAPI ChildWindowFromPointEx(HWND parent, POINT pt, UINT flags)
{
    LOCK();
    WND *p = wnd_get_valid(parent);
    if (!p) {
        UNLOCK();
        return NULL;
    }
    RECT cr;
    SetRect(&cr, 0, 0, rect_w(&p->rc), rect_h(&p->rc));
    if (!PtInRect(&cr, pt)) {
        UNLOCK();
        return NULL;
    }
    POINT o = wnd_client_origin(p);
    POINT sp = { pt.x + o.x, pt.y + o.y };
    HWND r = parent;
    for (WND *c = p->child; c; c = c->next) {
        if ((flags & CWP_SKIPINVISIBLE) && !(c->style & WS_VISIBLE))
            continue;
        if ((flags & CWP_SKIPDISABLED) && (c->style & WS_DISABLED))
            continue;
        if ((flags & CWP_SKIPTRANSPARENT) && (c->exstyle & WS_EX_TRANSPARENT))
            continue;
        if (pt_in_window(c, sp)) {
            r = c->self;
            break;
        }
    }
    UNLOCK();
    return r;
}

HWND WINAPI ChildWindowFromPoint(HWND parent, POINT pt) { return ChildWindowFromPointEx(parent, pt, CWP_ALL); }
HWND WINAPI RealChildWindowFromPoint(HWND parent, POINT pt) { return ChildWindowFromPointEx(parent, pt, CWP_SKIPTRANSPARENT); }

/* ------------------------------------------------------------------ z-order helpers */
void win_fix_zorder_topmost(WND *w)
{
    if (!w->parent || w->parent != desktop_wnd)
        return;
    WND *p = w->parent;
    wnd_unlink(w);
    if (w->exstyle & WS_EX_TOPMOST)
        wnd_link(w, p, NULL);
    else {
        WND *after = NULL;
        for (WND *s = p->child; s && (s->exstyle & WS_EX_TOPMOST); s = s->next)
            after = s;
        wnd_link(w, p, after);
    }
}

/* where 'w' goes for a given hwndInsertAfter; returns FALSE if no change */
static void zorder_apply(WND *w, HWND after)
{
    WND *p = w->parent;
    if (!p)
        return;
    BOOL top_level = p == desktop_wnd;
    if (after == HWND_TOPMOST) {
        if (top_level)
            w->exstyle |= WS_EX_TOPMOST;
        after = HWND_TOP;
    } else if (after == HWND_NOTOPMOST) {
        if (top_level)
            w->exstyle &= ~WS_EX_TOPMOST;
        after = HWND_TOP;
    }
    wnd_unlink(w);
    if (after == HWND_BOTTOM) {
        wnd_link(w, p, (WND *)1);
        if (top_level && (w->exstyle & WS_EX_TOPMOST)) {
            /* a topmost window cannot go below normal ones */
            wnd_unlink(w);
            WND *a = NULL;
            for (WND *s = p->child; s && (s->exstyle & WS_EX_TOPMOST); s = s->next)
                a = s;
            wnd_link(w, p, a);
        }
        return;
    }
    if (after == HWND_TOP || !after) {
        if (top_level && !(w->exstyle & WS_EX_TOPMOST)) {
            WND *a = NULL;
            for (WND *s = p->child; s && (s->exstyle & WS_EX_TOPMOST); s = s->next)
                a = s;
            wnd_link(w, p, a);
        } else
            wnd_link(w, p, NULL);
        return;
    }
    WND *a = wnd_get(after);
    if (!a || a->parent != p || a == w) {
        wnd_link(w, p, NULL);
        return;
    }
    if (top_level && !(w->exstyle & WS_EX_TOPMOST) && (a->exstyle & WS_EX_TOPMOST)) {
        WND *b = NULL;
        for (WND *s = p->child; s && (s->exstyle & WS_EX_TOPMOST); s = s->next)
            b = s;
        a = b;
    }
    wnd_link(w, p, a);
}

static void offset_updates(WND *w, int dx, int dy)
{
    if (w->update)
        InfRgnOffset(w->update, dx, dy);
    for (WND *c = w->child; c; c = c->next)
        offset_updates(c, dx, dy);
}

/* ------------------------------------------------------------------ SetWindowPos */
static BOOL forward_setpos(WND *w, HWND after, int x, int y, int cx, int cy, UINT flags)
{
    HWND h = w->self;
    UNLOCK();
    WINDOWPOS *wp = InfSharedAlloc(sizeof *wp);
    if (!wp) {
        LOCK();
        return FALSE;
    }
    wp->hwnd = h;
    wp->hwndInsertAfter = after;
    wp->x = x;
    wp->y = y;
    wp->cx = cx;
    wp->cy = cy;
    wp->flags = flags;
    DWORD_PTR r = 0;
    BOOL ok = (BOOL)SendMessageTimeoutA(h, WM_INF_SETWINDOWPOS, 0, (LPARAM)wp, SMTO_ABORTIFHUNG, 3000, &r);
    if (ok)
        InfSharedFree(wp);
    /* on timeout the receiver still owns wp and frees it */
    LOCK();
    return ok ? (BOOL)r : FALSE;
}

BOOL win_set_pos(WND *w, HWND after, int x, int y, int cx, int cy, UINT flags)
{
    HWND h = w->self;
    if (w == desktop_wnd)
        return FALSE;
    if (w->tid != GetCurrentThreadId())
        return forward_setpos(w, after, x, y, cx, cy, flags);

    RECT old_rw = w->rw, old_rc = w->rc;
    if (cx < 0)
        cx = 0;
    if (cy < 0)
        cy = 0;
    if (flags & SWP_NOSIZE) {
        cx = rect_w(&old_rw);
        cy = rect_h(&old_rw);
    }
    if (flags & SWP_NOMOVE) {
        x = old_rw.left;
        y = old_rw.top;
    }
    if (cx == rect_w(&old_rw) && cy == rect_h(&old_rw))
        flags |= SWP_NOSIZE;
    if (x == old_rw.left && y == old_rw.top)
        flags |= SWP_NOMOVE;
    if ((w->style & WS_VISIBLE) && (flags & SWP_SHOWWINDOW))
        flags &= ~SWP_SHOWWINDOW;
    if (!(w->style & WS_VISIBLE) && (flags & SWP_HIDEWINDOW))
        flags &= ~SWP_HIDEWINDOW;
    if (!(flags & SWP_NOZORDER)) {
        if (after == h)
            flags |= SWP_NOZORDER;
        else if ((after == HWND_TOP || !after) && w->parent && w->parent->child == w)
            flags |= SWP_NOZORDER;
        if (w->style & WS_CHILD) {
            if (after == HWND_TOPMOST || after == HWND_NOTOPMOST)
                after = HWND_TOP;
        }
    }
    WINDOWPOS wp = { h, after, x, y, cx, cy, flags };
    if (!(flags & SWP_NOSENDCHANGING)) {
        UNLOCK();
        SendMessageA(h, WM_WINDOWPOSCHANGING, 0, (LPARAM)&wp);
        LOCK();
        if (!(w = wnd_get(h)))
            return FALSE;
        flags = wp.flags;
        after = wp.hwndInsertAfter;
        x = wp.x;
        y = wp.y;
        cx = wp.cx;
        cy = wp.cy;
        if (flags & SWP_NOSIZE) {
            cx = rect_w(&old_rw);
            cy = rect_h(&old_rw);
        }
        if (flags & SWP_NOMOVE) {
            x = old_rw.left;
            y = old_rw.top;
        }
    }
    RECT new_rw = { x, y, x + cx, y + cy };
    RECT new_rc = old_rc;
    OffsetRect(&new_rc, x - old_rw.left, y - old_rw.top);
    if (!(flags & SWP_NOSIZE) || (flags & SWP_FRAMECHANGED)) {
        NCCALCSIZE_PARAMS ncp;
        WINDOWPOS wp2 = wp;
        ncp.rgrc[0] = new_rw;
        ncp.rgrc[1] = old_rw;
        ncp.rgrc[2] = old_rc;
        ncp.lppos = &wp2;
        UNLOCK();
        SendMessageA(h, WM_NCCALCSIZE, TRUE, (LPARAM)&ncp);
        LOCK();
        if (!(w = wnd_get(h)))
            return FALSE;
        new_rc = ncp.rgrc[0];
        if (new_rc.right < new_rc.left)
            new_rc.right = new_rc.left;
        if (new_rc.bottom < new_rc.top)
            new_rc.bottom = new_rc.top;
    }

    /* what the window covered before */
    BOOL was_visible = wnd_is_visible(w);
    RGN *old_vis = InfRgnNew();
    POINT o;
    if (was_visible)
        win_vis_region(w, DCX_WINDOW | DCX_CLIPSIBLINGS, old_vis, &o);
    RECT old_screen;
    wnd_screen_rect(w, &old_screen);
    RECT old_client_screen;
    wnd_client_screen(w, &old_client_screen);

    /* apply */
    if (!(flags & SWP_NOZORDER))
        zorder_apply(w, after);
    int dx = new_rw.left - old_rw.left, dy = new_rw.top - old_rw.top;
    w->rw = new_rw;
    w->rc = new_rc;
    if (dx || dy)
        offset_updates(w, dx, dy);
    if (flags & SWP_SHOWWINDOW)
        w->style |= WS_VISIBLE;
    if (flags & SWP_HIDEWINDOW)
        w->style &= ~WS_VISIBLE;
    if (!(w->style & (WS_MINIMIZE | WS_MAXIMIZE)) && !(flags & SWP_NOSIZE && flags & SWP_NOMOVE))
        w->normal = w->rw;
    win_bump_vis();

    BOOL now_visible = wnd_is_visible(w);
    RGN *new_vis = InfRgnNew();
    if (now_visible)
        win_vis_region(w, DCX_WINDOW | DCX_CLIPSIBLINGS, new_vis, &o);

    if (!(flags & SWP_NOREDRAW)) {
        /* uncovered: everything else under the old area repaints */
        RGN *exposed = InfRgnNew();
        InfRgnCombine(exposed, old_vis, new_vis, RGN_DIFF);
        if (!rgn_empty(exposed))
            win_invalidate_screen(exposed);
        InfRgnFree(exposed);
        /* the window itself */
        if (now_visible) {
            BOOL resized = !(flags & SWP_NOSIZE) || (flags & SWP_FRAMECHANGED) ||
                           rect_w(&new_rc) != rect_w(&old_rc) || rect_h(&new_rc) != rect_h(&old_rc);
            RGN *valid = InfRgnNew();
            if (was_visible && !(flags & SWP_NOCOPYBITS)) {
                int sdx = 0, sdy = 0;
                RGN *src = InfRgnNew();
                InfRgnCopy(src, old_vis);
                if (resized) {
                    /* keep the client area's pixels (top-left anchored) unless the class redraws on size */
                    BOOL redraw = (w->cls->style & (CS_HREDRAW | CS_VREDRAW)) != 0;
                    if (redraw || (flags & SWP_FRAMECHANGED)) {
                        InfRgnSetEmpty(src);
                    } else {
                        RECT keep = old_client_screen;
                        keep.right = keep.left + imin(rect_w(&old_rc), rect_w(&new_rc));
                        keep.bottom = keep.top + imin(rect_h(&old_rc), rect_h(&new_rc));
                        InfRgnIntersectRect(src, &keep);
                    }
                    RECT ncs;
                    wnd_client_screen(w, &ncs);
                    sdx = ncs.left - old_client_screen.left;
                    sdy = ncs.top - old_client_screen.top;
                } else {
                    sdx = dx;
                    sdy = dy;
                    RECT ns;
                    wnd_screen_rect(w, &ns);
                    sdx = ns.left - old_screen.left;
                    sdy = ns.top - old_screen.top;
                }
                InfRgnOffset(src, sdx, sdy);
                InfRgnCombine(valid, src, new_vis, RGN_AND);
                if ((sdx || sdy) && !rgn_empty(valid))
                    screen_copy(valid, sdx, sdy);
                else if (!sdx && !sdy) {
                    /* in place: only the part that was already visible is valid */
                    InfRgnCombine(valid, valid, old_vis, RGN_AND);
                }
                InfRgnFree(src);
            }
            RGN *need = InfRgnNew();
            InfRgnCombine(need, new_vis, valid, RGN_DIFF);
            if (resized)
                w->flags |= WF_NCPAINT;
            if (!rgn_empty(need))
                win_invalidate(w, need, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
            if (resized && !rgn_empty(valid)) {
                /* the frame moved relative to the pixels: redraw it */
                RECT wr;
                wnd_screen_rect(w, &wr);
                RGN *fr = InfRgnNewRect(wr.left, wr.top, wr.right, wr.bottom);
                RECT cr;
                wnd_client_screen(w, &cr);
                InfRgnSubtractRect(fr, &cr);
                win_invalidate(w, fr, RDW_INVALIDATE | RDW_FRAME | RDW_NOCHILDREN);
                InfRgnFree(fr);
            }
            InfRgnFree(need);
            InfRgnFree(valid);
        }
    }
    InfRgnFree(old_vis);
    InfRgnFree(new_vis);

    /* focus and capture leave a hidden window */
    if ((flags & SWP_HIDEWINDOW)) {
        QUEUE *q = w->q;
        if (q) {
            WND *f = wnd_get(q->focus);
            if (f && (f == w || wnd_is_child(w, f)))
                q->focus = NULL;
            if (q->capture == h)
                q->capture = NULL;
        }
    }
    UNLOCK();

    wp.flags = flags;
    wp.x = new_rw.left;
    wp.y = new_rw.top;
    wp.cx = rect_w(&new_rw);
    wp.cy = rect_h(&new_rw);
    wp.hwndInsertAfter = after;
    if (!(flags & SWP_NOSENDCHANGING) || 1)
        SendMessageA(h, WM_WINDOWPOSCHANGED, 0, (LPARAM)&wp);

    if ((flags & SWP_HIDEWINDOW) && !(GetWindowLongA(h, GWL_STYLE) & WS_CHILD)) {
        LOCK();
        QUEUE *q = queue_current();
        BOOL was_active = q && q->active == h;
        UNLOCK();
        if (was_active)
            win_activate_other(h);
    } else if (!(flags & SWP_NOACTIVATE) && !(GetWindowLongA(h, GWL_STYLE) & WS_CHILD) && IsWindowVisible(h)) {
        LOCK();
        if ((w = wnd_get(h)))
            win_activate(w, FALSE);
        UNLOCK();
    } else if (!(flags & (SWP_NOACTIVATE | SWP_HIDEWINDOW)) && (GetWindowLongA(h, GWL_STYLE) & WS_CHILD) &&
               IsWindowVisible(h))
        SendMessageA(h, WM_CHILDACTIVATE, 0, 0);
    LOCK();
    return wnd_get(h) != NULL;
}

BOOL WINAPI SetWindowPos(HWND h, HWND after, int x, int y, int cx, int cy, UINT flags)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    BOOL r = w ? win_set_pos(w, after, x, y, cx, cy, flags) : FALSE;
    UNLOCK();
    return r;
}

BOOL WINAPI MoveWindow(HWND h, int x, int y, int cx, int cy, BOOL repaint)
{
    return SetWindowPos(h, 0, x, y, cx, cy, SWP_NOZORDER | SWP_NOACTIVATE | (repaint ? 0 : SWP_NOREDRAW));
}

BOOL WINAPI BringWindowToTop(HWND h)
{
    return SetWindowPos(h, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
}

/* DeferWindowPos: collected, applied in order */
typedef struct {
    int n, cap;
    WINDOWPOS *p;
} DWP;

HDWP WINAPI BeginDeferWindowPos(int n)
{
    DWP *d = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *d);
    if (!d)
        return NULL;
    d->cap = n > 4 ? n : 4;
    d->p = HeapAlloc(GetProcessHeap(), 0, d->cap * sizeof(WINDOWPOS));
    return (HDWP)d;
}

HDWP WINAPI DeferWindowPos(HDWP hd, HWND h, HWND after, int x, int y, int cx, int cy, UINT flags)
{
    DWP *d = (DWP *)hd;
    if (!d)
        return NULL;
    for (int i = 0; i < d->n; i++)
        if (d->p[i].hwnd == h) {
            WINDOWPOS *e = &d->p[i];
            if (!(flags & SWP_NOZORDER)) {
                e->hwndInsertAfter = after;
                e->flags &= ~SWP_NOZORDER;
            }
            if (!(flags & SWP_NOMOVE)) {
                e->x = x;
                e->y = y;
                e->flags &= ~SWP_NOMOVE;
            }
            if (!(flags & SWP_NOSIZE)) {
                e->cx = cx;
                e->cy = cy;
                e->flags &= ~SWP_NOSIZE;
            }
            e->flags |= flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW | SWP_FRAMECHANGED);
            return hd;
        }
    if (d->n == d->cap) {
        d->cap *= 2;
        WINDOWPOS *np = HeapReAlloc(GetProcessHeap(), 0, d->p, d->cap * sizeof(WINDOWPOS));
        if (!np)
            return NULL;
        d->p = np;
    }
    WINDOWPOS e = { h, after, x, y, cx, cy, flags };
    d->p[d->n++] = e;
    return hd;
}

BOOL WINAPI EndDeferWindowPos(HDWP hd)
{
    DWP *d = (DWP *)hd;
    if (!d)
        return FALSE;
    for (int i = 0; i < d->n; i++)
        SetWindowPos(d->p[i].hwnd, d->p[i].hwndInsertAfter, d->p[i].x, d->p[i].y, d->p[i].cx, d->p[i].cy,
                     d->p[i].flags);
    HeapFree(GetProcessHeap(), 0, d->p);
    HeapFree(GetProcessHeap(), 0, d);
    return TRUE;
}

/* ------------------------------------------------------------------ ShowWindow */
static void minimized_rect(WND *w, RECT *r)
{
    /* with a taskbar, minimised windows live off screen like the original */
    SetRect(r, -32000, -32000, -32000 + sys_metrics[SM_CXMINIMIZED], -32000 + sys_metrics[SM_CYMINIMIZED]);
    if (w->style & WS_CHILD) {
        /* MDI children and other child windows get an icon slot at the bottom of the parent */
        RECT pc = w->parent->rc;
        int ph = rect_h(&pc);
        int slot = 0;
        for (WND *s = w->parent->child; s; s = s->next)
            if (s != w && (s->style & WS_MINIMIZE))
                slot++;
        int wmin = sys_metrics[SM_CXMINIMIZED], hmin = sys_metrics[SM_CYMINIMIZED];
        int per_row = imax(1, rect_w(&pc) / wmin);
        SetRect(r, (slot % per_row) * wmin, ph - hmin * (1 + slot / per_row), 0, 0);
        r->right = r->left + wmin;
        r->bottom = r->top + hmin;
    }
}

static int apply_first_show(WND *w, int cmd)
{
    struct inf_peb *peb = inf_peb();
    if (cmd == SW_SHOWDEFAULT) {
        cmd = (peb->startup_flags & STARTF_USESHOWWINDOW) ? (int)peb->show_cmd : SW_SHOWNORMAL;
        peb->user_data[12] /* PD_USER32 */ = 1;
        return cmd;
    }
    if (!peb->user_data[12] /* PD_USER32 */ && !(w->style & WS_CHILD) && !w->owner && !(w->style & WS_POPUP)) {
        peb->user_data[12] /* PD_USER32 */ = 1;
        if ((peb->startup_flags & STARTF_USESHOWWINDOW) && (cmd == SW_SHOWNORMAL || cmd == SW_SHOW))
            cmd = peb->show_cmd;
    }
    return cmd;
}

BOOL win_show(WND *w, int cmd)
{
    HWND h = w->self;
    if (w->tid != GetCurrentThreadId()) {
        QUEUE *q = w->q;
        if (q)
            queue_post(q, h, WM_INF_SHOWWINDOW, cmd, 0);
        return (w->style & WS_VISIBLE) != 0;
    }
    cmd = apply_first_show(w, cmd);
    BOOL was_visible = (w->style & WS_VISIBLE) != 0;
    BOOL child = (w->style & WS_CHILD) != 0;
    UINT swp = 0;
    RECT nr = w->rw;
    BOOL minmax = FALSE;
    UINT sizetype = SIZE_RESTORED;
    switch (cmd) {
    case SW_HIDE:
        if (!was_visible)
            return FALSE;
        swp = SWP_HIDEWINDOW | SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE;
        break;
    case SW_SHOWMINNOACTIVE:
    case SW_MINIMIZE:
    case SW_FORCEMINIMIZE:
    case SW_SHOWMINIMIZED:
        swp = SWP_SHOWWINDOW | SWP_FRAMECHANGED;
        if (cmd != SW_SHOWMINIMIZED)
            swp |= SWP_NOACTIVATE | SWP_NOZORDER;
        if (!(w->style & WS_MINIMIZE)) {
            if (!(w->style & WS_MAXIMIZE))
                w->normal = w->rw;
            else
                w->flags |= WF_FULLSCREEN;      /* remember it was maximised */
            UNLOCK();
            BOOL veto = hook_present(WH_CBT) && hook_call(WH_CBT, HCBT_MINMAX, (WPARAM)h, cmd);
            LOCK();
            if (veto || !(w = wnd_get(h)))
                return was_visible;
            w->style |= WS_MINIMIZE;
            w->style &= ~WS_MAXIMIZE;
            minimized_rect(w, &nr);
            minmax = TRUE;
            sizetype = SIZE_MINIMIZED;
        } else
            swp |= SWP_NOSIZE | SWP_NOMOVE;
        break;
    case SW_SHOWMAXIMIZED: {
        swp = SWP_SHOWWINDOW | SWP_FRAMECHANGED;
        MINMAXINFO mmi;
        win_minmax_info(w, &mmi);
        UNLOCK();
        SendMessageA(h, WM_GETMINMAXINFO, 0, (LPARAM)&mmi);
        BOOL veto = hook_present(WH_CBT) && hook_call(WH_CBT, HCBT_MINMAX, (WPARAM)h, cmd);
        LOCK();
        if (veto || !(w = wnd_get(h)))
            return was_visible;
        if (!(w->style & (WS_MINIMIZE | WS_MAXIMIZE)))
            w->normal = w->rw;
        w->style |= WS_MAXIMIZE;
        w->style &= ~WS_MINIMIZE;
        w->flags &= ~WF_FULLSCREEN;
        SetRect(&nr, mmi.ptMaxPosition.x, mmi.ptMaxPosition.y, mmi.ptMaxPosition.x + mmi.ptMaxSize.x,
                mmi.ptMaxPosition.y + mmi.ptMaxSize.y);
        minmax = TRUE;
        sizetype = SIZE_MAXIMIZED;
        break;
    }
    case SW_SHOWNA:
        swp = SWP_SHOWWINDOW | SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE;
        if (child)
            swp |= SWP_NOZORDER;
        break;
    case SW_SHOW:
        if (was_visible && !(w->style & WS_MINIMIZE)) {
            swp = SWP_NOSIZE | SWP_NOMOVE | (child ? SWP_NOZORDER | SWP_NOACTIVATE : 0);
            break;
        }
        swp = SWP_SHOWWINDOW | SWP_NOSIZE | SWP_NOMOVE;
        if (child)
            swp |= SWP_NOZORDER | SWP_NOACTIVATE;
        if (!(w->style & WS_MINIMIZE))
            break;
        /* fall through: showing a minimised window restores it */
    case SW_RESTORE:
    case SW_SHOWNORMAL:
    case SW_SHOWNOACTIVATE:
        swp = SWP_SHOWWINDOW | SWP_FRAMECHANGED;
        if (cmd == SW_SHOWNOACTIVATE)
            swp |= SWP_NOACTIVATE | SWP_NOZORDER;
        if (child && cmd != SW_RESTORE && cmd != SW_SHOWNORMAL)
            swp |= SWP_NOACTIVATE | SWP_NOZORDER;
        if (w->style & (WS_MINIMIZE | WS_MAXIMIZE)) {
            UNLOCK();
            BOOL veto = hook_present(WH_CBT) && hook_call(WH_CBT, HCBT_MINMAX, (WPARAM)h, cmd);
            LOCK();
            if (veto || !(w = wnd_get(h)))
                return was_visible;
            if ((w->style & WS_MINIMIZE) && (w->flags & WF_FULLSCREEN) && cmd != SW_SHOWNORMAL) {
                /* a window minimised from maximised comes back maximised */
                w->style &= ~WS_MINIMIZE;
                w->flags &= ~WF_FULLSCREEN;
                return win_show(w, SW_SHOWMAXIMIZED) || was_visible;
            }
            w->style &= ~(WS_MINIMIZE | WS_MAXIMIZE);
            w->flags &= ~WF_FULLSCREEN;
            nr = w->normal;
            if (IsRectEmpty(&nr))
                SetRect(&nr, 40, 40, 440, 340);
            minmax = TRUE;
            sizetype = SIZE_RESTORED;
        } else
            swp |= SWP_NOSIZE | SWP_NOMOVE;
        break;
    default:
        swp = SWP_SHOWWINDOW | SWP_NOSIZE | SWP_NOMOVE;
        break;
    }
    BOOL showing = (swp & SWP_SHOWWINDOW) != 0;
    if ((cmd == SW_HIDE) || (!was_visible && showing)) {
        UNLOCK();
        SendMessageA(h, WM_SHOWWINDOW, cmd != SW_HIDE, 0);
        LOCK();
        if (!(w = wnd_get(h)))
            return was_visible;
    }
    if (child && !minmax)
        swp |= SWP_NOZORDER;
    win_set_pos(w, HWND_TOP, nr.left, nr.top, rect_w(&nr), rect_h(&nr), swp);
    if (!(w = wnd_get(h)))
        return was_visible;
    w->flags |= WF_MAPPED;
    if (minmax || !(w->flags & WF_SENTSIZE)) {
        w->flags |= WF_SENTSIZE;
        RECT rc = w->rc;
        UNLOCK();
        SendMessageA(h, WM_SIZE, sizetype, MAKELPARAM(rect_w(&rc), rect_h(&rc)));
        SendMessageA(h, WM_MOVE, 0, MAKELPARAM(rc.left, rc.top));
        LOCK();
        if (!(w = wnd_get(h)))
            return was_visible;
    }
    if (cmd == SW_MINIMIZE || cmd == SW_FORCEMINIMIZE || cmd == SW_SHOWMINNOACTIVE) {
        QUEUE *q = queue_current();
        if (q && q->active == h && !child) {
            UNLOCK();
            win_activate_other(h);
            LOCK();
        }
        if (q && q->focus && (q->focus == h || IsChild(h, q->focus)))
            q->focus = NULL;
    }
    if (shell_hwnd && !child && minmax && h != shell_hwnd)
        queue_post(wnd_get(shell_hwnd) ? wnd_get(shell_hwnd)->q : NULL, shell_hwnd, WM_INF_SHELLHOOK, HSHELL_REDRAW,
                   (LPARAM)h);
    return was_visible;
}

BOOL WINAPI ShowWindow(HWND h, int cmd)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    BOOL r = w ? win_show(w, cmd) : FALSE;
    UNLOCK();
    return r;
}

BOOL WINAPI ShowWindowAsync(HWND h, int cmd)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    if (w && w->tid != GetCurrentThreadId()) {
        queue_post(w->q, h, WM_INF_SHOWWINDOW, cmd, 0);
        UNLOCK();
        return TRUE;
    }
    UNLOCK();
    return ShowWindow(h, cmd);
}

BOOL WINAPI ShowOwnedPopups(HWND owner, BOOL show)
{
    HWND list[128];
    int n = 0;
    LOCK();
    WND *o = wnd_get(owner);
    for (WND *w = desktop_wnd->child; w && n < 128; w = w->next)
        if (o && w->owner == o) {
            if (show ? (w->flags & WF_HIDDEN_BY_OWNER) : (w->style & WS_VISIBLE))
                list[n++] = w->self;
        }
    UNLOCK();
    for (int i = 0; i < n; i++) {
        LOCK();
        WND *w = wnd_get(list[i]);
        if (w) {
            if (show)
                w->flags &= ~WF_HIDDEN_BY_OWNER;
            else
                w->flags |= WF_HIDDEN_BY_OWNER;
        }
        UNLOCK();
        ShowWindow(list[i], show ? SW_SHOWNOACTIVATE : SW_HIDE);
    }
    return TRUE;
}

BOOL WINAPI CloseWindow(HWND h) { ShowWindow(h, SW_MINIMIZE); return TRUE; }
BOOL WINAPI OpenIcon(HWND h) { ShowWindow(h, SW_SHOWNORMAL); return TRUE; }
UINT WINAPI ArrangeIconicWindows(HWND h) { return 0; }

BOOL WINAPI GetWindowPlacement(HWND h, WINDOWPLACEMENT *wp)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    if (!w || !wp) {
        UNLOCK();
        return FALSE;
    }
    wp->length = sizeof *wp;
    wp->flags = (w->flags & WF_FULLSCREEN) ? WPF_RESTORETOMAXIMIZED : 0;
    wp->showCmd = !(w->style & WS_VISIBLE) ? SW_HIDE : (w->style & WS_MINIMIZE) ? SW_SHOWMINIMIZED
                                                        : (w->style & WS_MAXIMIZE) ? SW_SHOWMAXIMIZED
                                                                                   : SW_SHOWNORMAL;
    wp->ptMinPosition = w->minpos;
    wp->ptMaxPosition = w->maxpos;
    wp->rcNormalPosition = (w->style & (WS_MINIMIZE | WS_MAXIMIZE)) ? w->normal : w->rw;
    UNLOCK();
    return TRUE;
}

BOOL WINAPI SetWindowPlacement(HWND h, const WINDOWPLACEMENT *wp)
{
    if (!wp)
        return FALSE;
    LOCK();
    WND *w = wnd_get_valid(h);
    if (!w) {
        UNLOCK();
        return FALSE;
    }
    w->normal = wp->rcNormalPosition;
    w->minpos = wp->ptMinPosition;
    w->maxpos = wp->ptMaxPosition;
    BOOL plain = !(w->style & (WS_MINIMIZE | WS_MAXIMIZE));
    UNLOCK();
    if (plain)
        SetWindowPos(h, 0, wp->rcNormalPosition.left, wp->rcNormalPosition.top,
                     wp->rcNormalPosition.right - wp->rcNormalPosition.left,
                     wp->rcNormalPosition.bottom - wp->rcNormalPosition.top, SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(h, wp->showCmd);
    return TRUE;
}

/* ------------------------------------------------------------------ window regions */
int WINAPI SetWindowRgn(HWND h, HRGN hr, BOOL redraw)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    if (!w) {
        UNLOCK();
        return 0;
    }
    RGN *old_area = NULL;
    if (wnd_is_visible(w)) {
        old_area = InfRgnNew();
        POINT o;
        win_vis_region(w, DCX_WINDOW | DCX_CLIPSIBLINGS, old_area, &o);
    }
    if (w->wrgn)
        InfRgnFree(w->wrgn);
    w->wrgn = NULL;
    if (hr) {
        RGN *src = InfRgnFromHandle(hr);
        if (src) {
            w->wrgn = InfRgnNew();
            InfRgnCopy(w->wrgn, src);
        }
    }
    win_bump_vis();
    if (old_area) {
        if (redraw) {
            /* what the old shape uncovered, and the window in its new shape */
            win_invalidate_screen(old_area);
            win_invalidate(w, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
        }
        InfRgnFree(old_area);
    }
    UNLOCK();
    if (hr)
        DeleteObject(hr);   /* the system owns it now */
    return 1;
}

int WINAPI GetWindowRgn(HWND h, HRGN hr)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    int r = ERROR;
    if (w && w->wrgn) {
        RGN *d = InfRgnFromHandle(hr);
        if (d) {
            InfRgnCopy(d, w->wrgn);
            r = InfRgnType(d);
        }
    }
    UNLOCK();
    return r;
}

/* ------------------------------------------------------------------ adjust */
BOOL WINAPI AdjustWindowRectEx(LPRECT r, DWORD style, BOOL menu, DWORD ex)
{
    if (!r)
        return FALSE;
    WND tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.style = style;
    tmp.exstyle = ex;
    if (!(style & (WS_POPUP | WS_CHILD)))
        tmp.style |= WS_CAPTION;
    if ((style & WS_THICKFRAME) || (ex & WS_EX_DLGMODALFRAME) || (tmp.style & WS_CAPTION) == WS_CAPTION)
        tmp.exstyle |= WS_EX_WINDOWEDGE;
    int bx, by;
    nc_border_size(&tmp, &bx, &by);
    InflateRect(r, bx, by);
    if ((tmp.style & WS_CAPTION) == WS_CAPTION)
        r->top -= (ex & WS_EX_TOOLWINDOW) ? sys_metrics[SM_CYSMCAPTION] : sys_metrics[SM_CYCAPTION];
    if (menu)
        r->top -= sys_metrics[SM_CYMENU];
    return TRUE;
}

BOOL WINAPI AdjustWindowRect(LPRECT r, DWORD style, BOOL menu) { return AdjustWindowRectEx(r, style, menu, 0); }

/* ------------------------------------------------------------------ activation */
static void notify(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    LOCK();
    WND *w = wnd_get(h);
    BOOL same = w && w->tid == GetCurrentThreadId();
    UNLOCK();
    if (!w)
        return;
    if (same)
        SendMessageA(h, msg, wp, lp);
    else
        SendNotifyMessageA(h, msg, wp, lp);
}

static void activate_app(QUEUE *from, QUEUE *to)
{
    HWND list[256];
    int n = 0;
    LOCK();
    for (WND *w = desktop_wnd->child; w && n < 256; w = w->next)
        if (from && w->q == from)
            list[n++] = w->self;
    DWORD to_tid = to ? to->tid : 0;
    UNLOCK();
    for (int i = 0; i < n; i++)
        notify(list[i], WM_ACTIVATEAPP, FALSE, to_tid);
    n = 0;
    LOCK();
    for (WND *w = desktop_wnd->child; w && n < 256; w = w->next)
        if (to && w->q == to)
            list[n++] = w->self;
    DWORD from_tid = from ? from->tid : 0;
    UNLOCK();
    for (int i = 0; i < n; i++)
        notify(list[i], WM_ACTIVATEAPP, TRUE, from_tid);
}

/* lock held on entry and exit; w top-level, owned by this thread */
void win_activate(WND *w, BOOL mouse)
{
    if (!w)
        return;
    w = wnd_top_level(w);
    if (!w || w == desktop_wnd || w->tid != GetCurrentThreadId())
        return;
    QUEUE *q = queue_current();
    HWND h = w->self;
    HWND old = q->active;
    BOOL was_fg = fg_queue == q;
    if (old == h && was_fg) {
        /* already active: just make sure it is on top */
        return;
    }
    UNLOCK();
    if (hook_present(WH_CBT)) {
        CBTACTIVATESTRUCT cas = { mouse, old };
        if (hook_call(WH_CBT, HCBT_ACTIVATE, (WPARAM)h, (LPARAM)&cas)) {
            LOCK();
            return;
        }
    }
    /* the previous active window of this thread goes inactive */
    if (old && old != h && IsWindow(old)) {
        SendMessageA(old, WM_NCACTIVATE, FALSE, 0);
        SendMessageA(old, WM_ACTIVATE, MAKEWPARAM(WA_INACTIVE, IsIconic(old)), (LPARAM)h);
    }
    LOCK();
    if (!(w = wnd_get(h)))
        return;
    q->active = h;
    if (fg_queue != q) {
        /* the foreground thread is read and replaced in one step, so two
         * threads activating at once cannot both miss the other; the old
         * foreground window is told on its own thread, and only if it has
         * not become the foreground window again by the time it gets there */
        QUEUE *prev = fg_queue;
        HWND prev_active = prev && !prev->dead ? prev->active : NULL;
        fg_queue = q;
        WND *pa = prev_active ? wnd_get(prev_active) : NULL;
        if (pa && pa->q && !pa->q->dead)
            queue_post(pa->q, prev_active, WM_INF_DEACTIVATE, (WPARAM)h, 0);
        UNLOCK();
        activate_app(prev, q);
        LOCK();
    }
    /* remember it as the owner's last active popup */
    if (w->owner)
        w->owner->last_active = h;
    /* bring it (and anything it owns) to the top */
    if ((w = wnd_get(h)) && w->parent && w->parent->child != w)
        win_set_pos(w, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    for (int i = 0; i < MAX_WINDOWS; i++) {
        WND *o = wnd_table[i];
        if (o && (w = wnd_get(h)) && o->owner == w && (o->style & WS_VISIBLE) && o->tid == GetCurrentThreadId() &&
            o->parent == desktop_wnd)
            win_set_pos(o, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    UNLOCK();
    SendMessageA(h, WM_NCACTIVATE, TRUE, 0);
    SendMessageA(h, WM_ACTIVATE, MAKEWPARAM(mouse ? WA_CLICKACTIVE : WA_ACTIVE, IsIconic(h)), (LPARAM)old);
    /* on a palette device the window now in front realises its palette in the foreground */
    if (InfScreenDepth() == 8)
        SendMessageA(h, WM_QUERYNEWPALETTE, 0, 0);
    if (shell_hwnd && h != shell_hwnd) {
        LOCK();
        WND *s = wnd_get(shell_hwnd);
        if (s && s->q)
            queue_post(s->q, shell_hwnd, WM_INF_SHELLHOOK, HSHELL_WINDOWACTIVATED, (LPARAM)h);
        UNLOCK();
    }
    LOCK();
}

HWND WINAPI GetActiveWindow(void)
{
    QUEUE *q = queue_current();
    LOCK();
    HWND h = q && wnd_get(q->active) ? q->active : NULL;
    UNLOCK();
    return h;
}

HWND WINAPI SetActiveWindow(HWND h)
{
    QUEUE *q = queue_current();
    LOCK();
    HWND old = q ? q->active : NULL;
    WND *w = h ? wnd_get(h) : NULL;
    if (h && !w) {
        UNLOCK();
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return NULL;
    }
    if (w && w->tid != GetCurrentThreadId()) {
        UNLOCK();
        return NULL;
    }
    if (!w) {
        if (old && q) {
            q->active = NULL;
            UNLOCK();
            SendMessageA(old, WM_NCACTIVATE, FALSE, 0);
            SendMessageA(old, WM_ACTIVATE, WA_INACTIVE, 0);
            return old;
        }
        UNLOCK();
        return old;
    }
    win_activate(w, FALSE);
    UNLOCK();
    return old;
}

HWND WINAPI GetForegroundWindow(void)
{
    LOCK();
    HWND h = fg_queue && wnd_get(fg_queue->active) ? fg_queue->active : NULL;
    UNLOCK();
    return h;
}

BOOL WINAPI SetForegroundWindow(HWND h)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    if (!w) {
        UNLOCK();
        return FALSE;
    }
    w = wnd_top_level(w);
    if (w->tid == GetCurrentThreadId()) {
        win_activate(w, FALSE);
        UNLOCK();
        return TRUE;
    }
    /* another thread activates it in its own context */
    QUEUE *q = w->q;
    if (q && !q->dead)
        queue_post(q, w->self, WM_INF_ACTIVATE, (WPARAM)w->self, 0);
    UNLOCK();
    return TRUE;
}

BOOL WINAPI AllowSetForegroundWindow(DWORD pid) { return TRUE; }
BOOL WINAPI LockSetForegroundWindow(UINT code) { return TRUE; }
void WINAPI SwitchToThisWindow(HWND h, BOOL alt_tab)
{
    if (IsIconic(h))
        ShowWindowAsync(h, SW_RESTORE);
    SetForegroundWindow(h);
}

/* the active window went away: the owner, else the next suitable window */
void win_activate_other(HWND h)
{
    HWND next = NULL;
    LOCK();
    WND *w = wnd_get(h);
    WND *owner = w ? w->owner : NULL;
    if (owner && (owner->style & WS_VISIBLE) && !(owner->style & WS_DISABLED) && !(owner->style & WS_MINIMIZE))
        next = owner->self;
    if (!next)
        for (WND *c = desktop_wnd->child; c; c = c->next) {
            if (c == w || !(c->style & WS_VISIBLE) || (c->style & (WS_DISABLED | WS_MINIMIZE)))
                continue;
            if (c->exstyle & WS_EX_TOOLWINDOW)
                continue;
            if (c->self == shell_hwnd || c->self == taskbar_hwnd)
                continue;
            next = c->self;
            break;
        }
    QUEUE *q = queue_current();
    if (q && q->active == h)
        q->active = NULL;
    UNLOCK();
    if (next)
        SetForegroundWindow(next);
    else {
        LOCK();
        if (fg_queue == q && q)
            fg_queue = NULL;
        UNLOCK();
    }
}

/* ------------------------------------------------------------------ focus */
void focus_window_destroyed(WND *w)
{
    for (QUEUE *q = queues; q; q = q->next) {
        if (q->focus == w->self)
            q->focus = NULL;
        if (q->active == w->self)
            q->active = NULL;
        if (q->capture == w->self)
            q->capture = NULL;
        if (q->caret.hwnd == w->self)
            q->caret.hwnd = NULL;
        if (q->mouse_hwnd == w->self)
            q->mouse_hwnd = NULL;
    }
}

HWND WINAPI GetFocus(void)
{
    QUEUE *q = queue_current();
    LOCK();
    HWND h = q && wnd_get(q->focus) ? q->focus : NULL;
    UNLOCK();
    return h;
}

HWND WINAPI SetFocus(HWND h)
{
    QUEUE *q = queue_current();
    if (!q)
        return NULL;
    LOCK();
    HWND old = wnd_get(q->focus) ? q->focus : NULL;
    if (h) {
        WND *w = wnd_get(h);
        if (!w) {
            UNLOCK();
            SetLastError(ERROR_INVALID_WINDOW_HANDLE);
            return NULL;
        }
        if (w->tid != GetCurrentThreadId()) {
            UNLOCK();
            return NULL;
        }
        if (h == old) {
            UNLOCK();
            return old;
        }
        /* a disabled or minimised ancestor cannot take focus */
        for (WND *p = w; p && p != desktop_wnd; p = p->parent)
            if (p->style & (WS_DISABLED | WS_MINIMIZE)) {
                UNLOCK();
                return NULL;
            }
        UNLOCK();
        if (hook_present(WH_CBT) && hook_call(WH_CBT, HCBT_SETFOCUS, (WPARAM)h, (LPARAM)old))
            return NULL;
        LOCK();
        w = wnd_get(h);
        WND *top = w ? wnd_top_level(w) : NULL;
        if (top && (q->active != top->self || fg_queue != q))
            win_activate(top, FALSE);
        if (!wnd_get(h)) {
            UNLOCK();
            return NULL;
        }
    }
    q->focus = h;
    UNLOCK();
    if (old && IsWindow(old))
        SendMessageA(old, WM_KILLFOCUS, (WPARAM)h, 0);
    LOCK();
    BOOL still = q->focus == h;
    UNLOCK();
    if (h && still && IsWindow(h))
        SendMessageA(h, WM_SETFOCUS, (WPARAM)old, 0);
    return old;
}

/* ------------------------------------------------------------------ move/size loop */
static int sizing_edge(WPARAM cmd)
{
    int ht = cmd & 0x0F;
    switch (ht) {
    case WMSZ_LEFT: return HTLEFT;
    case WMSZ_RIGHT: return HTRIGHT;
    case WMSZ_TOP: return HTTOP;
    case WMSZ_TOPLEFT: return HTTOPLEFT;
    case WMSZ_TOPRIGHT: return HTTOPRIGHT;
    case WMSZ_BOTTOM: return HTBOTTOM;
    case WMSZ_BOTTOMLEFT: return HTBOTTOMLEFT;
    case WMSZ_BOTTOMRIGHT: return HTBOTTOMRIGHT;
    }
    return 0;
}

static int wmsz_of(int ht)
{
    switch (ht) {
    case HTLEFT: return WMSZ_LEFT;
    case HTRIGHT: return WMSZ_RIGHT;
    case HTTOP: return WMSZ_TOP;
    case HTTOPLEFT: return WMSZ_TOPLEFT;
    case HTTOPRIGHT: return WMSZ_TOPRIGHT;
    case HTBOTTOM: return WMSZ_BOTTOM;
    case HTBOTTOMLEFT: return WMSZ_BOTTOMLEFT;
    case HTBOTTOMRIGHT: return WMSZ_BOTTOMRIGHT;
    }
    return 0;
}

void win_move_size_loop(WND *wl, WPARAM cmd, POINT pt)
{
    HWND h = wl->self;
    UNLOCK();
    BOOL moving = (cmd & 0xFFF0) == SC_MOVE;
    int edge = moving ? HTCAPTION : sizing_edge(cmd);
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    if (style & WS_MAXIMIZE || (!moving && !(style & WS_THICKFRAME))) {
        LOCK();
        return;
    }
    BOOL keyboard = (cmd & 0x0F) == 0 && (pt.x == 0 && pt.y == 0);
    RECT orig, cur;
    GetWindowRect(h, &orig);
    cur = orig;
    HWND parent = GetParent(h);
    BOOL child = (style & WS_CHILD) != 0;
    RECT limit;
    if (child && parent) {
        GetClientRect(parent, &limit);
        MapWindowPoints(parent, NULL, (POINT *)&limit, 2);
    } else
        SystemParametersInfoA(SPI_GETWORKAREA, 0, &limit, 0);
    MINMAXINFO mmi;
    LOCK();
    WND *w = wnd_get(h);
    if (w)
        win_minmax_info(w, &mmi);
    UNLOCK();
    SendMessageA(h, WM_GETMINMAXINFO, 0, (LPARAM)&mmi);
    if (keyboard) {
        /* start from the caption centre (move) or wait for an arrow key (size) */
        pt.x = (orig.left + orig.right) / 2;
        pt.y = moving ? orig.top + sys_metrics[SM_CYCAPTION] / 2 : (orig.top + orig.bottom) / 2;
        SetCursorPos(pt.x, pt.y);
    }
    POINT start = pt;
    if (hook_present(WH_CBT) && hook_call(WH_CBT, HCBT_MOVESIZE, (WPARAM)h, (LPARAM)&orig)) {
        LOCK();
        return;
    }
    SendMessageA(h, WM_ENTERSIZEMOVE, 0, 0);
    SetCapture(h);
    QUEUE *q = queue_current();
    LOCK();
    q->capture_kind = 1;
    q->modal++;
    UNLOCK();
    BOOL done = FALSE, cancel = FALSE;
    while (!done && IsWindow(h)) {
        MSG m;
        if (!msg_peek(&m, NULL, 0, 0, PM_REMOVE, TRUE, FALSE))
            continue;
        if (m.message == WM_QUIT) {
            PostQuitMessage((int)m.wParam);
            break;
        }
        if (CallMsgFilterA(&m, MSGF_MAX))
            continue;
        POINT p = m.pt;
        BOOL moved = FALSE;
        switch (m.message) {
        case WM_MOUSEMOVE:
        case WM_NCMOUSEMOVE:
            if (keyboard && !moving && !edge)
                break;
            if (!keyboard && m.message == WM_MOUSEMOVE && !(m.wParam & (MK_LBUTTON | MK_RBUTTON))) {
                /* the button is up but its release never arrived: stop here
                 * rather than drag on with nothing held */
                done = TRUE;
                break;
            }
            moved = TRUE;
            break;
        case WM_LBUTTONUP:
        case WM_NCLBUTTONUP:
            done = TRUE;
            break;
        case WM_LBUTTONDOWN:
            if (keyboard)
                done = TRUE;
            break;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            int step = (GetKeyState(VK_CONTROL) & 0x8000) ? 1 : 8;
            POINT c;
            GetCursorPos(&c);
            switch (m.wParam) {
            case VK_RETURN:
                done = TRUE;
                break;
            case VK_ESCAPE:
                done = cancel = TRUE;
                break;
            case VK_LEFT:
                c.x -= step;
                if (!moving && !edge)
                    edge = HTLEFT;
                moved = TRUE;
                break;
            case VK_RIGHT:
                c.x += step;
                if (!moving && !edge)
                    edge = HTRIGHT;
                moved = TRUE;
                break;
            case VK_UP:
                c.y -= step;
                if (!moving && !edge)
                    edge = HTTOP;
                moved = TRUE;
                break;
            case VK_DOWN:
                c.y += step;
                if (!moving && !edge)
                    edge = HTBOTTOM;
                moved = TRUE;
                break;
            }
            if (moved) {
                SetCursorPos(c.x, c.y);
                p = c;
            }
            break;
        }
        case WM_CANCELMODE:
            done = cancel = TRUE;
            break;
        default:
            TranslateMessage(&m);
            DispatchMessageA(&m);
            continue;
        }
        if (!moved || done)
            continue;
        int dx = p.x - start.x, dy = p.y - start.y;
        RECT r = orig;
        if (moving) {
            OffsetRect(&r, dx, dy);
            /* keep a grabbable part of the caption on screen */
            if (r.top < limit.top && !child)
                OffsetRect(&r, 0, limit.top - r.top);
            if (r.top > limit.bottom - 8)
                OffsetRect(&r, 0, limit.bottom - 8 - r.top);
            if (r.right < limit.left + 24)
                OffsetRect(&r, limit.left + 24 - r.right, 0);
            if (r.left > limit.right - 24)
                OffsetRect(&r, limit.right - 24 - r.left, 0);
            SendMessageA(h, WM_MOVING, WMSZ_TOPLEFT, (LPARAM)&r);
        } else {
            if (edge == HTLEFT || edge == HTTOPLEFT || edge == HTBOTTOMLEFT)
                r.left += dx;
            if (edge == HTRIGHT || edge == HTTOPRIGHT || edge == HTBOTTOMRIGHT)
                r.right += dx;
            if (edge == HTTOP || edge == HTTOPLEFT || edge == HTTOPRIGHT)
                r.top += dy;
            if (edge == HTBOTTOM || edge == HTBOTTOMLEFT || edge == HTBOTTOMRIGHT)
                r.bottom += dy;
            int wdt = rect_w(&r), hgt = rect_h(&r);
            if (wdt < mmi.ptMinTrackSize.x) {
                if (r.left != orig.left)
                    r.left = r.right - mmi.ptMinTrackSize.x;
                else
                    r.right = r.left + mmi.ptMinTrackSize.x;
            }
            if (hgt < mmi.ptMinTrackSize.y) {
                if (r.top != orig.top)
                    r.top = r.bottom - mmi.ptMinTrackSize.y;
                else
                    r.bottom = r.top + mmi.ptMinTrackSize.y;
            }
            if (rect_w(&r) > mmi.ptMaxTrackSize.x) {
                if (r.left != orig.left)
                    r.left = r.right - mmi.ptMaxTrackSize.x;
                else
                    r.right = r.left + mmi.ptMaxTrackSize.x;
            }
            if (rect_h(&r) > mmi.ptMaxTrackSize.y) {
                if (r.top != orig.top)
                    r.top = r.bottom - mmi.ptMaxTrackSize.y;
                else
                    r.bottom = r.top + mmi.ptMaxTrackSize.y;
            }
            SendMessageA(h, WM_SIZING, wmsz_of(edge), (LPARAM)&r);
        }
        if (!EqualRect(&r, &cur)) {
            cur = r;
            RECT pr = r;
            if (child && parent)
                MapWindowPoints(NULL, parent, (POINT *)&pr, 2);
            SetWindowPos(h, 0, pr.left, pr.top, rect_w(&pr), rect_h(&pr),
                         SWP_NOZORDER | SWP_NOACTIVATE | (moving ? SWP_NOSIZE : 0));
            /* repaint promptly so a fast drag leaves no trails */
            UpdateWindow(h);
        }
    }
    if (cancel && IsWindow(h)) {
        RECT pr = orig;
        if (child && parent)
            MapWindowPoints(NULL, parent, (POINT *)&pr, 2);
        SetWindowPos(h, 0, pr.left, pr.top, rect_w(&pr), rect_h(&pr), SWP_NOZORDER | SWP_NOACTIVATE);
    }
    LOCK();
    q->capture_kind = 0;
    q->modal--;
    UNLOCK();
    ReleaseCapture();
    if (IsWindow(h))
        SendMessageA(h, WM_EXITSIZEMOVE, 0, 0);
    LOCK();
}

/* ------------------------------------------------------------------ cascade / tile */
WORD WINAPI CascadeWindows(HWND parent, UINT how, const RECT *rc, UINT n, const HWND *kids)
{
    RECT area;
    if (rc)
        area = *rc;
    else if (parent)
        GetClientRect(parent, &area);
    else
        SystemParametersInfoA(SPI_GETWORKAREA, 0, &area, 0);
    HWND list[128];
    int cnt = 0;
    LOCK();
    WND *p = parent ? wnd_get(parent) : desktop_wnd;
    for (WND *c = p ? p->child : NULL; c && cnt < 128; c = c->next)
        if ((c->style & WS_VISIBLE) && !(c->style & WS_MINIMIZE) && (c->style & WS_CAPTION) == WS_CAPTION &&
            c->self != taskbar_hwnd)
            list[cnt++] = c->self;
    UNLOCK();
    if (kids) {
        cnt = imin(n, 128);
        for (int i = 0; i < cnt; i++)
            list[i] = kids[i];
    }
    int step = sys_metrics[SM_CYCAPTION] + sys_metrics[SM_CYFRAME];
    int w = rect_w(&area) * 2 / 3, hgt = rect_h(&area) * 2 / 3;
    for (int i = cnt - 1, k = 0; i >= 0; i--, k++) {
        if (IsZoomed(list[i]))
            ShowWindow(list[i], SW_RESTORE);
        SetWindowPos(list[i], HWND_TOP, area.left + (k % 10) * step, area.top + (k % 10) * step, w, hgt,
                     SWP_NOACTIVATE);
    }
    return (WORD)cnt;
}

WORD WINAPI TileWindows(HWND parent, UINT how, const RECT *rc, UINT n, const HWND *kids)
{
    RECT area;
    if (rc)
        area = *rc;
    else if (parent)
        GetClientRect(parent, &area);
    else
        SystemParametersInfoA(SPI_GETWORKAREA, 0, &area, 0);
    HWND list[128];
    int cnt = 0;
    LOCK();
    WND *p = parent ? wnd_get(parent) : desktop_wnd;
    for (WND *c = p ? p->child : NULL; c && cnt < 128; c = c->next)
        if ((c->style & WS_VISIBLE) && !(c->style & WS_MINIMIZE) && (c->style & WS_CAPTION) == WS_CAPTION &&
            c->self != taskbar_hwnd)
            list[cnt++] = c->self;
    UNLOCK();
    if (kids) {
        cnt = imin(n, 128);
        for (int i = 0; i < cnt; i++)
            list[i] = kids[i];
    }
    if (!cnt)
        return 0;
    int cols = 1;
    while (cols * cols < cnt)
        cols++;
    int rows = (cnt + cols - 1) / cols;
    if (how & MDITILE_HORIZONTAL) {
        int t = cols;
        cols = rows;
        rows = t;
    }
    int cw = rect_w(&area) / cols, ch = rect_h(&area) / rows;
    for (int i = 0; i < cnt; i++) {
        int c = i % cols, r = i / cols;
        if (IsZoomed(list[i]))
            ShowWindow(list[i], SW_RESTORE);
        SetWindowPos(list[i], 0, area.left + c * cw, area.top + r * ch, cw, ch, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    return (WORD)cnt;
}

BOOL WINAPI FlashWindow(HWND h, BOOL invert)
{
    LOCK();
    WND *w = wnd_get(h);
    BOOL was = w && (w->flags & WF_ACTIVEFRAME);
    UNLOCK();
    if (!w)
        return FALSE;
    if (invert)
        SendMessageA(h, WM_NCACTIVATE, !was, 0);
    else {
        QUEUE *q = queue_current();
        SendMessageA(h, WM_NCACTIVATE, q && q->active == h, 0);
    }
    if (shell_hwnd)
        PostMessageA(shell_hwnd, WM_INF_SHELLHOOK, HSHELL_FLASH, (LPARAM)h);
    return was;
}

BOOL WINAPI FlashWindowEx(PFLASHWINFO fi)
{
    if (!fi)
        return FALSE;
    return FlashWindow(fi->hwnd, (fi->dwFlags & FLASHW_ALL) != 0);
}

BOOL WINAPI IsWindowArranged(HWND h) { return FALSE; }
