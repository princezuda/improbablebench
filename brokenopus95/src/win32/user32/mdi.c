/* The multiple document interface: the "MDIClient" class, DefFrameProc,
 * DefMDIChildProc, CreateMDIWindow and TranslateMDISysAccel.
 *
 * Design
 *  - The client's state (MDICLIENT) is allocated from the owner process heap
 *    at WM_NCCREATE. Following the control convention its pointer sits in
 *    window-extra slot 0; it is also published in a window property, which
 *    is how DefFrameProc and DefMDIChildProc find it safely from any window.
 *  - Children are kept in creation order: child i has the control id
 *    idFirstChild + i, and when a child goes away the last one takes its id,
 *    so ids stay contiguous. That order is the numbering of the Window menu:
 *    a separator and "&1 Title" .. "&9 Title" are appended to the window
 *    menu (the active child checked), then "&More Windows..." (id
 *    idFirstChild + 9) when there are more, which opens a list dialog.
 *  - MDI activation is internal to the client: the frame stays the active
 *    top-level window, the active child is brought to the top of the client
 *    and gets WM_NCACTIVATE (active when the frame is) and WM_MDIACTIVATE,
 *    and it keeps the keyboard focus while the frame is active. Our
 *    SetWindowPos does not send WM_CHILDACTIVATE, so DefMDIChildProc also
 *    activates on WM_WINDOWPOSCHANGED without SWP_NOACTIVATE, on
 *    WM_MOUSEACTIVATE, WM_NCLBUTTONDOWN, WM_SETFOCUS and on button-down
 *    WM_PARENTNOTIFY from its descendants (the client handles the same
 *    notification for clicks that reach it).
 *  - Maximised mode: WM_GETMINMAXINFO puts a maximised child's caption and
 *    frame outside the client. When a child reports SIZE_MAXIMIZED its
 *    system menu is inserted at the left of the frame's menu bar as an
 *    HBMMENU_SYSTEM bitmap popup (item data = the child) and minimise /
 *    restore / close HBMMENU_MBAR_* items are appended right-justified; the
 *    frame caption becomes "Frame - [Child]". Activating another child while
 *    one is maximised maximises the new one and restores the old one. Menu
 *    choices from those items reach the frame as WM_COMMAND with the SC_*
 *    id, and DefFrameProc forwards them to the child as WM_SYSCOMMAND.
 *  - Minimised children are small title bars in slots along the bottom of
 *    the client (ShowWindow places them; WM_MDIICONARRANGE repacks them).
 *    WM_MDITILE / WM_MDICASCADE restore a maximised child and arrange the
 *    rest above the icon rows.
 *  - A client created with WS_HSCROLL / WS_VSCROLL shows scroll bars only
 *    while children extend beyond it; scrolling moves the children.
 *  - Children created directly with CreateWindowEx(WS_EX_MDICHILD) are
 *    adopted from WM_PARENTNOTIFY(WM_CREATE) and activated when first shown.
 *  - Everything goes through the public API; no lock is held while any
 *    window procedure runs.
 */
#include "user.h"

void *dlgtpl_begin(DWORD style, DWORD exstyle, int x, int y, int cx, int cy, const char *title, int pointsize,
                   const char *face);
BOOL dlgtpl_item(void *h, DWORD style, DWORD exstyle, int x, int y, int cx, int cy, WORD id, const char *cls,
                 const char *title);
const void *dlgtpl_data(void *h);
void dlgtpl_free(void *h);

#define MDI_PROP "Inf95.MDIClient"
#define MDI_MAGIC 0x4943444Du   /* 'MDCI' */
#define MDI_LISTED 9            /* children listed in the window menu before "More Windows..." */

typedef struct MDICLIENT {
    DWORD magic;
    HWND self, frame;
    HMENU winmenu;              /* the "Window" popup that lists the children */
    UINT idfirst;
    HWND active;
    HWND maxed;                 /* child whose buttons are on the frame's menu bar */
    HMENU barmenu;              /* the bar holding them */
    HMENU maxsys;               /* the child system menu inserted there */
    HWND pending;               /* adopted child to activate when first shown */
    HWND *kids;
    int nkids, cap;
    BOOL sep;                   /* we appended a separator to winmenu */
    char *title;                /* the frame's own title while a child is maximised */
    DWORD sbstyle;              /* WS_HSCROLL | WS_VSCROLL wanted */
    int sbbusy;
    BOOL dying;
} MDICLIENT;

static HANDLE heap(void) { return GetProcessHeap(); }

static BOOL own_process(HWND h)
{
    DWORD pid = 0;
    return h && GetWindowThreadProcessId(h, &pid) && pid == GetCurrentProcessId();
}

static MDICLIENT *mdi_state(HWND client)
{
    if (!client || !own_process(client))
        return NULL;
    MDICLIENT *c = (MDICLIENT *)GetPropA(client, MDI_PROP);
    return c && c->magic == MDI_MAGIC ? c : NULL;
}

static MDICLIENT *mdi_of_child(HWND child)
{
    if (!(GetWindowLongA(child, GWL_STYLE) & WS_CHILD))
        return NULL;
    return mdi_state(GetParent(child));
}

static HWND frame_top(MDICLIENT *c) { return GetAncestor(c->self, GA_ROOT); }

static BOOL frame_active(MDICLIENT *c)
{
    HWND a = GetActiveWindow();
    return a && a == frame_top(c);
}

/* ------------------------------------------------------------------ children */
static int kid_index(MDICLIENT *c, HWND h)
{
    for (int i = 0; i < c->nkids; i++)
        if (c->kids[i] == h)
            return i;
    return -1;
}

static BOOL kid_add(MDICLIENT *c, HWND h)
{
    if (kid_index(c, h) >= 0)
        return TRUE;
    if (c->nkids == c->cap) {
        int nc = c->cap ? c->cap * 2 : 16;
        HWND *nk = c->kids ? HeapReAlloc(heap(), 0, c->kids, nc * sizeof(HWND)) : HeapAlloc(heap(), 0, nc * sizeof(HWND));
        if (!nk)
            return FALSE;
        c->kids = nk;
        c->cap = nc;
    }
    c->kids[c->nkids++] = h;
    SetWindowLongA(h, GWL_ID, c->idfirst + c->nkids - 1);
    LOCK();
    WND *w = wnd_get(h);
    if (w)
        w->flags |= WF_MDICHILD;
    UNLOCK();
    return TRUE;
}

static void kid_remove(MDICLIENT *c, HWND h)
{
    int i = kid_index(c, h);
    if (i < 0)
        return;
    int last = c->nkids - 1;
    if (i != last) {
        /* ids stay contiguous: the last child takes the vacated one */
        c->kids[i] = c->kids[last];
        SetWindowLongA(c->kids[i], GWL_ID, c->idfirst + i);
    }
    c->nkids--;
}

/* visible children in z-order, top first; iconic: -1 any, 0 not, 1 only */
static int kids_zorder(MDICLIENT *c, HWND *out, int max, int iconic, BOOL skip_disabled)
{
    int n = 0;
    for (HWND k = GetWindow(c->self, GW_CHILD); k && n < max; k = GetWindow(k, GW_HWNDNEXT)) {
        if (kid_index(c, k) < 0)
            continue;
        DWORD st = GetWindowLongA(k, GWL_STYLE);
        if (!(st & WS_VISIBLE))
            continue;
        if (iconic >= 0 && iconic != ((st & WS_MINIMIZE) != 0))
            continue;
        if (skip_disabled && (st & WS_DISABLED))
            continue;
        out[n++] = k;
    }
    return n;
}

static HWND *kid_buffer(MDICLIENT *c) { return HeapAlloc(heap(), 0, (c->nkids + 1) * sizeof(HWND)); }

/* ------------------------------------------------------------------ the window menu */
static void menu_unlist(MDICLIENT *c)
{
    if (c->winmenu && IsMenu(c->winmenu)) {
        for (int i = 0; i <= MDI_LISTED; i++)
            DeleteMenu(c->winmenu, c->idfirst + i, MF_BYCOMMAND);
        if (c->sep) {
            int n = GetMenuItemCount(c->winmenu);
            if (n > 0 && (GetMenuState(c->winmenu, n - 1, MF_BYPOSITION) & MF_SEPARATOR))
                DeleteMenu(c->winmenu, n - 1, MF_BYPOSITION);
        }
    }
    c->sep = FALSE;
}

static void menu_list(MDICLIENT *c)
{
    menu_unlist(c);
    if (c->dying || !c->winmenu || !IsMenu(c->winmenu))
        return;
    BOOL first = TRUE;
    for (int i = 0; i < c->nkids && i < MDI_LISTED; i++) {
        HWND k = c->kids[i];
        if (!(GetWindowLongA(k, GWL_STYLE) & WS_VISIBLE))
            continue;
        if (first) {
            AppendMenuA(c->winmenu, MF_SEPARATOR, 0, NULL);
            c->sep = TRUE;
            first = FALSE;
        }
        char t[64], item[80];
        GetWindowTextA(k, t, sizeof t);
        wsprintfA(item, "&%d %s", i + 1, t);
        AppendMenuA(c->winmenu, MF_STRING | (k == c->active ? MF_CHECKED : MF_UNCHECKED), c->idfirst + i, item);
    }
    if (c->nkids > MDI_LISTED) {
        if (first) {
            AppendMenuA(c->winmenu, MF_SEPARATOR, 0, NULL);
            c->sep = TRUE;
        }
        AppendMenuA(c->winmenu, MF_STRING, c->idfirst + MDI_LISTED, "&More Windows...");
    }
}

/* ------------------------------------------------------------------ maximised mode */
static void bar_remove(MDICLIENT *c)
{
    HMENU bar = c->barmenu;
    if (bar && IsMenu(bar)) {
        BOOL ours = c->maxsys && GetSubMenu(bar, 0) == c->maxsys;
        if (!ours) {
            MENUITEMINFOA mi;
            memset(&mi, 0, sizeof mi);
            mi.cbSize = sizeof mi;
            mi.fMask = MIIM_TYPE | MIIM_DATA;
            if (GetMenuItemInfoA(bar, 0, TRUE, &mi) && (mi.fType & MFT_BITMAP) &&
                (HBITMAP)mi.dwTypeData == HBMMENU_SYSTEM && (HWND)mi.dwItemData == c->maxed)
                ours = TRUE;
        }
        if (ours)
            RemoveMenu(bar, 0, MF_BYPOSITION);      /* the popup is the child's; never destroy it */
        DeleteMenu(bar, SC_MINIMIZE, MF_BYCOMMAND);
        DeleteMenu(bar, SC_RESTORE, MF_BYCOMMAND);
        DeleteMenu(bar, SC_CLOSE, MF_BYCOMMAND);
        DrawMenuBar(c->frame);
    }
    c->barmenu = NULL;
    c->maxsys = NULL;
}

static void bar_insert(MDICLIENT *c, HWND child)
{
    bar_remove(c);
    HMENU bar = GetMenu(c->frame);
    if (!bar)
        return;
    HMENU sys = GetSystemMenu(child, FALSE);
    if (sys && InsertMenuA(bar, 0, MF_BYPOSITION | MF_POPUP | MF_BITMAP, (UINT_PTR)sys, (LPCSTR)HBMMENU_SYSTEM)) {
        MENUITEMINFOA mi;
        memset(&mi, 0, sizeof mi);
        mi.cbSize = sizeof mi;
        mi.fMask = MIIM_DATA;
        mi.dwItemData = (ULONG_PTR)child;
        SetMenuItemInfoA(bar, 0, TRUE, &mi);
        c->maxsys = sys;
    }
    DWORD st = GetWindowLongA(child, GWL_STYLE);
    BOOL can_min = (st & WS_MINIMIZEBOX) != 0;
    BOOL can_close = !sys || !(GetMenuState(sys, SC_CLOSE, MF_BYCOMMAND) & MF_GRAYED);
    AppendMenuA(bar, MF_BITMAP | MF_RIGHTJUSTIFY | (can_min ? 0 : MF_GRAYED), SC_MINIMIZE,
                (LPCSTR)(can_min ? HBMMENU_MBAR_MINIMIZE : HBMMENU_MBAR_MINIMIZE_D));
    AppendMenuA(bar, MF_BITMAP | MF_RIGHTJUSTIFY, SC_RESTORE, (LPCSTR)HBMMENU_MBAR_RESTORE);
    AppendMenuA(bar, MF_BITMAP | MF_RIGHTJUSTIFY | (can_close ? 0 : MF_GRAYED), SC_CLOSE,
                (LPCSTR)(can_close ? HBMMENU_MBAR_CLOSE : HBMMENU_MBAR_CLOSE_D));
    c->barmenu = bar;
    DrawMenuBar(c->frame);
}

/* "Frame - [Child]" while a child is maximised */
static void frame_title(MDICLIENT *c)
{
    if (!c->frame || !IsWindow(c->frame))
        return;
    if (!c->maxed) {
        if (c->title) {
            DefWindowProcA(c->frame, WM_SETTEXT, 0, (LPARAM)c->title);
            HeapFree(heap(), 0, c->title);
            c->title = NULL;
        }
        return;
    }
    if (!c->title) {
        int n = GetWindowTextLengthA(c->frame);
        c->title = HeapAlloc(heap(), 0, n + 1);
        if (!c->title)
            return;
        c->title[0] = 0;
        GetWindowTextA(c->frame, c->title, n + 1);
    }
    char ct[256];
    GetWindowTextA(c->maxed, ct, sizeof ct);
    int n = lstrlenA(c->title) + lstrlenA(ct) + 8;
    char *s = HeapAlloc(heap(), 0, n);
    if (!s)
        return;
    if (ct[0])
        wsprintfA(s, "%s - [%s]", c->title, ct);
    else
        lstrcpyA(s, c->title);
    DefWindowProcA(c->frame, WM_SETTEXT, 0, (LPARAM)s);
    HeapFree(heap(), 0, s);
}

static void set_maxed(MDICLIENT *c, HWND child)
{
    if (c->maxed == child)
        return;
    if (child && !c->dying) {
        bar_insert(c, child);
        c->maxed = child;
    } else {
        bar_remove(c);
        c->maxed = NULL;
    }
    frame_title(c);
}

/* where a maximised child goes: its frame and caption outside the client */
static void max_rect(MDICLIENT *c, HWND child, RECT *r)
{
    GetClientRect(c->self, r);
    AdjustWindowRectEx(r, GetWindowLongA(child, GWL_STYLE) & ~(WS_HSCROLL | WS_VSCROLL), FALSE,
                       GetWindowLongA(child, GWL_EXSTYLE));
}

/* ------------------------------------------------------------------ scroll bars */
static void update_scroll(MDICLIENT *c)
{
    if (!c->sbstyle || c->sbbusy || c->dying)
        return;
    c->sbbusy++;
    RECT cr, ext;
    GetClientRect(c->self, &cr);
    ext = cr;
    if (!c->maxed)
        for (int i = 0; i < c->nkids; i++) {
            HWND k = c->kids[i];
            if (!(GetWindowLongA(k, GWL_STYLE) & WS_VISIBLE))
                continue;
            RECT r;
            GetWindowRect(k, &r);
            MapWindowPoints(NULL, c->self, (POINT *)&r, 2);
            UnionRect(&ext, &ext, &r);
        }
    SCROLLINFO si;
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    if (c->sbstyle & WS_HSCROLL) {
        si.nMin = ext.left;
        si.nMax = ext.right - 1;
        si.nPage = rect_w(&cr);
        si.nPos = 0;
        SetScrollInfo(c->self, SB_HORZ, &si, TRUE);
    }
    if (c->sbstyle & WS_VSCROLL) {
        GetClientRect(c->self, &cr);
        si.nMin = ext.top;
        si.nMax = ext.bottom - 1;
        si.nPage = rect_h(&cr);
        si.nPos = 0;
        SetScrollInfo(c->self, SB_VERT, &si, TRUE);
    }
    c->sbbusy--;
}

static void do_scroll(MDICLIENT *c, int bar, WPARAM wp)
{
    SCROLLINFO si;
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SIF_ALL;
    if (!GetScrollInfo(c->self, bar, &si))
        return;
    int line = bar == SB_HORZ ? GetSystemMetrics(SM_CXVSCROLL) : GetSystemMetrics(SM_CYHSCROLL);
    int pos = si.nPos, np = pos;
    switch (LOWORD(wp)) {
    case SB_LINEUP: np -= line; break;
    case SB_LINEDOWN: np += line; break;
    case SB_PAGEUP: np -= (int)si.nPage; break;
    case SB_PAGEDOWN: np += (int)si.nPage; break;
    case SB_THUMBTRACK:
    case SB_THUMBPOSITION: np = si.nTrackPos; break;
    case SB_TOP: np = si.nMin; break;
    case SB_BOTTOM: np = si.nMax; break;
    case SB_ENDSCROLL:
        update_scroll(c);
        return;
    default:
        return;
    }
    int maxpos = si.nMax - (si.nPage ? (int)si.nPage - 1 : 0);
    if (np > maxpos)
        np = maxpos;
    if (np < si.nMin)
        np = si.nMin;
    int d = np - pos;
    if (!d)
        return;
    c->sbbusy++;
    ScrollWindowEx(c->self, bar == SB_HORZ ? -d : 0, bar == SB_VERT ? -d : 0, NULL, NULL, NULL, NULL,
                   SW_SCROLLCHILDREN | SW_INVALIDATE | SW_ERASE);
    SetScrollPos(c->self, bar, np, TRUE);
    c->sbbusy--;
    if (LOWORD(wp) != SB_THUMBTRACK)
        update_scroll(c);
}

/* ------------------------------------------------------------------ activation */
static void activate(MDICLIENT *c, HWND child, BOOL carry_max)
{
    HWND old = c->active;
    if (child && kid_index(c, child) < 0)
        return;
    if (child == old) {
        if (child && frame_active(c) && !IsIconic(child)) {
            HWND f = GetFocus();
            if (!f || (f != child && !IsChild(child, f)))
                SetFocus(child);
        }
        return;
    }
    BOOL oldmax = old && IsWindow(old) && IsZoomed(old);
    c->active = child;
    if (old && IsWindow(old)) {
        SendMessageA(old, WM_NCACTIVATE, FALSE, 0);
        SendMessageA(old, WM_MDIACTIVATE, (WPARAM)old, (LPARAM)child);
    }
    if (!child) {
        if (frame_active(c))
            SetFocus(c->self);
        menu_list(c);
        return;
    }
    if (carry_max && oldmax) {
        /* maximised mode carries over: the new child is maximised first so the
         * old one restores behind it */
        if (!IsZoomed(child))
            ShowWindow(child, SW_SHOWMAXIMIZED);
        if (IsWindow(old) && IsZoomed(old))
            ShowWindow(old, SW_SHOWNOACTIVATE);
    }
    if (c->active != child)
        return;         /* something activated another child meanwhile */
    SetWindowPos(child, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    BOOL fa = frame_active(c);
    SendMessageA(child, WM_NCACTIVATE, fa, 0);
    SendMessageA(child, WM_MDIACTIVATE, (WPARAM)old, (LPARAM)child);
    if (fa && c->active == child) {
        HWND f = GetFocus();
        if (IsIconic(child))
            SetFocus(c->self);
        else if (!f || (f != child && !IsChild(child, f)))
            SetFocus(child);
    }
    menu_list(c);
}

/* the next child in z-order after k, or NULL */
static HWND next_after(MDICLIENT *c, HWND k)
{
    for (HWND h = GetWindow(k, GW_HWNDNEXT); h; h = GetWindow(h, GW_HWNDNEXT))
        if (kid_index(c, h) >= 0 && (GetWindowLongA(h, GWL_STYLE) & WS_VISIBLE) &&
            !(GetWindowLongA(h, GWL_STYLE) & WS_DISABLED))
            return h;
    for (HWND h = GetWindow(c->self, GW_CHILD); h && h != k; h = GetWindow(h, GW_HWNDNEXT))
        if (kid_index(c, h) >= 0 && (GetWindowLongA(h, GWL_STYLE) & WS_VISIBLE) &&
            !(GetWindowLongA(h, GWL_STYLE) & WS_DISABLED))
            return h;
    return NULL;
}

/* a child is leaving: menu bar items, activation, ids, the window menu */
static void child_gone(MDICLIENT *c, HWND k)
{
    if (kid_index(c, k) < 0)
        return;
    BOOL was_max = c->maxed == k || IsZoomed(k);
    if (c->maxed == k)
        set_maxed(c, NULL);
    if (c->pending == k)
        c->pending = NULL;
    HWND next = (!c->dying && c->active == k) ? next_after(c, k) : NULL;
    kid_remove(c, k);
    if (c->active == k) {
        c->active = NULL;
        if (IsWindow(k)) {
            SendMessageA(k, WM_NCACTIVATE, FALSE, 0);
            SendMessageA(k, WM_MDIACTIVATE, (WPARAM)k, (LPARAM)next);
        }
        if (next) {
            if (was_max && !IsIconic(next) && !IsZoomed(next))
                ShowWindow(next, SW_SHOWMAXIMIZED);
            activate(c, next, FALSE);
        } else if (!c->dying && frame_active(c))
            SetFocus(c->self);
    }
    menu_list(c);
}

/* ------------------------------------------------------------------ arranging */
static int arrange_icons(MDICLIENT *c)
{
    HWND *list = kid_buffer(c);
    if (!list)
        return 0;
    int n = kids_zorder(c, list, c->nkids, 1, FALSE);
    int used = 0;
    if (n) {
        /* creation order keeps the slots stable */
        int k = 0;
        for (int i = 0; i < c->nkids; i++)
            for (int j = 0; j < n; j++)
                if (list[j] == c->kids[i]) {
                    HWND t = list[k];
                    list[k] = list[j];
                    list[j] = t;
                    k++;
                    break;
                }
        RECT r;
        GetClientRect(c->self, &r);
        int iw = GetSystemMetrics(SM_CXMINIMIZED), ih = GetSystemMetrics(SM_CYMINIMIZED);
        if (iw <= 0)
            iw = 160;
        if (ih <= 0)
            ih = 24;
        int per_row = imax(1, rect_w(&r) / iw);
        for (int i = 0; i < n; i++)
            SetWindowPos(list[i], NULL, (i % per_row) * iw, r.bottom - ih * (1 + i / per_row), 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        used = ih * ((n + per_row - 1) / per_row);
    }
    HeapFree(heap(), 0, list);
    return used;
}

static void leave_max(MDICLIENT *c)
{
    if (c->maxed && IsWindow(c->maxed))
        ShowWindow(c->maxed, SW_SHOWNOACTIVATE);
}

static int stagger_step(void) { return GetSystemMetrics(SM_CYCAPTION) + GetSystemMetrics(SM_CYFRAME); }

static void cascade(MDICLIENT *c, UINT how)
{
    leave_max(c);
    int icons = arrange_icons(c);
    HWND *list = kid_buffer(c);
    if (!list)
        return;
    int n = kids_zorder(c, list, c->nkids, 0, (how & MDITILE_SKIPDISABLED) != 0);
    RECT r;
    GetClientRect(c->self, &r);
    if (rect_h(&r) - icons > 4 * stagger_step())
        r.bottom -= icons;
    int step = stagger_step();
    int nstag = imax(0, imin(rect_w(&r), rect_h(&r)) / (4 * step));
    int w = imax(rect_w(&r) - nstag * step, 4 * step), h = imax(rect_h(&r) - nstag * step, 3 * step);
    /* bottom of the z-order first: the active child ends furthest down, in front */
    for (int i = n - 1, pos = 0; i >= 0; i--, pos++) {
        int s = (pos % (nstag + 1)) * step;
        SetWindowPos(list[i], NULL, s, s, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    HeapFree(heap(), 0, list);
    update_scroll(c);
}

static int isqrt(int n)
{
    int r = 0;
    while ((r + 1) * (r + 1) <= n)
        r++;
    return r;
}

static void tile(MDICLIENT *c, UINT how)
{
    leave_max(c);
    int icons = arrange_icons(c);
    HWND *list = kid_buffer(c);
    if (!list)
        return;
    int n = kids_zorder(c, list, c->nkids, 0, (how & MDITILE_SKIPDISABLED) != 0);
    if (n) {
        RECT r;
        GetClientRect(c->self, &r);
        if (rect_h(&r) - icons > 4 * stagger_step())
            r.bottom -= icons;
        int per = imax(1, isqrt(n));        /* windows per column (rows per band) */
        int bands = n / per;                /* the last band takes the remainder */
        BOOL horz = (how & MDITILE_HORIZONTAL) != 0;
        int idx = 0;
        for (int b = 0; b < bands; b++) {
            int inband = b == bands - 1 ? n - per * (bands - 1) : per;
            for (int k = 0; k < inband; k++, idx++) {
                int x, y, w, h;
                if (!horz) {    /* columns side by side */
                    x = r.left + rect_w(&r) * b / bands;
                    w = r.left + rect_w(&r) * (b + 1) / bands - x;
                    y = r.top + rect_h(&r) * k / inband;
                    h = r.top + rect_h(&r) * (k + 1) / inband - y;
                } else {        /* rows stacked */
                    y = r.top + rect_h(&r) * b / bands;
                    h = r.top + rect_h(&r) * (b + 1) / bands - y;
                    x = r.left + rect_w(&r) * k / inband;
                    w = r.left + rect_w(&r) * (k + 1) / inband - x;
                }
                SetWindowPos(list[idx], NULL, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
    }
    HeapFree(heap(), 0, list);
    update_scroll(c);
}

/* ------------------------------------------------------------------ creation */
static void default_placement(MDICLIENT *c, int *x, int *y, int *w, int *h, BOOL pos, BOOL size)
{
    RECT r;
    GetClientRect(c->self, &r);
    int step = stagger_step();
    for (int i = 0; i < c->nkids; i++)
        if (IsIconic(c->kids[i])) {
            int ih = GetSystemMetrics(SM_CYMINIMIZED);
            if (rect_h(&r) - ih > 4 * step)
                r.bottom -= ih;
            break;
        }
    int nstag = imax(0, rect_h(&r) / (3 * step));
    if (pos) {
        int s = step * (c->nkids % (nstag + 1));
        *x = s;
        *y = s;
    }
    if (size) {
        *w = imax(rect_w(&r) - nstag * step, 4 * step);
        *h = imax(rect_h(&r) - nstag * step, 3 * step);
    }
}

static HWND mdi_create(MDICLIENT *c, const MDICREATESTRUCTA *mc)
{
    if (!mc || !mc->szClass)
        return NULL;
    DWORD style = mc->style;
    if (!(GetWindowLongA(c->self, GWL_STYLE) & MDIS_ALLCHILDSTYLES))
        style = (style & (WS_MINIMIZE | WS_MAXIMIZE | WS_HSCROLL | WS_VSCROLL | WS_DISABLED | WS_CLIPCHILDREN)) |
                WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_VISIBLE;
    style = (style | WS_CHILD | WS_CLIPSIBLINGS) & ~WS_POPUP;
    /* in maximised mode a new visible child starts maximised */
    if (c->active && IsZoomed(c->active) && (style & WS_VISIBLE) && !(style & WS_MINIMIZE))
        style |= WS_MAXIMIZE;
    int x = mc->x, y = mc->y, w = mc->cx, h = mc->cy;
    BOOL dpos = x == CW_USEDEFAULT, dsize = w == CW_USEDEFAULT;
    if (dpos || dsize)
        default_placement(c, &x, &y, &w, &h, dpos, dsize);
    UINT id = c->idfirst + c->nkids;
    HWND k = CreateWindowExA(WS_EX_MDICHILD, mc->szClass, mc->szTitle, style, x, y, w, h, c->self,
                             (HMENU)(UINT_PTR)id, mc->hOwner, (LPVOID)mc);
    if (!k)
        return NULL;
    if (!mdi_state(c->self))
        return k;
    kid_add(c, k);
    if (c->pending == k)
        c->pending = NULL;
    if (IsWindowVisible(k))
        activate(c, k, TRUE);
    menu_list(c);
    update_scroll(c);
    return k;
}

/* ------------------------------------------------------------------ "More Windows..." */
#define MORE_LIST 100

static INT_PTR CALLBACK more_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_INITDIALOG: {
        MDICLIENT *c = (MDICLIENT *)lp;
        SetWindowLongA(dlg, DWL_USER, lp);
        HWND lb = GetDlgItem(dlg, MORE_LIST);
        int sel = 0;
        for (int i = 0; i < c->nkids; i++) {
            char t[256];
            GetWindowTextA(c->kids[i], t, sizeof t);
            int at = (int)SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)t);
            if (at >= 0) {
                SendMessageA(lb, LB_SETITEMDATA, at, (LPARAM)c->kids[i]);
                if (c->kids[i] == c->active)
                    sel = at;
            }
        }
        SendMessageA(lb, LB_SETCURSEL, sel, 0);
        SetFocus(lb);
        return FALSE;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case MORE_LIST:
            if (HIWORD(wp) != LBN_DBLCLK)
                return FALSE;
            /* fall through */
        case IDOK: {
            HWND lb = GetDlgItem(dlg, MORE_LIST);
            int sel = (int)SendMessageA(lb, LB_GETCURSEL, 0, 0);
            LRESULT h = sel >= 0 ? SendMessageA(lb, LB_GETITEMDATA, sel, 0) : 0;
            EndDialog(dlg, h == LB_ERR ? 0 : h);
            return TRUE;
        }
        case IDCANCEL:
            EndDialog(dlg, 0);
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

static HWND more_windows(MDICLIENT *c)
{
    void *t = dlgtpl_begin(WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT | DS_CENTER | DS_3DLOOK, 0,
                           0, 0, 180, 110, "Select Window", 8, "MS Sans Serif");
    BOOL ok = t != NULL;
    if (ok)
        ok = dlgtpl_item(t, WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | WS_BORDER | LBS_NOTIFY |
                                LBS_NOINTEGRALHEIGHT | LBS_HASSTRINGS,
                         0, 7, 7, 166, 72, MORE_LIST, MAKEINTRESOURCEA(0x83), "");
    if (ok)
        ok = dlgtpl_item(t, WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_GROUP | BS_DEFPUSHBUTTON, 0, 69, 88, 50, 14, IDOK,
                         MAKEINTRESOURCEA(0x80), "OK");
    if (ok)
        ok = dlgtpl_item(t, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 123, 88, 50, 14, IDCANCEL,
                         MAKEINTRESOURCEA(0x80), "Cancel");
    const void *data = ok ? dlgtpl_data(t) : NULL;
    INT_PTR r = data ? DialogBoxIndirectParamA(user_inst, (LPCDLGTEMPLATEA)data, c->frame, more_proc, (LPARAM)c) : 0;
    dlgtpl_free(t);
    return r == -1 ? NULL : (HWND)r;
}

static void choose_child(MDICLIENT *c, HWND k)
{
    if (!k || kid_index(c, k) < 0)
        return;
    if (IsIconic(k))
        ShowWindow(k, SW_RESTORE);
    activate(c, k, TRUE);
}

/* ------------------------------------------------------------------ the client */
LRESULT WINAPI MDIClientWndProcA(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    MDICLIENT *c = mdi_state(h);
    switch (msg) {
    case WM_NCCREATE: {
        CREATESTRUCTA *cs = (CREATESTRUCTA *)lp;
        c = HeapAlloc(heap(), HEAP_ZERO_MEMORY, sizeof *c);
        if (!c)
            return FALSE;
        c->magic = MDI_MAGIC;
        c->self = h;
        c->frame = GetParent(h);
        CLIENTCREATESTRUCT *ccs = cs ? (CLIENTCREATESTRUCT *)cs->lpCreateParams : NULL;
        c->winmenu = ccs ? (HMENU)ccs->hWindowMenu : NULL;
        c->idfirst = ccs ? ccs->idFirstChild : 0xFF00;
        c->sbstyle = cs ? cs->style & (WS_HSCROLL | WS_VSCROLL) : 0;
        if (!SetPropA(h, MDI_PROP, (HANDLE)c)) {
            HeapFree(heap(), 0, c);
            return FALSE;
        }
        SetWindowLongA(h, 0, (LONG)(ULONG_PTR)c);
        return DefWindowProcA(h, msg, wp, lp);
    }
    case WM_CREATE:
        if (c)
            update_scroll(c);
        return 0;
    case WM_DESTROY:
        if (c) {
            c->dying = TRUE;
            if (c->maxed) {
                bar_remove(c);
                c->maxed = NULL;
            }
            menu_unlist(c);
        }
        return 0;
    case WM_NCDESTROY:
        if (c) {
            RemovePropA(h, MDI_PROP);
            SetWindowLongA(h, 0, 0);
            if (c->title)
                HeapFree(heap(), 0, c->title);
            if (c->kids)
                HeapFree(heap(), 0, c->kids);
            c->magic = 0;
            HeapFree(heap(), 0, c);
        }
        return DefWindowProcA(h, msg, wp, lp);
    }
    if (!c)
        return DefWindowProcA(h, msg, wp, lp);
    switch (msg) {
    case WM_MDICREATE:
        return (LRESULT)mdi_create(c, (const MDICREATESTRUCTA *)lp);
    case WM_MDIDESTROY: {
        HWND k = (HWND)wp;
        if (kid_index(c, k) < 0)
            return 0;
        child_gone(c, k);
        DestroyWindow(k);
        update_scroll(c);
        return 0;
    }
    case WM_MDIACTIVATE:
        activate(c, (HWND)wp, TRUE);
        return 0;
    case WM_MDINEXT: {
        HWND cur = wp ? (HWND)wp : c->active;
        HWND *list = kid_buffer(c);
        if (!list)
            return 0;
        int n = kids_zorder(c, list, c->nkids, -1, TRUE);
        int i = 0;
        while (i < n && list[i] != cur)
            i++;
        if (n && (n > 1 || i == n)) {
            if (i == n)
                i = 0;
            HWND next = lp ? list[(i - 1 + n) % n] : list[(i + 1) % n];
            if (next != cur) {
                activate(c, next, TRUE);
                if (!lp && cur && IsWindow(cur))
                    SetWindowPos(cur, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
        }
        HeapFree(heap(), 0, list);
        return 0;
    }
    case WM_MDIMAXIMIZE:
        if (kid_index(c, (HWND)wp) >= 0) {
            ShowWindow((HWND)wp, SW_SHOWMAXIMIZED);
            activate(c, (HWND)wp, FALSE);
        }
        return 0;
    case WM_MDIRESTORE:
        if (kid_index(c, (HWND)wp) >= 0)
            ShowWindow((HWND)wp, SW_RESTORE);
        return 0;
    case WM_MDIGETACTIVE:
        if (lp)
            *(BOOL *)lp = c->active && IsZoomed(c->active);
        return (LRESULT)c->active;
    case WM_MDITILE:
        tile(c, (UINT)wp);
        return TRUE;
    case WM_MDICASCADE:
        cascade(c, (UINT)wp);
        return TRUE;
    case WM_MDIICONARRANGE:
        arrange_icons(c);
        return 0;
    case WM_MDISETMENU: {
        HMENU old = GetMenu(c->frame);
        menu_unlist(c);
        if (wp && (HMENU)wp != old) {
            HWND mx = c->maxed;
            if (mx)
                bar_remove(c);
            SetMenu(c->frame, (HMENU)wp);
            if (mx)
                bar_insert(c, mx);
        }
        if (lp)
            c->winmenu = (HMENU)lp;
        menu_list(c);
        return (LRESULT)old;
    }
    case WM_MDIREFRESHMENU:
        menu_list(c);
        return (LRESULT)GetMenu(c->frame);
    case WM_SETFOCUS:
        if (c->active && IsWindow(c->active) && !IsIconic(c->active))
            SetFocus(c->active);
        return 0;
    case WM_NCACTIVATE:
        if (c->active && IsWindow(c->active))
            SendMessageA(c->active, WM_NCACTIVATE, wp, lp);
        return TRUE;
    case WM_SIZE:
        if (c->maxed && IsWindow(c->maxed)) {
            RECT r;
            max_rect(c, c->maxed, &r);
            SetWindowPos(c->maxed, NULL, r.left, r.top, rect_w(&r), rect_h(&r), SWP_NOZORDER | SWP_NOACTIVATE);
        }
        update_scroll(c);
        return DefWindowProcA(h, msg, wp, lp);
    case WM_PARENTNOTIFY:
        switch (LOWORD(wp)) {
        case WM_CREATE: {
            HWND k = (HWND)lp;
            if ((GetWindowLongA(k, GWL_EXSTYLE) & WS_EX_MDICHILD) && kid_index(c, k) < 0 && GetParent(k) == h) {
                /* adopted from CreateWindowEx(WS_EX_MDICHILD) */
                kid_add(c, k);
                c->pending = k;
                RECT r;
                GetWindowRect(k, &r);
                if (IsRectEmpty(&r)) {
                    int x = 0, y = 0, w = 0, hh = 0;
                    default_placement(c, &x, &y, &w, &hh, TRUE, TRUE);
                    SetWindowPos(k, NULL, x, y, w, hh, SWP_NOZORDER | SWP_NOACTIVATE);
                }
                menu_list(c);
            }
            break;
        }
        case WM_DESTROY:
            child_gone(c, (HWND)lp);
            update_scroll(c);
            break;
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN: {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            HWND k = ChildWindowFromPoint(h, pt);
            if (k && k != h && kid_index(c, k) >= 0 && k != c->active)
                activate(c, k, TRUE);
            break;
        }
        }
        return 0;
    case WM_ERASEBKGND:
        if (!GetClassLongA(h, GCL_HBRBACKGROUND)) {
            RECT r;
            GetClientRect(h, &r);
            FillRect((HDC)wp, &r, GetSysColorBrush(COLOR_APPWORKSPACE));
            return 1;
        }
        break;
    case WM_HSCROLL:
    case WM_VSCROLL:
        if (!lp)
            do_scroll(c, msg == WM_HSCROLL ? SB_HORZ : SB_VERT, wp);
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

/* ------------------------------------------------------------------ DefFrameProc */
static LRESULT frame_proc(HWND frame, HWND client, UINT msg, WPARAM wp, LPARAM lp, BOOL unicode)
{
    MDICLIENT *c = mdi_state(client);
    switch (msg) {
    case WM_COMMAND:
        if (c) {
            UINT id = LOWORD(wp);
            if (id >= c->idfirst && id < c->idfirst + MDI_LISTED && (int)(id - c->idfirst) < c->nkids) {
                choose_child(c, c->kids[id - c->idfirst]);
                return 0;
            }
            if (id == c->idfirst + MDI_LISTED && c->nkids > MDI_LISTED) {
                HWND k = more_windows(c);
                if ((c = mdi_state(client)))
                    choose_child(c, k);
                return 0;
            }
            /* the maximised child's system menu and buttons on the frame's bar */
            if (id >= 0xF000 && c->maxed && IsWindow(c->maxed)) {
                switch (id & 0xFFF0) {
                case SC_SIZE:
                case SC_MOVE:
                case SC_MINIMIZE:
                case SC_MAXIMIZE:
                case SC_RESTORE:
                case SC_CLOSE:
                case SC_NEXTWINDOW:
                case SC_PREVWINDOW:
                    return SendMessageA(c->maxed, WM_SYSCOMMAND, id, lp);
                }
            }
        }
        break;
    case WM_SYSCOMMAND:
        /* Alt+- : the active child's system menu */
        if (c && (wp & 0xFFF0) == SC_KEYMENU && LOWORD(lp) == '-' && c->active && IsWindow(c->active)) {
            SendMessageA(c->active, WM_SYSCOMMAND, wp, lp);
            return 0;
        }
        break;
    case WM_MENUCHAR:
        if (c && LOWORD(wp) == '-' && c->active && IsWindow(c->active)) {
            if (c->maxed && c->maxsys && GetMenu(frame) == c->barmenu)
                return MAKELRESULT(0, MNC_EXECUTE);     /* item 0: the child's system menu */
            PostMessageA(c->active, WM_SYSCOMMAND, SC_KEYMENU, '-');
            return MAKELRESULT(0, MNC_CLOSE);
        }
        break;
    case WM_SETTEXT:
        if (c && c->maxed) {
            /* the frame's own title changes; the child's part stays */
            const char *s = lp ? (const char *)lp : "";
            char *n = HeapAlloc(heap(), 0, lstrlenA(s) + 1);
            if (n) {
                lstrcpyA(n, s);
                if (c->title)
                    HeapFree(heap(), 0, c->title);
                c->title = n;
                frame_title(c);
                return TRUE;
            }
        }
        break;
    case WM_SETFOCUS:
        if (client && IsWindow(client))
            SetFocus(client);
        return 0;
    case WM_SIZE:
        if (client && IsWindow(client) && wp != SIZE_MINIMIZED) {
            RECT r;
            GetClientRect(frame, &r);
            MoveWindow(client, 0, 0, r.right, r.bottom, TRUE);
        }
        break;
    case WM_NCACTIVATE:
        if (client && IsWindow(client))
            SendMessageA(client, WM_NCACTIVATE, wp, lp);
        break;
    case WM_NEXTMENU:
        if (c && c->maxed && c->maxsys && lp) {
            MDINEXTMENU *nm = (MDINEXTMENU *)lp;
            if (wp == VK_LEFT && nm->hmenuIn == GetMenu(frame)) {
                nm->hmenuNext = c->maxsys;
                nm->hwndNext = c->maxed;
                return 0;
            }
        }
        break;
    }
    return unicode ? DefWindowProcW(frame, msg, wp, lp) : DefWindowProcA(frame, msg, wp, lp);
}

LRESULT WINAPI DefFrameProcA(HWND frame, HWND client, UINT msg, WPARAM wp, LPARAM lp)
{
    return frame_proc(frame, client, msg, wp, lp, FALSE);
}

LRESULT WINAPI DefFrameProcW(HWND frame, HWND client, UINT msg, WPARAM wp, LPARAM lp)
{
    MDICLIENT *c = msg == WM_SETTEXT ? mdi_state(client) : NULL;
    if (c && c->maxed) {
        char *a = NULL;
        if (lp) {
            int n = lstrlenW((LPCWSTR)lp);
            a = HeapAlloc(heap(), 0, n * 2 + 1);
            if (a)
                user_w2a_buf((LPCWSTR)lp, n, a, n * 2 + 1);
        }
        LRESULT r = frame_proc(frame, client, msg, wp, (LPARAM)(a ? a : ""), FALSE);
        if (a)
            HeapFree(heap(), 0, a);
        return r;
    }
    return frame_proc(frame, client, msg, wp, lp, TRUE);
}

/* ------------------------------------------------------------------ DefMDIChildProc */
static LRESULT child_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp, BOOL unicode)
{
    MDICLIENT *c = mdi_of_child(h);
    if (c && kid_index(c, h) < 0 && !(GetWindowLongA(h, GWL_EXSTYLE) & WS_EX_MDICHILD))
        c = NULL;
    LRESULT r;
#define DEF() (unicode ? DefWindowProcW(h, msg, wp, lp) : DefWindowProcA(h, msg, wp, lp))
    if (!c)
        return DEF();
    switch (msg) {
    case WM_SETTEXT:
        r = DEF();
        if ((c = mdi_of_child(h))) {
            if (c->maxed == h)
                frame_title(c);
            menu_list(c);
        }
        return r;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mmi = (MINMAXINFO *)lp;
        if (!mmi)
            break;
        RECT mr;
        max_rect(c, h, &mr);
        mmi->ptMaxSize.x = rect_w(&mr);
        mmi->ptMaxSize.y = rect_h(&mr);
        mmi->ptMaxPosition.x = mr.left;
        mmi->ptMaxPosition.y = mr.top;
        if (mmi->ptMaxTrackSize.x < mmi->ptMaxSize.x)
            mmi->ptMaxTrackSize.x = mmi->ptMaxSize.x;
        if (mmi->ptMaxTrackSize.y < mmi->ptMaxSize.y)
            mmi->ptMaxTrackSize.y = mmi->ptMaxSize.y;
        return 0;
    }
    case WM_SIZE:
        if (wp == SIZE_MAXIMIZED)
            set_maxed(c, h);
        else if (c->maxed == h)
            set_maxed(c, NULL);
        update_scroll(c);
        break;
    case WM_MOVE:
        update_scroll(c);
        break;
    case WM_CHILDACTIVATE:
        activate(c, h, TRUE);
        return 0;
    case WM_WINDOWPOSCHANGED: {
        const WINDOWPOS *p = (const WINDOWPOS *)lp;
        r = DEF();
        if (!(c = mdi_of_child(h)) || !p)
            return r;
        if (c->pending == h && (p->flags & SWP_SHOWWINDOW)) {
            c->pending = NULL;
            activate(c, h, TRUE);
        } else if (!(p->flags & SWP_NOACTIVATE) && IsWindowVisible(h) && c->active != h)
            activate(c, h, TRUE);   /* what WM_CHILDACTIVATE does on Windows */
        if (p->flags & SWP_SHOWWINDOW)
            menu_list(c);
        return r;
    }
    case WM_SETFOCUS:
    case WM_MOUSEACTIVATE:
    case WM_NCLBUTTONDOWN:
    case WM_NCRBUTTONDOWN:
        if (c->active != h && IsWindowVisible(h))
            activate(c, h, TRUE);
        break;
    case WM_PARENTNOTIFY:
        if ((LOWORD(wp) == WM_LBUTTONDOWN || LOWORD(wp) == WM_RBUTTONDOWN || LOWORD(wp) == WM_MBUTTONDOWN) &&
            c->active != h)
            activate(c, h, TRUE);
        break;
    case WM_CLOSE:
        SendMessageA(c->self, WM_MDIDESTROY, (WPARAM)h, 0);
        return 0;
    case WM_DESTROY:
    case WM_NCDESTROY:
        child_gone(c, h);
        break;
    case WM_SYSCOMMAND:
        switch (wp & 0xFFF0) {
        case SC_MOVE:
        case SC_SIZE:
            if (IsZoomed(h))
                return 0;
            break;
        case SC_NEXTWINDOW:
            SendMessageA(c->self, WM_MDINEXT, (WPARAM)h, 0);
            return 0;
        case SC_PREVWINDOW:
            SendMessageA(c->self, WM_MDINEXT, (WPARAM)h, 1);
            return 0;
        case SC_MAXIMIZE:
            SendMessageA(c->self, WM_MDIMAXIMIZE, (WPARAM)h, 0);
            return 0;
        case SC_RESTORE:
            SendMessageA(c->self, WM_MDIRESTORE, (WPARAM)h, 0);
            if (c->active != h)
                activate(c, h, TRUE);
            return 0;
        case SC_MINIMIZE:
            ShowWindow(h, SW_MINIMIZE);
            if (c->active == h && frame_active(c))
                SetFocus(c->self);
            return 0;
        case SC_KEYMENU:
            /* letters open the frame's menus; '-' is our own system menu */
            if (LOWORD(lp) != '-' && c->frame) {
                SendMessageA(frame_top(c), WM_SYSCOMMAND, wp, lp);
                return 0;
            }
            break;
        }
        break;
    case WM_MENUCHAR:
        PostMessageA(frame_top(c), WM_SYSCOMMAND, SC_KEYMENU, LOWORD(wp));
        return MAKELRESULT(0, MNC_CLOSE);
    case WM_NEXTMENU:
        if (lp) {
            MDINEXTMENU *nm = (MDINEXTMENU *)lp;
            nm->hmenuNext = GetMenu(frame_top(c));
            nm->hwndNext = frame_top(c);
            return 0;
        }
        break;
    }
    return DEF();
#undef DEF
}

LRESULT WINAPI DefMDIChildProcA(HWND h, UINT msg, WPARAM wp, LPARAM lp) { return child_proc(h, msg, wp, lp, FALSE); }
LRESULT WINAPI DefMDIChildProcW(HWND h, UINT msg, WPARAM wp, LPARAM lp) { return child_proc(h, msg, wp, lp, TRUE); }

/* ------------------------------------------------------------------ helpers */
HWND WINAPI CreateMDIWindowA(LPCSTR cls, LPCSTR title, DWORD style, int x, int y, int cx, int cy, HWND client,
                             HINSTANCE inst, LPARAM lp)
{
    MDICREATESTRUCTA mc;
    mc.szClass = cls;
    mc.szTitle = title;
    mc.hOwner = inst ? inst : GetModuleHandleA(NULL);
    mc.x = x;
    mc.y = y;
    mc.cx = cx;
    mc.cy = cy;
    mc.style = style;
    mc.lParam = lp;
    return (HWND)SendMessageA(client, WM_MDICREATE, 0, (LPARAM)&mc);
}

HWND WINAPI CreateMDIWindowW(LPCWSTR cls, LPCWSTR title, DWORD style, int x, int y, int cx, int cy, HWND client,
                             HINSTANCE inst, LPARAM lp)
{
    MDICREATESTRUCTW mc;
    mc.szClass = cls;
    mc.szTitle = title;
    mc.hOwner = inst ? inst : GetModuleHandleA(NULL);
    mc.x = x;
    mc.y = y;
    mc.cx = cx;
    mc.cy = cy;
    mc.style = style;
    mc.lParam = lp;
    return (HWND)SendMessageW(client, WM_MDICREATE, 0, (LPARAM)&mc);
}

BOOL WINAPI TranslateMDISysAccel(HWND client, LPMSG m)
{
    if (!m || (m->message != WM_KEYDOWN && m->message != WM_SYSKEYDOWN))
        return FALSE;
    MDICLIENT *c = mdi_state(client);
    if (!c || !c->active || !IsWindow(c->active) || !IsWindowEnabled(c->active))
        return FALSE;
    BOOL ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0, alt = GetKeyState(VK_MENU) < 0;
    WPARAM cmd = 0;
    LPARAM arg = 0;
    if (m->message == WM_KEYDOWN && ctrl && !alt) {
        switch (m->wParam) {
        case VK_F4:
            cmd = SC_CLOSE;
            break;
        case VK_F6:
        case VK_TAB:
            cmd = shift ? SC_PREVWINDOW : SC_NEXTWINDOW;
            break;
        }
    } else if (m->message == WM_SYSKEYDOWN && alt && !ctrl && (m->wParam == VK_SUBTRACT || m->wParam == 0xBD)) {
        cmd = SC_KEYMENU;
        arg = '-';
    }
    if (!cmd)
        return FALSE;
    SendMessageA(c->active, WM_SYSCOMMAND, cmd, arg);
    return TRUE;
}
