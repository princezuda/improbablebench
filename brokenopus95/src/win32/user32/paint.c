/* Visible regions, update regions and painting: what a window may draw on,
 * what it has to redraw, BeginPaint/EndPaint, GetDC and scrolling. All
 * regions here are in screen coordinates. */
#include "user.h"

volatile DWORD vis_generation = 1;

void win_bump_vis(void)
{
    vis_generation++;
    if (vis_generation == 0)
        vis_generation = 1;
}

/* ------------------------------------------------------------------ visible regions */
static void subtract_window(RGN *r, WND *c)
{
    RECT sr;
    wnd_screen_rect(c, &sr);
    if (c->wrgn) {
        /* a window region never reaches past the window rectangle (it may be
         * larger after the window shrinks): what lies beyond stays visible */
        RGN *t = InfRgnNew();
        InfRgnCopy(t, c->wrgn);
        InfRgnOffset(t, sr.left, sr.top);
        InfRgnIntersectRect(t, &sr);
        InfRgnCombine(r, r, t, RGN_DIFF);
        InfRgnFree(t);
    } else
        InfRgnSubtractRect(r, &sr);
}

/* siblings above 'w' in its parent's z-order */
static void clip_siblings_above(RGN *r, WND *w)
{
    for (WND *s = w->prev; s; s = s->prev)
        if ((s->style & WS_VISIBLE) && !(s->exstyle & WS_EX_TRANSPARENT))
            subtract_window(r, s);
}

void win_vis_region(WND *w, DWORD dcx, RGN *out, POINT *origin)
{
    InfRgnSetEmpty(out);
    if (origin)
        origin->x = origin->y = 0;
    if (!w)
        return;
    RECT r;
    if (dcx & DCX_WINDOW)
        wnd_screen_rect(w, &r);
    else
        wnd_client_screen(w, &r);
    if (origin) {
        origin->x = r.left;
        origin->y = r.top;
    }
    if (!wnd_is_visible(w))
        return;
    WND *base = w;
    if ((dcx & DCX_PARENTCLIP) && w->parent && w->parent != desktop_wnd) {
        base = w->parent;
        wnd_client_screen(base, &r);
        dcx &= ~(DCX_CLIPSIBLINGS | DCX_CLIPCHILDREN);
    }
    InfRgnSetRect(out, r.left, r.top, r.right, r.bottom);
    if (base->wrgn && base == w) {
        RECT sr;
        wnd_screen_rect(w, &sr);
        RGN *t = InfRgnNew();
        InfRgnCopy(t, w->wrgn);
        InfRgnOffset(t, sr.left, sr.top);
        InfRgnCombine(out, out, t, RGN_AND);
        InfRgnFree(t);
    }
    if (dcx & DCX_CLIPCHILDREN)
        for (WND *c = base->child; c; c = c->next)
            if (c->style & WS_VISIBLE)
                subtract_window(out, c);
    if (base != desktop_wnd && ((dcx & DCX_CLIPSIBLINGS) || base->parent == desktop_wnd))
        clip_siblings_above(out, base);
    for (WND *c = base, *p = base->parent; p && p != desktop_wnd; c = p, p = p->parent) {
        RECT pc;
        wnd_client_screen(p, &pc);
        InfRgnIntersectRect(out, &pc);
        if (p->wrgn) {
            RECT sr;
            wnd_screen_rect(p, &sr);
            RGN *t = InfRgnNew();
            InfRgnCopy(t, p->wrgn);
            InfRgnOffset(t, sr.left, sr.top);
            InfRgnCombine(out, out, t, RGN_AND);
            InfRgnFree(t);
        }
        if ((p->style & WS_CLIPSIBLINGS) || p->parent == desktop_wnd)
            clip_siblings_above(out, p);
        (void)c;
    }
    RECT scr = { 0, 0, sys_metrics[SM_CXSCREEN], sys_metrics[SM_CYSCREEN] };
    InfRgnIntersectRect(out, &scr);
}

/* GDI's callback: recompute a window DC's visible region */
static void vis_callback(HWND h, DWORD flags, RGN *out, POINT *origin)
{
    WND *w = h ? wnd_get(h) : NULL;
    if (!w) {
        InfRgnSetEmpty(out);
        return;
    }
    win_vis_region(w, flags, out, origin);
    /* a window being painted by BeginPaint never draws outside its update area */
}

/* GDI's palette callbacks: a window realises in the foreground when its
 * top-level window is the active one; a change to the system palette is
 * announced to every top-level window */
static BOOL WINAPI pal_is_fg(HWND h)
{
    if (!h)
        return TRUE;            /* the screen DC */
    LOCK();
    WND *w = wnd_get(h);
    WND *top = w ? wnd_top_level(w) : NULL;
    BOOL r = top && fg_queue && fg_queue->active == top->self;
    UNLOCK();
    return r;
}

static void WINAPI pal_changed(HWND h) { SendNotifyMessageA(HWND_BROADCAST, WM_PALETTECHANGED, (WPARAM)h, 0); }

void paint_init(void)
{
    InfSetVisCallback((VISFN)vis_callback, &vis_generation);
    InfSetPaletteCallbacks(pal_is_fg, pal_changed);
}

/* ------------------------------------------------------------------ update regions */
static void mark_paint(WND *w)
{
    QUEUE *q = w->q;
    if (q && !q->dead) {
        q->wake_bits |= QS_PAINT;
        q->changed_bits |= QS_PAINT;
        queue_wake(q);
    }
}

/* the area a window's update region may cover: its window rect clipped by its ancestors */
static void clip_to_window(WND *w, RGN *r, BOOL frame)
{
    RECT a;
    if (frame)
        wnd_screen_rect(w, &a);
    else
        wnd_client_screen(w, &a);
    InfRgnIntersectRect(r, &a);
    for (WND *p = w->parent; p && p != desktop_wnd; p = p->parent) {
        RECT pc;
        wnd_client_screen(p, &pc);
        InfRgnIntersectRect(r, &pc);
    }
}

static BOOL touches_frame(WND *w, const RGN *r)
{
    RECT wr, cr;
    wnd_screen_rect(w, &wr);
    wnd_client_screen(w, &cr);
    if (EqualRect(&wr, &cr))
        return FALSE;
    RGN *t = InfRgnNew();
    InfRgnCopy(t, r);
    InfRgnIntersectRect(t, &wr);
    InfRgnSubtractRect(t, &cr);
    BOOL any = !rgn_empty(t);
    InfRgnFree(t);
    return any;
}

void win_invalidate(WND *w, const RGN *screen_rgn, UINT flags)
{
    if (!w || (w->flags & WF_DESTROYED))
        return;
    BOOL visible = wnd_is_visible(w);
    if (flags & RDW_INVALIDATE) {
        if (visible) {
            RGN *r = InfRgnNew();
            if (screen_rgn)
                InfRgnCopy(r, screen_rgn);
            else {
                RECT a;
                if (flags & RDW_FRAME)
                    wnd_screen_rect(w, &a);
                else
                    wnd_client_screen(w, &a);
                InfRgnSetRect(r, a.left, a.top, a.right, a.bottom);
            }
            clip_to_window(w, r, (flags & RDW_FRAME) != 0);
            if (!rgn_empty(r)) {
                if ((flags & RDW_FRAME) && touches_frame(w, r))
                    w->flags |= WF_NCPAINT;
                /* the client part */
                RECT cr;
                wnd_client_screen(w, &cr);
                InfRgnIntersectRect(r, &cr);
                if (!rgn_empty(r)) {
                    if (!w->update)
                        w->update = InfRgnNew();
                    InfRgnCombine(w->update, w->update, r, RGN_OR);
                    if (flags & RDW_ERASE)
                        w->flags |= WF_ERASE;
                }
                mark_paint(w);
            }
            InfRgnFree(r);
        }
    } else if (flags & RDW_VALIDATE) {
        if (w->update) {
            if (screen_rgn) {
                InfRgnCombine(w->update, w->update, screen_rgn, RGN_DIFF);
                if (rgn_empty(w->update)) {
                    InfRgnFree(w->update);
                    w->update = NULL;
                }
            } else {
                InfRgnFree(w->update);
                w->update = NULL;
            }
        }
        if (!w->update || (flags & RDW_NOERASE))
            w->flags &= ~WF_ERASE;
        if (flags & RDW_NOFRAME)
            w->flags &= ~WF_NCPAINT;
        else if (!screen_rgn)
            w->flags &= ~WF_NCPAINT;
    }
    if (flags & RDW_INTERNALPAINT) {
        w->flags |= WF_INTERNALPAINT;
        mark_paint(w);
    }
    if (flags & RDW_NOINTERNALPAINT)
        w->flags &= ~WF_INTERNALPAINT;
    if ((flags & RDW_NOERASE) && (flags & RDW_INVALIDATE))
        ;
    BOOL kids = (flags & RDW_ALLCHILDREN) || (!(flags & RDW_NOCHILDREN) && !(w->style & WS_CLIPCHILDREN));
    if (kids)
        for (WND *c = w->child; c; c = c->next)
            if (c->style & WS_VISIBLE || (flags & RDW_VALIDATE))
                win_invalidate(c, screen_rgn, (flags | RDW_FRAME) & ~RDW_NOCHILDREN);
}

void win_validate(WND *w, const RGN *screen_rgn, BOOL children)
{
    win_invalidate(w, screen_rgn, RDW_VALIDATE | RDW_NOFRAME | (children ? RDW_ALLCHILDREN : RDW_NOCHILDREN));
}

/* everything intersecting an area of the screen repaints (exposure) */
void win_invalidate_screen(const RGN *r)
{
    if (!r || rgn_empty(r))
        return;
    win_invalidate(desktop_wnd, r, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}

static WND *find_paint_in(WND *w, QUEUE *q)
{
    for (; w; w = w->next) {
        if (!(w->style & WS_VISIBLE)) {
            continue;
        }
        if (w->tid == q->tid && (w->update || (w->flags & (WF_INTERNALPAINT | WF_NCPAINT))))
            return w;
        if (w->child) {
            WND *c = find_paint_in(w->child, q);
            if (c)
                return c;
        }
    }
    return NULL;
}

WND *win_find_paint(QUEUE *q, HWND filter)
{
    if (!desktop_wnd)
        return NULL;
    if (filter) {
        WND *f = wnd_get(filter);
        if (!f || !wnd_is_visible(f))
            return NULL;
        if (f->tid == q->tid && (f->update || (f->flags & (WF_INTERNALPAINT | WF_NCPAINT))))
            return f;
        return f->child ? find_paint_in(f->child, q) : NULL;
    }
    if (desktop_wnd->tid == q->tid &&
        (desktop_wnd->update || (desktop_wnd->flags & (WF_INTERNALPAINT | WF_NCPAINT))))
        return desktop_wnd;
    WND *r = find_paint_in(desktop_wnd->child, q);
    if (!r)
        q->wake_bits &= ~QS_PAINT;
    return r;
}

/* ------------------------------------------------------------------ API: invalidation */
static RGN *client_to_screen_rgn(WND *w, const RECT *r, HRGN hr, BOOL frame)
{
    RGN *g = InfRgnNew();
    POINT o;
    if (frame) {
        RECT sr;
        wnd_screen_rect(w, &sr);
        o.x = sr.left;
        o.y = sr.top;
    } else
        o = wnd_client_origin(w);
    if (hr) {
        RGN *src = InfRgnFromHandle(hr);
        if (src)
            InfRgnCopy(g, src);
        InfRgnOffset(g, o.x, o.y);
    } else if (r) {
        InfRgnSetRect(g, r->left + o.x, r->top + o.y, r->right + o.x, r->bottom + o.y);
    } else {
        RECT a;
        if (frame)
            wnd_screen_rect(w, &a);
        else
            wnd_client_screen(w, &a);
        InfRgnSetRect(g, a.left, a.top, a.right, a.bottom);
    }
    return g;
}

void paint_now(HWND h, UINT flags);

BOOL WINAPI RedrawWindow(HWND h, const RECT *rc, HRGN hr, UINT flags)
{
    LOCK();
    WND *w = h ? wnd_get(h) : desktop_wnd;
    if (!w) {
        UNLOCK();
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    h = w->self;
    if (flags & (RDW_INVALIDATE | RDW_VALIDATE | RDW_INTERNALPAINT | RDW_NOINTERNALPAINT)) {
        BOOL frame = (flags & RDW_FRAME) != 0 && !rc && !hr;
        RGN *g = (rc || hr) ? client_to_screen_rgn(w, rc, hr, FALSE) : NULL;
        if (!g && (flags & RDW_FRAME))
            g = client_to_screen_rgn(w, NULL, NULL, TRUE);
        (void)frame;
        win_invalidate(w, g, flags);
        if (g)
            InfRgnFree(g);
    }
    UNLOCK();
    if (flags & (RDW_UPDATENOW | RDW_ERASENOW))
        paint_now(h, flags);
    return TRUE;
}

BOOL WINAPI InvalidateRect(HWND h, const RECT *r, BOOL erase)
{
    if (!h) {
        /* all windows */
        return RedrawWindow(NULL, r, NULL, RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN | (erase ? RDW_ERASE : 0));
    }
    return RedrawWindow(h, r, NULL, RDW_INVALIDATE | (erase ? RDW_ERASE : 0));
}

BOOL WINAPI InvalidateRgn(HWND h, HRGN r, BOOL erase)
{
    return RedrawWindow(h, NULL, r, RDW_INVALIDATE | (erase ? RDW_ERASE : 0));
}

BOOL WINAPI ValidateRect(HWND h, const RECT *r)
{
    return RedrawWindow(h, r, NULL, RDW_VALIDATE | RDW_NOCHILDREN);
}

BOOL WINAPI ValidateRgn(HWND h, HRGN r) { return RedrawWindow(h, NULL, r, RDW_VALIDATE | RDW_NOCHILDREN); }

BOOL WINAPI GetUpdateRect(HWND h, LPRECT r, BOOL erase)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    BOOL any = FALSE;
    if (w) {
        any = w->update && !rgn_empty(w->update);
        if (r) {
            if (any) {
                POINT o = wnd_client_origin(w);
                *r = w->update->box;
                OffsetRect(r, -o.x, -o.y);
            } else
                SetRectEmpty(r);
        }
    }
    UNLOCK();
    if (any && erase)
        RedrawWindow(h, NULL, NULL, RDW_ERASENOW | RDW_NOCHILDREN);
    return any;
}

int WINAPI GetUpdateRgn(HWND h, HRGN hr, BOOL erase)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    int type = ERROR;
    if (w) {
        RGN *dst = InfRgnFromHandle(hr);
        if (dst) {
            if (w->update) {
                POINT o = wnd_client_origin(w);
                InfRgnCopy(dst, w->update);
                InfRgnOffset(dst, -o.x, -o.y);
            } else
                InfRgnSetEmpty(dst);
            type = InfRgnType(dst);
        }
    }
    UNLOCK();
    if (erase && type != NULLREGION && type != ERROR)
        RedrawWindow(h, NULL, NULL, RDW_ERASENOW | RDW_NOCHILDREN);
    return type;
}

int WINAPI ExcludeUpdateRgn(HDC hdc, HWND h)
{
    LOCK();
    WND *w = wnd_get(h);
    int r = ERROR;
    if (w && w->update) {
        POINT o = wnd_client_origin(w);
        RGN *t = InfRgnNew();
        InfRgnCopy(t, w->update);
        InfRgnOffset(t, -o.x, -o.y);
        HRGN hr = InfRgnToHandle(t);
        InfRgnFree(t);
        UNLOCK();
        r = ExtSelectClipRgn(hdc, hr, RGN_DIFF);
        DeleteObject(hr);
        return r;
    }
    UNLOCK();
    RECT c;
    return GetClipBox(hdc, &c);
}

/* ------------------------------------------------------------------ painting now */
/* WM_NCPAINT then WM_ERASEBKGND (ERASENOW) or WM_PAINT (UPDATENOW) for a
 * window and, unless told otherwise, its children */
void paint_now(HWND h, UINT flags)
{
    LOCK();
    WND *w = wnd_get(h);
    if (!w || !wnd_is_visible(w)) {
        UNLOCK();
        return;
    }
    BOOL mine = w->tid == GetCurrentThreadId();
    UNLOCK();
    if (mine) {
        LOCK();
        w = wnd_get(h);
        DWORD f = w ? w->flags : 0;
        BOOL upd = w && w->update;
        UNLOCK();
        if (f & WF_NCPAINT) {
            LOCK();
            if ((w = wnd_get(h)))
                w->flags &= ~WF_NCPAINT;
            UNLOCK();
            SendMessageA(h, WM_NCPAINT, 1, 0);
        }
        if (flags & RDW_UPDATENOW) {
            if (upd || (f & WF_INTERNALPAINT)) {
                LOCK();
                if ((w = wnd_get(h)))
                    w->flags &= ~WF_INTERNALPAINT;
                UNLOCK();
                SendMessageA(h, WM_PAINT, 0, 0);
            }
        } else if ((flags & RDW_ERASENOW) && upd && (f & WF_ERASE)) {
            HDC dc = GetDCEx(h, NULL, DCX_USESTYLE | DCX_CACHE);
            LOCK();
            w = wnd_get(h);
            if (w && w->update) {
                RGN *pr = InfRgnNew();
                InfRgnCopy(pr, w->update);
                UNLOCK();
                InfSetPaintRegion(dc, pr);
                InfRgnFree(pr);
                LOCK();
            }
            if ((w = wnd_get(h)))
                w->flags &= ~WF_ERASE;
            UNLOCK();
            if (!SendMessageA(h, WM_ERASEBKGND, (WPARAM)dc, 0)) {
                LOCK();
                if ((w = wnd_get(h)))
                    w->flags |= WF_ERASE;   /* not erased: BeginPaint reports fErase */
                UNLOCK();
            }
            ReleaseDC(h, dc);
        }
    }
    if (flags & RDW_NOCHILDREN)
        return;
    HWND kids[256];
    int n = 0;
    LOCK();
    w = wnd_get(h);
    if (w && ((flags & RDW_ALLCHILDREN) || !(w->style & WS_CLIPCHILDREN) || (flags & RDW_UPDATENOW)))
        for (WND *c = w->child; c && n < 256; c = c->next)
            if (c->style & WS_VISIBLE)
                kids[n++] = c->self;
    UNLOCK();
    for (int i = 0; i < n; i++)
        paint_now(kids[i], flags);
}

BOOL WINAPI UpdateWindow(HWND h)
{
    if (!IsWindow(h))
        return FALSE;
    paint_now(h, RDW_UPDATENOW | RDW_ALLCHILDREN);
    return TRUE;
}

/* ------------------------------------------------------------------ DCs */
typedef struct DCE {
    HDC hdc;
    HWND hwnd;
    DWORD tid, pid;
    BOOL owned;         /* CS_OWNDC / CS_CLASSDC: ReleaseDC keeps it */
} DCE;
/* The cache is one table for every process. A thread may hold at most
 * DCE_PER_THREAD cache DCs (a program that never calls ReleaseDC gets its
 * oldest recycled, as the original's five-entry cache did), and entries of
 * processes that died, or whose DC is gone, are reclaimed: otherwise one
 * leaking program fills the table and every later GetDC in the system
 * returns a DC that ReleaseDC cannot find, which leaks for good. */
#define MAX_DCE 1024
#define DCE_PER_THREAD 256
static DCE dces[MAX_DCE];

static void dce_purge_stale(void)
{
    for (int i = 0; i < MAX_DCE; i++) {
        if (!dces[i].hdc)
            continue;
        DWORD t = GetObjectType(dces[i].hdc);
        if (t != OBJ_DC && t != OBJ_MEMDC)
            dces[i].hdc = NULL;         /* the DC itself was already freed */
    }
}

static DCE *dce_find(HDC h)
{
    for (int i = 0; i < MAX_DCE; i++)
        if (dces[i].hdc == h)
            return &dces[i];
    return NULL;
}

static DCE *dce_new(HDC h, HWND hwnd, BOOL owned)
{
    DWORD me = GetCurrentThreadId();
    if (!owned) {
        int mine = 0, victim = -1;
        for (int i = 0; i < MAX_DCE; i++)
            if (dces[i].hdc && dces[i].tid == me && !dces[i].owned) {
                mine++;
                if (victim < 0)
                    victim = i;
            }
        if (mine >= DCE_PER_THREAD && victim >= 0) {
            InfReleaseWindowDC(dces[victim].hdc);
            dces[victim].hdc = NULL;
        }
    }
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < MAX_DCE; i++)
            if (!dces[i].hdc) {
                dces[i].hdc = h;
                dces[i].hwnd = hwnd;
                dces[i].tid = me;
                dces[i].pid = GetCurrentProcessId();
                dces[i].owned = owned;
                return &dces[i];
            }
        dce_purge_stale();
    }
    return NULL;
}

/* everything a dead process left in the cache */
void dce_process_cleanup(DWORD pid)
{
    for (int i = 0; i < MAX_DCE; i++)
        if (dces[i].hdc && dces[i].pid == pid) {
            InfReleaseWindowDC(dces[i].hdc);
            dces[i].hdc = NULL;
        }
}

/* processes with entries in the cache (for the reaper's sweep) */
int dce_owner_pids(DWORD *out, int max)
{
    int n = 0;
    for (int i = 0; i < MAX_DCE && n < max; i++) {
        if (!dces[i].hdc)
            continue;
        int k;
        for (k = 0; k < n && out[k] != dces[i].pid; k++)
            ;
        if (k == n)
            out[n++] = dces[i].pid;
    }
    return n;
}

void dce_window_destroyed(WND *w)
{
    for (int i = 0; i < MAX_DCE; i++)
        if (dces[i].hdc && dces[i].hwnd == w->self && dces[i].owned) {
            InfReleaseWindowDC(dces[i].hdc);
            dces[i].hdc = NULL;
        }
    w->owndc = NULL;
}

void dce_thread_cleanup(DWORD tid)
{
    for (int i = 0; i < MAX_DCE; i++)
        if (dces[i].hdc && dces[i].tid == tid && !dces[i].owned) {
            InfReleaseWindowDC(dces[i].hdc);
            dces[i].hdc = NULL;
        }
}

static DWORD dcx_from_style(WND *w, DWORD flags)
{
    if (!(flags & DCX_USESTYLE))
        return flags;
    flags &= ~(DCX_CLIPCHILDREN | DCX_CLIPSIBLINGS | DCX_PARENTCLIP);
    if ((w->style & WS_CLIPCHILDREN) && !(flags & DCX_WINDOW))
        flags |= DCX_CLIPCHILDREN;
    if (w->style & WS_CLIPSIBLINGS)
        flags |= DCX_CLIPSIBLINGS;
    if ((w->cls->style & CS_PARENTDC) && !(flags & DCX_WINDOW) && (w->style & WS_CHILD))
        flags |= DCX_PARENTCLIP;
    if (w->style & WS_MINIMIZE)
        flags &= ~DCX_CLIPCHILDREN;
    return flags;
}

HDC WINAPI GetDCEx(HWND h, HRGN clip, DWORD flags)
{
    LOCK();
    WND *w = h ? wnd_get(h) : NULL;
    if (h && !w) {
        UNLOCK();
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return NULL;
    }
    if (!w) {
        /* GetDC(NULL): the whole screen, unclipped by windows */
        HDC dc = InfCreateWindowDC(NULL, flags & ~DCX_USESTYLE);
        if (dc && !dce_new(dc, h, FALSE)) {
            InfReleaseWindowDC(dc);     /* untracked, it could never be released */
            dc = NULL;
        }
        UNLOCK();
        return dc;
    }
    if (w == desktop_wnd) {
        /* the desktop draws around its children (WS_CLIPCHILDREN) */
        HDC dc = InfCreateWindowDC(desktop_hwnd, dcx_from_style(w, flags) & ~DCX_USESTYLE);
        if (dc && !dce_new(dc, h, FALSE)) {
            InfReleaseWindowDC(dc);
            dc = NULL;
        }
        UNLOCK();
        return dc;
    }
    flags = dcx_from_style(w, flags);
    HDC dc = NULL;
    BOOL own = (w->cls->style & (CS_OWNDC | CS_CLASSDC)) && !(flags & (DCX_CACHE | DCX_WINDOW));
    if (own && (w->cls->style & CS_OWNDC)) {
        if (!w->owndc) {
            w->owndc = InfCreateWindowDC(h, flags);
            if (w->owndc)
                dce_new(w->owndc, h, TRUE);
        }
        dc = w->owndc;
        DC *d = dc_get(dc);
        if (d) {
            d->dcx_flags = flags;
            d->vis_gen = (DWORD)-1;
            d->eff_valid = FALSE;
        }
    } else if (own && (w->cls->style & CS_CLASSDC)) {
        if (!w->cls->classdc) {
            w->cls->classdc = InfCreateWindowDC(h, flags);
            if (w->cls->classdc)
                dce_new(w->cls->classdc, h, TRUE);
        }
        dc = w->cls->classdc;
        DC *d = dc_get(dc);
        if (d) {
            d->hwnd = h;
            d->dcx_flags = flags;
            d->vis_gen = (DWORD)-1;
            d->eff_valid = FALSE;
        }
        DCE *e = dce_find(dc);
        if (e)
            e->hwnd = h;
    } else {
        dc = InfCreateWindowDC(h, flags);
        if (dc && !dce_new(dc, h, FALSE)) {
            /* table full: a leaking application; release the oldest of this thread */
            for (int i = 0; i < MAX_DCE; i++)
                if (dces[i].hdc && dces[i].tid == GetCurrentThreadId() && !dces[i].owned) {
                    InfReleaseWindowDC(dces[i].hdc);
                    dces[i].hdc = NULL;
                    break;
                }
            if (!dce_new(dc, h, FALSE)) {
                InfReleaseWindowDC(dc);
                dc = NULL;
            }
        }
    }
    if (dc) {
        RGN *pr = NULL;
        if (clip && (flags & (DCX_INTERSECTRGN | DCX_EXCLUDERGN))) {
            RGN *src = InfRgnFromHandle(clip);
            if (src) {
                RECT a;
                if (flags & DCX_WINDOW)
                    wnd_screen_rect(w, &a);
                else
                    wnd_client_screen(w, &a);
                pr = InfRgnNew();
                if (flags & DCX_INTERSECTRGN) {
                    InfRgnCopy(pr, src);
                    InfRgnOffset(pr, a.left, a.top);
                } else {
                    RGN *t = InfRgnNew();
                    InfRgnCopy(t, src);
                    InfRgnOffset(t, a.left, a.top);
                    InfRgnSetRect(pr, a.left, a.top, a.right, a.bottom);
                    InfRgnCombine(pr, pr, t, RGN_DIFF);
                    InfRgnFree(t);
                }
            }
        }
        UNLOCK();
        InfSetPaintRegion(dc, pr);
        if (pr)
            InfRgnFree(pr);
        return dc;
    }
    UNLOCK();
    return dc;
}

HDC WINAPI GetDC(HWND h) { return GetDCEx(h, NULL, DCX_USESTYLE | (h ? 0 : DCX_WINDOW)); }
HDC WINAPI GetWindowDC(HWND h) { return GetDCEx(h, NULL, DCX_USESTYLE | DCX_WINDOW); }

int WINAPI ReleaseDC(HWND h, HDC dc)
{
    LOCK();
    DCE *e = dce_find(dc);
    if (!e) {
        UNLOCK();
        return 0;
    }
    if (e->owned) {
        UNLOCK();
        InfSetPaintRegion(dc, NULL);
        return 1;
    }
    e->hdc = NULL;
    UNLOCK();
    InfReleaseWindowDC(dc);
    return 1;
}

HWND WINAPI WindowFromDC(HDC dc)
{
    LOCK();
    DC *d = dc_get(dc);
    HWND r = d && d->type == DCT_WINDOW ? d->hwnd : NULL;
    UNLOCK();
    return r;
}

/* ------------------------------------------------------------------ BeginPaint */
HDC WINAPI BeginPaint(HWND h, LPPAINTSTRUCT ps)
{
    if (!ps) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    memset(ps, 0, sizeof *ps);
    LOCK();
    WND *w = wnd_get_valid(h);
    if (!w) {
        UNLOCK();
        return NULL;
    }
    BOOL ncpaint = (w->flags & WF_NCPAINT) != 0;
    w->flags &= ~(WF_NCPAINT | WF_INTERNALPAINT);
    UNLOCK();
    HideCaret(h);
    if (ncpaint)
        SendMessageA(h, WM_NCPAINT, 1, 0);
    LOCK();
    w = wnd_get(h);
    if (!w) {
        UNLOCK();
        ShowCaret(h);
        return NULL;
    }
    RGN *upd = w->update;
    w->update = NULL;
    BOOL erase = (w->flags & WF_ERASE) != 0;
    w->flags &= ~WF_ERASE;
    w->flags |= WF_INPAINT;
    RECT cr;
    wnd_client_screen(w, &cr);
    if (!upd)
        upd = InfRgnNew();
    InfRgnIntersectRect(upd, &cr);
    if (!(w->style & WS_CLIPCHILDREN) && !rgn_empty(upd))
        /* this DC does not clip children, so the paint lands on any child in
         * the area, including one that moved there after the area became
         * invalid or one already painted: those repaint (after this window,
         * which is painted first) */
        for (WND *c = w->child; c; c = c->next)
            if (c->style & WS_VISIBLE)
                win_invalidate(c, upd, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
    ps->rcPaint = upd->box;
    OffsetRect(&ps->rcPaint, -cr.left, -cr.top);
    if (IsRectEmpty(&ps->rcPaint))
        SetRectEmpty(&ps->rcPaint);
    UNLOCK();
    HDC dc = GetDCEx(h, NULL, DCX_USESTYLE);
    if (!dc) {
        InfRgnFree(upd);
        ShowCaret(h);
        return NULL;
    }
    InfSetPaintRegion(dc, upd);
    InfRgnFree(upd);
    ps->hdc = dc;
    ps->fErase = TRUE;
    if (erase)
        ps->fErase = !SendMessageA(h, WM_ERASEBKGND, (WPARAM)dc, 0);
    return dc;
}

BOOL WINAPI EndPaint(HWND h, const PAINTSTRUCT *ps)
{
    if (!ps)
        return FALSE;
    ReleaseDC(h, ps->hdc);
    ShowCaret(h);
    return TRUE;
}

/* ------------------------------------------------------------------ scrolling */
/* copy screen pixels by (dx,dy) into every rectangle of 'dst' (screen
 * coordinates), ordering the copies so overlapping areas stay correct */
void screen_copy(const RGN *dst, int dx, int dy)
{
    SURF *s = InfScreenSurface();
    int bytes = s ? s->bpp / 8 : 0;     /* 32 bpp, or the 256-colour plane */
    if (!s || (bytes != 4 && bytes != 1) || rgn_empty(dst))
        return;
    int n = dst->n;
    for (int k = 0; k < n; k++) {
        int i = (dy > 0 || (dy == 0 && dx > 0)) ? n - 1 - k : k;
        RECT r = dst->r[i];
        int sx = r.left - dx, sy = r.top - dy;
        int w = r.right - r.left, hgt = r.bottom - r.top;
        if (sx < 0 || sy < 0 || sx + w > s->w || sy + hgt > s->h)
            continue;
        if (dy > 0) {
            for (int y = hgt - 1; y >= 0; y--)
                memmove(s->bits + (r.top + y) * s->stride + r.left * bytes,
                        s->bits + (sy + y) * s->stride + sx * bytes, w * bytes);
        } else {
            for (int y = 0; y < hgt; y++)
                memmove(s->bits + (r.top + y) * s->stride + r.left * bytes,
                        s->bits + (sy + y) * s->stride + sx * bytes, w * bytes);
        }
        InfScreenDirty(r.left, r.top, r.right, r.bottom);
    }
}

/* returns the region (screen coords) that could not be copied */
static RGN *scroll_area(RGN *vis, const RECT *area, const RECT *clip, int dx, int dy)
{
    RGN *src = InfRgnNew();
    InfRgnCopy(src, vis);
    InfRgnIntersectRect(src, area);
    if (clip)
        InfRgnIntersectRect(src, clip);
    RGN *dst = InfRgnNew();
    InfRgnCopy(dst, src);
    InfRgnOffset(dst, dx, dy);
    InfRgnCombine(dst, dst, vis, RGN_AND);
    InfRgnIntersectRect(dst, area);
    if (clip)
        InfRgnIntersectRect(dst, clip);
    screen_copy(dst, dx, dy);
    /* exposed = the area minus what received valid pixels */
    RGN *exposed = InfRgnNew();
    InfRgnCopy(exposed, vis);
    InfRgnIntersectRect(exposed, area);
    if (clip)
        InfRgnIntersectRect(exposed, clip);
    InfRgnCombine(exposed, exposed, dst, RGN_DIFF);
    InfRgnFree(src);
    InfRgnFree(dst);
    return exposed;
}

int WINAPI ScrollWindowEx(HWND h, int dx, int dy, const RECT *scroll, const RECT *clip, HRGN hupd, LPRECT rupd,
                          UINT flags)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    if (!w) {
        UNLOCK();
        return ERROR;
    }
    HideCaret(h);
    RECT cr;
    wnd_client_screen(w, &cr);
    RECT area = cr, cl, *pcl = NULL;
    if (scroll) {
        area = *scroll;
        OffsetRect(&area, cr.left, cr.top);
        IntersectRect(&area, &area, &cr);
    }
    if (clip) {
        cl = *clip;
        OffsetRect(&cl, cr.left, cr.top);
        pcl = &cl;
    }
    RGN *vis = InfRgnNew();
    POINT o;
    win_vis_region(w, DCX_CLIPCHILDREN | DCX_CLIPSIBLINGS, vis, &o);
    RGN *exposed = scroll_area(vis, &area, pcl, dx, dy);
    InfRgnFree(vis);
    /* the existing update region inside the area moves with the pixels */
    if (w->update) {
        RGN *inside = InfRgnNew();
        InfRgnCopy(inside, w->update);
        InfRgnIntersectRect(inside, &area);
        if (!rgn_empty(inside)) {
            InfRgnCombine(w->update, w->update, inside, RGN_DIFF);
            InfRgnOffset(inside, dx, dy);
            InfRgnIntersectRect(inside, &area);
            InfRgnCombine(exposed, exposed, inside, RGN_OR);
        }
        InfRgnFree(inside);
    }
    if (flags & SW_SCROLLCHILDREN) {
        for (WND *c = w->child; c; c = c->next) {
            RECT sr;
            wnd_screen_rect(c, &sr);
            RECT tmp;
            if (!scroll || IntersectRect(&tmp, &sr, &area)) {
                OffsetRect(&c->rw, dx, dy);
                OffsetRect(&c->rc, dx, dy);
                if (c->update)
                    InfRgnOffset(c->update, dx, dy);
            }
        }
        win_bump_vis();
    }
    int type = InfRgnType(exposed);
    if (rupd) {
        *rupd = exposed->box;
        OffsetRect(rupd, -cr.left, -cr.top);
        if (rgn_empty(exposed))
            SetRectEmpty(rupd);
    }
    if (hupd) {
        RGN *d = InfRgnFromHandle(hupd);
        if (d) {
            InfRgnCopy(d, exposed);
            InfRgnOffset(d, -cr.left, -cr.top);
        }
    }
    if (flags & (SW_INVALIDATE | SW_ERASE))
        win_invalidate(w, exposed,
                       RDW_INVALIDATE | ((flags & SW_ERASE) ? RDW_ERASE : 0) |
                           ((flags & SW_SCROLLCHILDREN) ? RDW_ALLCHILDREN : 0));
    InfRgnFree(exposed);
    UNLOCK();
    if (flags & SW_SCROLLCHILDREN) {
        HWND kids[256];
        int n = 0;
        LOCK();
        if ((w = wnd_get(h)))
            for (WND *c = w->child; c && n < 256; c = c->next)
                kids[n++] = c->self;
        UNLOCK();
        for (int i = 0; i < n; i++) {
            RECT r;
            GetWindowRect(kids[i], &r);
            MapWindowPoints(NULL, h, (POINT *)&r, 2);
            SendMessageA(kids[i], WM_MOVE, 0, MAKELPARAM(r.left, r.top));
        }
    }
    if (flags & SW_ERASE)
        RedrawWindow(h, NULL, NULL, RDW_ERASENOW | RDW_NOCHILDREN);
    ShowCaret(h);
    return type;
}

BOOL WINAPI ScrollWindow(HWND h, int dx, int dy, const RECT *scroll, const RECT *clip)
{
    return ScrollWindowEx(h, dx, dy, scroll, clip, NULL, NULL,
                          SW_INVALIDATE | SW_ERASE | (scroll ? 0 : SW_SCROLLCHILDREN)) != ERROR;
}

BOOL WINAPI ScrollDC(HDC hdc, int dx, int dy, const RECT *scroll, const RECT *clip, HRGN hupd, LPRECT rupd)
{
    LOCK();
    DC *d = dc_get(hdc);
    if (!d || !d->surf || !d->surf->is_screen) {
        UNLOCK();
        /* memory DC: a plain self-blit */
        RECT r;
        if (scroll)
            r = *scroll;
        else
            GetClipBox(hdc, &r);
        BitBlt(hdc, r.left + dx, r.top + dy, r.right - r.left, r.bottom - r.top, hdc, r.left, r.top, SRCCOPY);
        if (rupd)
            SetRectEmpty(rupd);
        return TRUE;
    }
    dc_update_clip(d);
    POINT o = d->origin;
    RECT area;
    if (scroll) {
        area = *scroll;
        OffsetRect(&area, o.x, o.y);
    } else
        area = d->eff->box;
    RECT cl, *pcl = NULL;
    if (clip) {
        cl = *clip;
        OffsetRect(&cl, o.x, o.y);
        pcl = &cl;
    }
    RGN *vis = InfRgnNew();
    InfRgnCopy(vis, d->eff);
    RGN *exposed = scroll_area(vis, &area, pcl, dx, dy);
    InfRgnFree(vis);
    if (rupd) {
        *rupd = exposed->box;
        OffsetRect(rupd, -o.x, -o.y);
        if (rgn_empty(exposed))
            SetRectEmpty(rupd);
    }
    if (hupd) {
        RGN *g = InfRgnFromHandle(hupd);
        if (g) {
            InfRgnCopy(g, exposed);
            InfRgnOffset(g, -o.x, -o.y);
        }
    }
    InfRgnFree(exposed);
    UNLOCK();
    return TRUE;
}

/* ------------------------------------------------------------------ LockWindowUpdate */
static HWND locked_window;
BOOL WINAPI LockWindowUpdate(HWND h)
{
    if (h && locked_window)
        return FALSE;
    HWND old = locked_window;
    locked_window = h;
    if (!h && old)
        RedrawWindow(old, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
    return TRUE;
}

/* ------------------------------------------------------------------ misc */
BOOL WINAPI PaintDesktop(HDC hdc)
{
    RECT r;
    GetClipBox(hdc, &r);
    desktop_paint(hdc, &r);
    return TRUE;
}

BOOL WINAPI GdiInvalidateAll(void)
{
    RedrawWindow(NULL, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
    return TRUE;
}
