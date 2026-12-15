/* Windows: the handle table, the window tree, creation and destruction,
 * window words and longs, text, properties and enumeration. */
#include "user.h"

WND **wnd_table;
static int wnd_next;
HWND desktop_hwnd;
WND *desktop_wnd;
static WND *message_root;       /* parent of HWND_MESSAGE windows: never visible */
static int cascade_step;

ATOM user_register_system_class(const char *name, UINT style, WNDPROC proc, int cbwnd, HCURSOR cur, HBRUSH bg);
void class_process_cleanup(DWORD pid);
HMENU menu_load_for_class(HINSTANCE inst, const char *name);
void menu_set_owner(HMENU m, HWND h);
void dce_window_destroyed(WND *w);
void focus_window_destroyed(WND *w);
void scroll_free(WND *w);
void win_activate_other(HWND h);

/* ------------------------------------------------------------------ handles */
WND *wnd_get(HWND h)
{
    u32 v = (u32)h;
    if ((v >> 16) == 0xFFFF)
        v &= 0xFFFF;
    if (v < HWND_BASE || (v & 3) || !wnd_table)
        return NULL;
    u32 i = (v - HWND_BASE) >> 2;
    if (i >= MAX_WINDOWS)
        return NULL;
    WND *w = wnd_table[i];
    if (!w || w->magic != WND_MAGIC || (w->flags & WF_DESTROYED))
        return NULL;
    return w;
}

WND *wnd_get_valid(HWND h)
{
    WND *w = wnd_get(h);
    if (!w)
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
    return w;
}

/* windows per process, kept as the table changes so the quota check costs
 * nothing per CreateWindow (a scan of the whole table under the USER lock,
 * 2500 times, starved every other program of that lock) */
static struct { DWORD pid; int n; } wcount[256];
static void wcount_add(DWORD pid, int d)
{
    if (!pid)
        return;
    int freeslot = -1;
    for (int i = 0; i < 256; i++) {
        if (wcount[i].n && wcount[i].pid == pid) {
            wcount[i].n += d;
            return;
        }
        if (freeslot < 0 && !wcount[i].n)
            freeslot = i;
    }
    if (d > 0 && freeslot >= 0) {
        wcount[freeslot].pid = pid;
        wcount[freeslot].n = d;
    }
}
static int wcount_get(DWORD pid)
{
    for (int i = 0; i < 256; i++)
        if (wcount[i].n && wcount[i].pid == pid)
            return wcount[i].n;
    return 0;
}

static HWND wnd_alloc(WND *w)
{
    for (int k = 0; k < MAX_WINDOWS; k++) {
        int i = (wnd_next + k) % MAX_WINDOWS;
        if (!wnd_table[i]) {
            wnd_table[i] = w;
            wnd_next = i + 1;
            wcount_add(w->pid, 1);
            return (HWND)(ULONG_PTR)(HWND_BASE + i * 4);
        }
    }
    return NULL;
}

/* one process may own at most USER_PROC_MAX of the system's MAX_WINDOWS
 * windows: a program that creates windows in a loop runs out of its own
 * quota and the desktop can still open menus, dialogs and tooltips */
#define USER_PROC_MAX 2500
static int wnd_count_pid(DWORD pid)
{
    int n = 0;
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (wnd_table[i] && wnd_table[i]->pid == pid)
            n++;
    return n;
}

int WINAPI InfUserWindowCount(DWORD pid)
{
    LOCK();
    int n = 0;
    if (wnd_table)
        for (int i = 0; i < MAX_WINDOWS; i++)
            if (wnd_table[i] && (!pid || wnd_table[i]->pid == pid))
                n++;
    UNLOCK();
    return n;
}

static void wnd_free_slot(HWND h)
{
    u32 i = ((u32)h - HWND_BASE) >> 2;
    if (i < MAX_WINDOWS) {
        if (wnd_table[i])
            wcount_add(wnd_table[i]->pid, -1);
        wnd_table[i] = NULL;
    }
}

WND *wnd_desktop(void) { return desktop_wnd; }

/* ------------------------------------------------------------------ tree */
WND *wnd_top_level(WND *w)
{
    while (w && w->parent && w->parent != desktop_wnd && w->parent != message_root)
        w = w->parent;
    return w;
}

BOOL wnd_is_visible(WND *w)
{
    for (; w; w = w->parent) {
        if (!(w->style & WS_VISIBLE))
            return FALSE;
        if (w == desktop_wnd)
            return TRUE;
        if (w == message_root)
            return FALSE;
    }
    return TRUE;
}

BOOL wnd_is_child(WND *parent, WND *w)
{
    for (w = w ? w->parent : NULL; w; w = w->parent)
        if (w == parent)
            return TRUE;
    return FALSE;
}

void wnd_unlink(WND *w)
{
    WND *p = w->parent;
    if (!p)
        return;
    if (w->prev)
        w->prev->next = w->next;
    else if (p->child == w)
        p->child = w->next;
    if (w->next)
        w->next->prev = w->prev;
    w->next = w->prev = NULL;
}

/* after: NULL = topmost position, (WND*)1 = bottom, else insert below 'after' */
void wnd_link(WND *w, WND *parent, WND *after)
{
    w->parent = parent;
    w->next = w->prev = NULL;
    if (!parent)
        return;
    if (after == (WND *)1) {
        WND *last = parent->child;
        if (!last) {
            parent->child = w;
            return;
        }
        while (last->next)
            last = last->next;
        last->next = w;
        w->prev = last;
        return;
    }
    if (!after || after->parent != parent) {
        w->next = parent->child;
        if (parent->child)
            parent->child->prev = w;
        parent->child = w;
        return;
    }
    w->next = after->next;
    w->prev = after;
    if (after->next)
        after->next->prev = w;
    after->next = w;
}

void wnd_screen_rect(WND *w, RECT *r)
{
    *r = w->rw;
    for (WND *p = w->parent; p && p != desktop_wnd; p = p->parent)
        OffsetRect(r, p->rc.left, p->rc.top);
}

POINT wnd_client_origin(WND *w)
{
    POINT pt = { w->rc.left, w->rc.top };
    if (w == desktop_wnd) {
        pt.x = pt.y = 0;
        return pt;
    }
    for (WND *p = w->parent; p && p != desktop_wnd; p = p->parent) {
        pt.x += p->rc.left;
        pt.y += p->rc.top;
    }
    return pt;
}

void wnd_client_screen(WND *w, RECT *r)
{
    POINT o = wnd_client_origin(w);
    SetRect(r, o.x, o.y, o.x + rect_w(&w->rc), o.y + rect_h(&w->rc));
}

BOOL wnd_owned_by_thread(WND *w) { return w && w->tid == GetCurrentThreadId(); }

/* ------------------------------------------------------------------ the desktop */
void win_init_desktop(void)
{
    LOCK();
    if (!wnd_table)
        wnd_table = InfSharedZalloc(MAX_WINDOWS * sizeof(WND *));
    ATOM a = user_register_system_class("#32769", CS_DBLCLKS, DesktopWndProc, 0, LoadCursorA(NULL, (LPCSTR)IDC_ARROW),
                                        (HBRUSH)(COLOR_BACKGROUND + 1));
    WND *w = InfSharedZalloc(sizeof(WND));
    w->magic = WND_MAGIC;
    w->cls = class_find_atom(a, 0);
    w->cls->refs++;
    w->style = WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
    SetRect(&w->rw, 0, 0, sys_metrics[SM_CXSCREEN], sys_metrics[SM_CYSCREEN]);
    w->rc = w->rw;
    w->proc = DesktopWndProc;
    w->inst = user_inst;
    w->text = user_strdup("");
    w->self = wnd_alloc(w);
    w->flags = WF_CREATED | WF_MAPPED | WF_SENTSIZE;
    desktop_wnd = w;
    desktop_hwnd = w->self;

    /* HWND_MESSAGE parent */
    WND *m = InfSharedZalloc(sizeof(WND));
    m->magic = WND_MAGIC;
    m->cls = w->cls;
    m->cls->refs++;
    m->style = WS_POPUP;
    m->proc = DefWindowProcA;
    m->text = user_strdup("");
    m->self = wnd_alloc(m);
    m->flags = WF_CREATED;
    message_root = m;
    UNLOCK();
}

HWND WINAPI GetDesktopWindow(void) { return desktop_hwnd; }

/* ------------------------------------------------------------------ creation */
static void default_position(CREATESTRUCTA *cs, BOOL overlapped)
{
    RECT wa;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0);
    if (cs->x == CW_USEDEFAULT || cs->x == (int)0x80000000) {
        if (overlapped) {
            int step = sys_metrics[SM_CYCAPTION] + sys_metrics[SM_CYFRAME];
            int n = cascade_step++ % 8;
            cs->x = wa.left + n * step;
            cs->y = wa.top + n * step;
        } else {
            cs->x = cs->y = 0;
        }
    }
    if (cs->cx == CW_USEDEFAULT || cs->cx == (int)0x80000000) {
        if (overlapped) {
            cs->cx = rect_w(&wa) * 3 / 4;
            cs->cy = rect_h(&wa) * 3 / 4;
            if (cs->x + cs->cx > wa.right)
                cs->x = imax(wa.left, wa.right - cs->cx);
            if (cs->y + cs->cy > wa.bottom)
                cs->y = imax(wa.top, wa.bottom - cs->cy);
        } else {
            cs->cx = cs->cy = 0;
        }
    }
}

void win_minmax_info(WND *w, MINMAXINFO *mmi)
{
    RECT wa;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0);
    int bx, by;
    nc_border_size(w, &bx, &by);
    if (w->parent && w->parent != desktop_wnd && (w->style & WS_CHILD)) {
        RECT pc = w->parent->rc;
        SetRect(&wa, 0, 0, rect_w(&pc), rect_h(&pc));
    }
    mmi->ptReserved.x = mmi->ptReserved.y = 0;
    mmi->ptMaxSize.x = rect_w(&wa) + 2 * bx;
    mmi->ptMaxSize.y = rect_h(&wa) + 2 * by;
    mmi->ptMaxPosition.x = wa.left - bx;
    mmi->ptMaxPosition.y = wa.top - by;
    if (!(w->style & WS_THICKFRAME) && !(w->style & WS_CAPTION)) {
        mmi->ptMaxSize.x = sys_metrics[SM_CXSCREEN];
        mmi->ptMaxSize.y = sys_metrics[SM_CYSCREEN];
        mmi->ptMaxPosition.x = mmi->ptMaxPosition.y = 0;
    }
    mmi->ptMinTrackSize.x = (w->style & WS_CAPTION) == WS_CAPTION ? sys_metrics[SM_CXMINTRACK] : 1;
    mmi->ptMinTrackSize.y = (w->style & WS_CAPTION) == WS_CAPTION ? sys_metrics[SM_CYMINTRACK] : 1;
    mmi->ptMaxTrackSize.x = sys_metrics[SM_CXMAXTRACK];
    mmi->ptMaxTrackSize.y = sys_metrics[SM_CYMAXTRACK];
}

static void fix_styles(DWORD *style, DWORD *ex, BOOL child)
{
    if (!child) {
        *style |= WS_CLIPSIBLINGS;
        if (!(*style & WS_POPUP))
            *style |= WS_CAPTION;
    }
    if ((*ex & WS_EX_DLGMODALFRAME) || ((*style & WS_THICKFRAME) || ((*style & WS_CAPTION) == WS_CAPTION && !child)) ||
        ((*style & WS_DLGFRAME) && !(*style & WS_BORDER) && !child))
        *ex |= WS_EX_WINDOWEDGE;
    else if (child && !(*style & WS_DLGFRAME) && !(*style & WS_THICKFRAME) && !(*ex & WS_EX_DLGMODALFRAME))
        *ex &= ~WS_EX_WINDOWEDGE;
}

/* shared-heap copy of a CREATESTRUCT for the window procedure */
static HWND create_window(CREATESTRUCTA *cs, const char *clsname, BOOL unicode, LPCWSTR wtitle, LPCWSTR wclass)
{
    DWORD pid = GetCurrentProcessId(), tid = GetCurrentThreadId();
    QUEUE *q = queue_current();
    if (!q) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    LOCK();
    CLS *cls = NULL;
    if (is_intresource(clsname))
        cls = class_find_atom((ATOM)(ULONG_PTR)clsname, pid);
    else
        cls = class_find(clsname, cs->hInstance, pid);
    if (!cls) {
        UNLOCK();
        user_log("CreateWindow: class '%s' not registered", is_intresource(clsname) ? "#atom" : clsname);
        SetLastError(ERROR_CANNOT_FIND_WND_CLASS);
        return NULL;
    }
    WND *parent = NULL, *owner = NULL;
    HWND hparent = cs->hwndParent;
    BOOL child = (cs->style & WS_CHILD) != 0;
    if (hparent == HWND_MESSAGE) {
        parent = message_root;
        child = FALSE;
    } else if (hparent && hparent != desktop_hwnd) {
        WND *p = wnd_get(hparent);
        if (!p) {
            UNLOCK();
            SetLastError(ERROR_INVALID_WINDOW_HANDLE);
            return NULL;
        }
        if (child)
            parent = p;
        else {
            parent = desktop_wnd;
            owner = wnd_top_level(p);
        }
    } else {
        if (child) {
            UNLOCK();
            SetLastError(ERROR_TLW_WITH_WSCHILD);
            return NULL;
        }
        parent = desktop_wnd;
    }
    DWORD style = cs->style, ex = cs->dwExStyle;
    fix_styles(&style, &ex, child);
    BOOL overlapped = !child && !(style & WS_POPUP);
    default_position(cs, overlapped);
    if (cs->cx < 0)
        cs->cx = 0;
    if (cs->cy < 0)
        cs->cy = 0;

    if (pid && wcount_get(pid) >= USER_PROC_MAX && wnd_count_pid(pid) >= USER_PROC_MAX) {
        UNLOCK();
        static DWORD last;
        if (GetTickCount() - last > 1000) {
            last = GetTickCount();
            user_log("CreateWindow: the process has %d windows, its quota", USER_PROC_MAX);
        }
        SetLastError(1158);     /* ERROR_NO_MORE_USER_HANDLES */
        return NULL;
    }
    WND *w = InfSharedZalloc(sizeof(WND) + cls->cbwnd);
    if (!w) {
        UNLOCK();
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    w->magic = WND_MAGIC;
    w->cls = cls;
    cls->refs++;
    w->style = style & ~WS_VISIBLE;
    w->exstyle = ex;
    w->owner = owner;
    w->proc = cls->proc;
    w->unicode = cls->unicode;
    w->inst = cs->hInstance;
    w->tid = tid;
    w->pid = pid;
    w->q = q;
    w->nextra = cls->cbwnd;
    w->id = (UINT_PTR)cs->hMenu;
    w->text = user_strdup("");
    SetRect(&w->rw, cs->x, cs->y, cs->x + cs->cx, cs->y + cs->cy);
    w->rc = w->rw;
    w->normal = w->rw;
    w->minpos.x = w->minpos.y = -1;
    w->maxpos.x = w->maxpos.y = -1;
    HWND h = wnd_alloc(w);
    if (!h) {
        cls->refs--;
        InfSharedFree(w->text);
        InfSharedFree(w);
        UNLOCK();
        user_log("CreateWindow: window table full");
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    w->self = h;
    if (!child) {
        /* above the owner, below topmost windows unless topmost itself */
        WND *after = NULL;
        if (!(ex & WS_EX_TOPMOST))
            for (WND *s = parent->child; s && (s->exstyle & WS_EX_TOPMOST); s = s->next)
                after = s;
        wnd_link(w, parent, after);
    } else {
        wnd_link(w, parent, (WND *)1);
    }
    if (cls->style & CS_OWNDC)
        w->owndc = NULL;   /* made on first GetDC */
    UNLOCK();

    /* menu from the class */
    if (!child && !cs->hMenu && cls->menuname) {
        HMENU m = menu_load_for_class(cs->hInstance ? cs->hInstance : cls->inst, cls->menuname);
        LOCK();
        if ((w = wnd_get(h)))
            w->id = (UINT_PTR)m;
        UNLOCK();
    }
    if (!child && (HMENU)w->id)
        menu_set_owner((HMENU)w->id, h);

    /* CBT hook may veto */
    if (hook_present(WH_CBT)) {
        CBT_CREATEWNDA cbt;
        cbt.lpcs = cs;
        cbt.hwndInsertAfter = HWND_TOP;
        if (hook_call(WH_CBT, HCBT_CREATEWND, (WPARAM)h, (LPARAM)&cbt)) {
            DestroyWindow(h);
            return NULL;
        }
    }

    /* size limits */
    if ((style & WS_THICKFRAME) || !(style & (WS_POPUP | WS_CHILD))) {
        MINMAXINFO mmi;
        LOCK();
        w = wnd_get(h);
        if (w)
            win_minmax_info(w, &mmi);
        UNLOCK();
        if (w) {
            SendMessageA(h, WM_GETMINMAXINFO, 0, (LPARAM)&mmi);
            if (cs->cx > mmi.ptMaxTrackSize.x)
                cs->cx = mmi.ptMaxTrackSize.x;
            if (cs->cy > mmi.ptMaxTrackSize.y)
                cs->cy = mmi.ptMaxTrackSize.y;
            if (cs->cx < mmi.ptMinTrackSize.x)
                cs->cx = mmi.ptMinTrackSize.x;
            if (cs->cy < mmi.ptMinTrackSize.y)
                cs->cy = mmi.ptMinTrackSize.y;
            if (cs->cx < 0)
                cs->cx = 0;
            if (cs->cy < 0)
                cs->cy = 0;
            LOCK();
            if ((w = wnd_get(h))) {
                SetRect(&w->rw, cs->x, cs->y, cs->x + cs->cx, cs->y + cs->cy);
                w->rc = w->rw;
                w->normal = w->rw;
            }
            UNLOCK();
        }
    }

    /* WM_NCCREATE / WM_NCCALCSIZE / WM_CREATE */
    CREATESTRUCTA csa = *cs;
    csa.style = style;
    csa.dwExStyle = ex;
    CREATESTRUCTW csw;
    LPARAM lp = (LPARAM)&csa;
    if (unicode) {
        memcpy(&csw, &csa, sizeof csw);
        csw.lpszName = wtitle;
        csw.lpszClass = wclass;
        lp = (LPARAM)&csw;
    }
    LRESULT r = unicode ? SendMessageW(h, WM_NCCREATE, 0, lp) : SendMessageA(h, WM_NCCREATE, 0, lp);
    if (!r || !IsWindow(h)) {
        user_log("CreateWindow: WM_NCCREATE refused");
        if (IsWindow(h))
            DestroyWindow(h);
        return NULL;
    }
    /* the title might not have been set by DefWindowProc (the app handled WM_NCCREATE) */
    LOCK();
    w = wnd_get(h);
    if (w && cs->lpszName && !w->text[0] && !is_intresource(cs->lpszName) &&
        !(w->cls->atom == user_find_atom("Static") && (w->style & SS_TYPEMASK) == SS_ICON)) {
        InfSharedFree(w->text);
        w->text = user_strdup(cs->lpszName);
    }
    RECT rw = w ? w->rw : (RECT){ 0 };
    UNLOCK();
    if (!w)
        return NULL;
    NCCALCSIZE_PARAMS ncp;
    memset(&ncp, 0, sizeof ncp);
    ncp.rgrc[0] = rw;
    SendMessageA(h, WM_NCCALCSIZE, FALSE, (LPARAM)&ncp.rgrc[0]);
    LOCK();
    if ((w = wnd_get(h))) {
        RECT c = ncp.rgrc[0];
        if (c.right < c.left)
            c.right = c.left;
        if (c.bottom < c.top)
            c.bottom = c.top;
        w->rc = c;
    }
    UNLOCK();
    r = unicode ? SendMessageW(h, WM_CREATE, 0, lp) : SendMessageA(h, WM_CREATE, 0, lp);
    if (r == -1 || !IsWindow(h)) {
        user_log("CreateWindow: WM_CREATE failed");
        if (IsWindow(h))
            DestroyWindow(h);
        return NULL;
    }
    LOCK();
    if ((w = wnd_get(h)))
        w->flags |= WF_CREATED;
    RECT rc = w ? w->rc : (RECT){ 0 };
    UNLOCK();
    if (!w)
        return NULL;

    /* first size and position */
    SendMessageA(h, WM_SIZE, SIZE_RESTORED, MAKELPARAM(rect_w(&rc), rect_h(&rc)));
    SendMessageA(h, WM_MOVE, 0, MAKELPARAM(rc.left, rc.top));
    LOCK();
    if ((w = wnd_get(h)))
        w->flags |= WF_SENTSIZE;
    UNLOCK();

    if (child && !(ex & WS_EX_NOPARENTNOTIFY)) {
        HWND p = hparent;
        HWND c = h;
        while (p && p != desktop_hwnd) {
            SendMessageA(p, WM_PARENTNOTIFY, MAKEWPARAM(WM_CREATE, (WORD)(UINT_PTR)cs->hMenu), (LPARAM)c);
            if (!(GetWindowLongA(p, GWL_STYLE) & WS_CHILD) || (GetWindowLongA(p, GWL_EXSTYLE) & WS_EX_NOPARENTNOTIFY))
                break;
            c = p;
            p = GetParent(p);
        }
    }
    if (!IsWindow(h))
        return NULL;

    if (style & WS_VISIBLE) {
        int cmd = SW_SHOW;
        if (style & WS_MINIMIZE)
            cmd = SW_SHOWMINIMIZED;
        else if (style & WS_MAXIMIZE)
            cmd = SW_SHOWMAXIMIZED;
        ShowWindow(h, cmd);
    } else if (style & (WS_MINIMIZE | WS_MAXIMIZE)) {
        LOCK();
        if ((w = wnd_get(h)))
            w->style |= style & (WS_MINIMIZE | WS_MAXIMIZE);
        UNLOCK();
    }
    if (!child && !owner && shell_hwnd && h != shell_hwnd)
        PostMessageA(shell_hwnd, WM_INF_SHELLHOOK, HSHELL_WINDOWCREATED, (LPARAM)h);
    return h;
}

HWND WINAPI CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR title, DWORD style, int x, int y, int cx, int cy, HWND parent,
                            HMENU menu, HINSTANCE inst, LPVOID param)
{
    CREATESTRUCTA cs;
    cs.lpCreateParams = param;
    cs.hInstance = inst ? inst : GetModuleHandleA(NULL);
    cs.hMenu = menu;
    cs.hwndParent = parent;
    cs.cy = cy;
    cs.cx = cx;
    cs.y = y;
    cs.x = x;
    cs.style = style;
    cs.lpszName = title;
    cs.lpszClass = cls;
    cs.dwExStyle = ex;
    if (!cls) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    /* a child without WS_CHILD that names a parent and has a menu id */
    return create_window(&cs, cls, FALSE, NULL, NULL);
}

HWND WINAPI CreateWindowExW(DWORD ex, LPCWSTR cls, LPCWSTR title, DWORD style, int x, int y, int cx, int cy,
                            HWND parent, HMENU menu, HINSTANCE inst, LPVOID param)
{
    char cname[256], *t = NULL;
    const char *c = (const char *)cls;
    if (!cls) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    if (!is_intresource((LPCSTR)cls)) {
        user_w2a_buf(cls, -1, cname, sizeof cname);
        c = cname;
    }
    if (title && !is_intresource((LPCSTR)title)) {
        int n = lstrlenW(title);
        t = HeapAlloc(GetProcessHeap(), 0, n * 2 + 1);
        if (t)
            user_w2a_buf(title, n, t, n * 2 + 1);
    }
    CREATESTRUCTA cs;
    cs.lpCreateParams = param;
    cs.hInstance = inst ? inst : GetModuleHandleA(NULL);
    cs.hMenu = menu;
    cs.hwndParent = parent;
    cs.cy = cy;
    cs.cx = cx;
    cs.y = y;
    cs.x = x;
    cs.style = style;
    cs.lpszName = t ? t : (LPCSTR)title;
    cs.lpszClass = c;
    cs.dwExStyle = ex;
    HWND h = create_window(&cs, c, TRUE, title, cls);
    if (t)
        HeapFree(GetProcessHeap(), 0, t);
    return h;
}


/* ------------------------------------------------------------------ destruction */
static void send_destroy(HWND h)
{
    /* WM_DESTROY goes to the window first, then to its children */
    if (GetCaretBlinkTime() && 0)
        ;
    SendMessageA(h, WM_DESTROY, 0, 0);
    HWND kids[256];
    int n = 0;
    LOCK();
    WND *w = wnd_get(h);
    if (w)
        for (WND *c = w->child; c && n < 256; c = c->next)
            kids[n++] = c->self;
    UNLOCK();
    for (int i = 0; i < n; i++)
        if (IsWindow(kids[i]))
            send_destroy(kids[i]);
}

static void free_window(WND *w, BOOL call_ncdestroy)
{
    /* children first */
    while (w->child)
        free_window(w->child, call_ncdestroy);
    HWND h = w->self;
    if (call_ncdestroy && w->tid == GetCurrentThreadId()) {
        UNLOCK();
        SendMessageA(h, WM_NCDESTROY, 0, 0);
        LOCK();
        if (wnd_get(h) != w)
            return;
    }
    w->flags |= WF_DESTROYED;
    timer_kill_window(h);
    focus_window_destroyed(w);
    dce_window_destroyed(w);
    if (!(w->style & WS_CHILD) && w->id && menu_is_valid((HMENU)w->id))
        menu_destroy_tree((HMENU)w->id);
    if (w->sysmenu && menu_is_valid(w->sysmenu))
        menu_destroy_tree(w->sysmenu);
    /* owned windows lose their owner */
    for (int i = 0; i < MAX_WINDOWS; i++) {
        WND *o = wnd_table[i];
        if (o && o->owner == w)
            o->owner = NULL;
    }
    wnd_unlink(w);
    if (w->update)
        InfRgnFree(w->update);
    if (w->wrgn)
        InfRgnFree(w->wrgn);
    for (PROP *p = w->props, *n; p; p = n) {
        n = p->next;
        if (p->name)
            InfSharedFree(p->name);
        InfSharedFree(p);
    }
    scroll_free(w);
    InfSharedFree(w->text);
    w->cls->refs--;
    w->magic = 0;
    wnd_free_slot(h);
    InfSharedFree(w);
}

BOOL WINAPI DestroyWindow(HWND h)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    if (!w || w == desktop_wnd || w == message_root) {
        UNLOCK();
        if (w)
            SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    if (w->tid != GetCurrentThreadId()) {
        UNLOCK();
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    if (w->flags & WF_DESTROYING) {
        UNLOCK();
        return TRUE;
    }
    w->flags |= WF_DESTROYING;
    BOOL child = (w->style & WS_CHILD) != 0;
    BOOL toplevel_unowned = !child && !w->owner && w->parent == desktop_wnd;
    UNLOCK();

    if (hook_present(WH_CBT) && hook_call(WH_CBT, HCBT_DESTROYWND, (WPARAM)h, 0)) {
        LOCK();
        if ((w = wnd_get(h)))
            w->flags &= ~WF_DESTROYING;
        UNLOCK();
        return FALSE;
    }
    if (child && !(GetWindowLongA(h, GWL_EXSTYLE) & WS_EX_NOPARENTNOTIFY)) {
        HWND p = GetParent(h);
        if (p)
            SendMessageA(p, WM_PARENTNOTIFY, MAKEWPARAM(WM_DESTROY, GetWindowLongA(h, GWL_ID)), (LPARAM)h);
    }
    if (!IsWindow(h))
        return TRUE;

    /* hide it (repaints what was under it; activation moves on) */
    if (IsWindowVisible(h))
        SetWindowPos(h, 0, 0, 0, 0, 0,
                     SWP_HIDEWINDOW | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE |
                         (child ? 0 : 0));
    if (!IsWindow(h))
        return TRUE;

    /* owned popups of this thread go first */
    if (!child) {
        for (;;) {
            HWND victim = NULL;
            LOCK();
            w = wnd_get(h);
            for (int i = 0; w && i < MAX_WINDOWS; i++) {
                WND *o = wnd_table[i];
                if (o && o->owner == w && !(o->flags & (WF_DESTROYING | WF_DESTROYED))) {
                    if (o->tid == GetCurrentThreadId()) {
                        victim = o->self;
                        break;
                    }
                    o->owner = NULL;
                }
            }
            UNLOCK();
            if (!victim)
                break;
            DestroyWindow(victim);
        }
    }
    /* activation leaves it */
    LOCK();
    QUEUE *q = queue_current();
    BOOL was_active = q && q->active == h;
    UNLOCK();
    if (was_active)
        win_activate_other(h);

    send_destroy(h);
    LOCK();
    w = wnd_get(h);
    if (w) {
        w->flags |= WF_DESTROYING;
        free_window(w, TRUE);
        win_bump_vis();
    }
    UNLOCK();
    if (toplevel_unowned && shell_hwnd && h != shell_hwnd)
        PostMessageA(shell_hwnd, WM_INF_SHELLHOOK, HSHELL_WINDOWDESTROYED, (LPARAM)h);
    return TRUE;
}

/* a thread or process that can no longer run its window procedures: its
 * windows are removed without messages (the reaper, abnormal exits) */
static void destroy_silently(BOOL (*match)(WND *, DWORD), DWORD key)
{
    LOCK();
    for (;;) {
        WND *victim = NULL;
        for (int i = 0; i < MAX_WINDOWS; i++) {
            WND *w = wnd_table[i];
            if (w && w != desktop_wnd && w != message_root && match(w, key) &&
                !(w->parent && w->parent != desktop_wnd && w->parent != message_root && match(w->parent, key))) {
                victim = w;
                break;
            }
        }
        if (!victim)
            break;
        RGN *r = NULL;
        if (wnd_is_visible(victim)) {
            RECT sr;
            wnd_screen_rect(victim, &sr);
            r = InfRgnNewRect(sr.left, sr.top, sr.right, sr.bottom);
        }
        HWND h = victim->self;
        BOOL top = victim->parent == desktop_wnd && !victim->owner && !(victim->style & WS_CHILD);
        free_window(victim, FALSE);
        win_bump_vis();
        if (r) {
            win_invalidate_screen(r);
            InfRgnFree(r);
        }
        if (top && shell_hwnd)
            queue_post(wnd_get(shell_hwnd) ? wnd_get(shell_hwnd)->q : NULL, shell_hwnd, WM_INF_SHELLHOOK,
                       HSHELL_WINDOWDESTROYED, (LPARAM)h);
    }
    UNLOCK();
}

static BOOL match_tid(WND *w, DWORD tid) { return w->tid == tid; }
static BOOL match_pid(WND *w, DWORD pid) { return w->pid == pid; }

void wnd_destroy_thread_windows(DWORD tid) { destroy_silently(match_tid, tid); }
void wnd_destroy_process_windows(DWORD pid) { destroy_silently(match_pid, pid); }

/* orderly exit: real DestroyWindow calls while the thread can still run them */
static void destroy_own_windows(DWORD tid)
{
    for (int guard = 0; guard < MAX_WINDOWS; guard++) {
        HWND h = NULL;
        LOCK();
        for (int i = 0; i < MAX_WINDOWS; i++) {
            WND *w = wnd_table[i];
            if (w && w->tid == tid && w != desktop_wnd && w != message_root &&
                (w->parent == desktop_wnd || w->parent == message_root || w->parent->tid != tid) &&
                !(w->flags & WF_DESTROYING)) {
                h = w->self;
                break;
            }
        }
        UNLOCK();
        if (!h)
            break;
        if (!DestroyWindow(h))
            break;
    }
    wnd_destroy_thread_windows(tid);
}

void user_thread_detach(void)
{
    DWORD tid = GetCurrentThreadId();
    if (!TEB_FIELD(TEB_USERQ))
        return;
    destroy_own_windows(tid);
    LOCK();
    timer_kill_thread(tid);
    QUEUE *q = (QUEUE *)TEB_FIELD(TEB_USERQ);
    TEB_FIELD(TEB_USERQ) = 0;
    if (q)
        queue_destroy(q);
    UNLOCK();
}

void hooks_process_cleanup(DWORD pid);
void icons_process_cleanup(DWORD pid);
void clipboard_process_cleanup(DWORD pid);
void menus_process_cleanup(DWORD pid);

void input_system_process_gone(DWORD pid);

void user_process_detach(void)
{
    DWORD pid = GetCurrentProcessId();
    user_thread_detach();
    LOCK();
    input_system_process_gone(pid);
    wnd_destroy_process_windows(pid);
    /* queues of other threads of this process that never detached */
    for (;;) {
        QUEUE *q;
        for (q = queues; q && q->pid != pid; q = q->next)
            ;
        if (!q)
            break;
        timer_kill_thread(q->tid);
        queue_destroy(q);
    }
    class_process_cleanup(pid);
    hooks_process_cleanup(pid);
    icons_process_cleanup(pid);
    clipboard_process_cleanup(pid);
    menus_process_cleanup(pid);
    UNLOCK();
}

/* ------------------------------------------------------------------ queries */
BOOL WINAPI IsWindow(HWND h)
{
    LOCK();
    BOOL r = wnd_get(h) != NULL;
    UNLOCK();
    return r;
}

BOOL WINAPI IsWindowVisible(HWND h)
{
    LOCK();
    WND *w = wnd_get(h);
    BOOL r = w && wnd_is_visible(w);
    UNLOCK();
    return r;
}

BOOL WINAPI IsWindowEnabled(HWND h)
{
    LOCK();
    WND *w = wnd_get(h);
    BOOL r = w && !(w->style & WS_DISABLED);
    UNLOCK();
    return r;
}

BOOL WINAPI IsWindowUnicode(HWND h)
{
    LOCK();
    WND *w = wnd_get(h);
    BOOL r = w && w->unicode;
    UNLOCK();
    return r;
}

BOOL WINAPI IsChild(HWND parent, HWND h)
{
    LOCK();
    WND *p = wnd_get(parent), *w = wnd_get(h);
    BOOL r = FALSE;
    if (p && w)
        for (WND *x = w; x && (x->style & WS_CHILD); x = x->parent)
            if (x->parent == p) {
                r = TRUE;
                break;
            }
    UNLOCK();
    return r;
}

BOOL WINAPI IsIconic(HWND h) { return (GetWindowLongA(h, GWL_STYLE) & WS_MINIMIZE) != 0; }
BOOL WINAPI IsZoomed(HWND h) { return (GetWindowLongA(h, GWL_STYLE) & WS_MAXIMIZE) != 0; }

BOOL WINAPI EnableWindow(HWND h, BOOL enable)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    if (!w) {
        UNLOCK();
        return FALSE;
    }
    BOOL was_disabled = (w->style & WS_DISABLED) != 0;
    if (enable)
        w->style &= ~WS_DISABLED;
    else
        w->style |= WS_DISABLED;
    UNLOCK();
    if (was_disabled == !enable)
        return was_disabled;
    if (!enable) {
        HWND f = GetFocus();
        if (f && (f == h || IsChild(h, f)))
            SetFocus(NULL);
        if (GetCapture() == h)
            ReleaseCapture();
    }
    SendMessageA(h, WM_ENABLE, enable, 0);
    return was_disabled;
}

DWORD WINAPI GetWindowThreadProcessId(HWND h, LPDWORD pid)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    DWORD t = 0;
    if (w) {
        t = w->tid;
        if (pid)
            *pid = w->pid;
    }
    UNLOCK();
    return t;
}

HWND WINAPI GetParent(HWND h)
{
    LOCK();
    WND *w = wnd_get_valid(h), *r = NULL;
    if (w) {
        if (w->style & WS_CHILD)
            r = w->parent;
        else if (w->style & WS_POPUP)
            r = w->owner;
    }
    if (r == desktop_wnd)
        r = NULL;
    HWND res = hwnd_of(r);
    UNLOCK();
    return res;
}

HWND WINAPI GetAncestor(HWND h, UINT type)
{
    LOCK();
    WND *w = wnd_get_valid(h), *r = NULL;
    if (w && w != desktop_wnd) {
        switch (type) {
        case GA_PARENT:
            r = w->parent;
            break;
        case GA_ROOT:
            r = wnd_top_level(w);
            break;
        case GA_ROOTOWNER:
            r = wnd_top_level(w);
            while (r && r->owner)
                r = r->owner;
            break;
        }
    }
    HWND res = hwnd_of(r);
    UNLOCK();
    return res;
}

HWND WINAPI SetParent(HWND h, HWND np)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    WND *p = np ? wnd_get_valid(np) : desktop_wnd;
    if (!w || !p || w == desktop_wnd || p == w || wnd_is_child(w, p)) {
        UNLOCK();
        return NULL;
    }
    WND *old = w->parent;
    BOOL vis = (w->style & WS_VISIBLE) != 0;
    UNLOCK();
    if (vis)
        ShowWindow(h, SW_HIDE);
    LOCK();
    if ((w = wnd_get(h)) && (p = np ? wnd_get(np) : desktop_wnd)) {
        wnd_unlink(w);
        if (p == desktop_wnd && !(w->style & WS_CHILD))
            wnd_link(w, p, NULL);
        else
            wnd_link(w, p, NULL);
        win_bump_vis();
    }
    UNLOCK();
    if (vis)
        ShowWindow(h, SW_SHOWNA);
    return old == desktop_wnd ? desktop_hwnd : hwnd_of(old);
}

HWND WINAPI GetWindow(HWND h, UINT cmd)
{
    LOCK();
    WND *w = wnd_get_valid(h), *r = NULL;
    if (w) {
        switch (cmd) {
        case GW_HWNDFIRST:
            r = w->parent ? w->parent->child : NULL;
            break;
        case GW_HWNDLAST:
            r = w->parent ? w->parent->child : NULL;
            while (r && r->next)
                r = r->next;
            break;
        case GW_HWNDNEXT:
            r = w->next;
            break;
        case GW_HWNDPREV:
            r = w->prev;
            break;
        case GW_OWNER:
            r = w->owner;
            break;
        case GW_CHILD:
            r = w->child;
            break;
        case GW_ENABLEDPOPUP:
            for (int i = 0; i < MAX_WINDOWS; i++) {
                WND *o = wnd_table[i];
                if (o && o->owner == w && (o->style & WS_VISIBLE) && !(o->style & WS_DISABLED)) {
                    r = o;
                    break;
                }
            }
            break;
        default:
            SetLastError(ERROR_INVALID_PARAMETER);
        }
    }
    HWND res = hwnd_of(r);
    UNLOCK();
    return res;
}

HWND WINAPI GetTopWindow(HWND h)
{
    if (!h)
        h = desktop_hwnd;
    return GetWindow(h, GW_CHILD);
}


HWND WINAPI GetLastActivePopup(HWND h)
{
    LOCK();
    WND *w = wnd_get(h);
    HWND r = h;
    if (w && w->last_active) {
        WND *p = wnd_get(w->last_active);
        if (p && p->owner == w && (p->style & WS_VISIBLE) && !(p->style & WS_DISABLED))
            r = p->self;
    }
    UNLOCK();
    return r;
}

BOOL WINAPI AnyPopup(void)
{
    LOCK();
    BOOL r = FALSE;
    for (WND *w = desktop_wnd->child; w; w = w->next)
        if (w->owner && (w->style & WS_VISIBLE)) {
            r = TRUE;
            break;
        }
    UNLOCK();
    return r;
}

/* ------------------------------------------------------------------ longs */
static LONG_PTR wnd_long(HWND h, int idx, BOOL set, LONG_PTR v, BOOL unicode, int size)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    if (!w) {
        UNLOCK();
        return 0;
    }
    if (set && w->pid != GetCurrentProcessId() && (idx == GWL_WNDPROC)) {
        UNLOCK();
        SetLastError(ERROR_ACCESS_DENIED);
        return 0;
    }
    LONG_PTR old = 0;
    if (idx >= 0) {
        if (idx + size > w->nextra) {
            UNLOCK();
            SetLastError(ERROR_INVALID_INDEX);
            return 0;
        }
        if (size == 2) {
            old = *(WORD *)(w->extra + idx);
            if (set)
                *(WORD *)(w->extra + idx) = (WORD)v;
        } else {
            old = *(LONG *)(w->extra + idx);
            if (set)
                *(LONG *)(w->extra + idx) = (LONG)v;
        }
        UNLOCK();
        return old;
    }
    switch (idx) {
    case GWL_WNDPROC:
        old = (LONG_PTR)w->proc;
        if (set) {
            w->proc = (WNDPROC)v;
            w->unicode = unicode;
        }
        break;
    case GWL_HINSTANCE:
        old = (LONG_PTR)w->inst;
        if (set)
            w->inst = (HINSTANCE)v;
        break;
    case GWL_HWNDPARENT:
        if (w->style & WS_CHILD)
            old = (LONG_PTR)hwnd_of(w->parent == desktop_wnd ? NULL : w->parent);
        else
            old = (LONG_PTR)hwnd_of(w->owner);
        if (set && !(w->style & WS_CHILD)) {
            WND *o = wnd_get((HWND)v);
            w->owner = o ? wnd_top_level(o) : NULL;
        }
        break;
    case GWL_ID:
        old = (LONG_PTR)w->id;
        if (set)
            w->id = (UINT_PTR)v;
        break;
    case GWL_USERDATA:
        old = w->userdata;
        if (set)
            w->userdata = v;
        break;
    case GWL_STYLE:
    case GWL_EXSTYLE: {
        old = idx == GWL_STYLE ? w->style : w->exstyle;
        if (!set)
            break;
        STYLESTRUCT ss = { (DWORD)old, (DWORD)v };
        UNLOCK();
        SendMessageA(h, WM_STYLECHANGING, idx, (LPARAM)&ss);
        LOCK();
        if (!(w = wnd_get(h))) {
            UNLOCK();
            return 0;
        }
        if (idx == GWL_STYLE) {
            /* WS_VISIBLE and WS_CHILD cannot be flipped this way for top-level windows safely */
            w->style = ss.styleNew;
        } else {
            DWORD o2 = w->exstyle;
            w->exstyle = ss.styleNew;
            if ((o2 ^ ss.styleNew) & WS_EX_TOPMOST)
                win_fix_zorder_topmost(w);
        }
        win_bump_vis();
        UNLOCK();
        SendMessageA(h, WM_STYLECHANGED, idx, (LPARAM)&ss);
        return old;
    }
    default:
        SetLastError(ERROR_INVALID_INDEX);
        break;
    }
    UNLOCK();
    return old;
}

LONG WINAPI GetWindowLongA(HWND h, int i) { return wnd_long(h, i, FALSE, 0, FALSE, 4); }
LONG WINAPI GetWindowLongW(HWND h, int i) { return wnd_long(h, i, FALSE, 0, TRUE, 4); }
LONG WINAPI SetWindowLongA(HWND h, int i, LONG v) { return wnd_long(h, i, TRUE, v, FALSE, 4); }
LONG WINAPI SetWindowLongW(HWND h, int i, LONG v) { return wnd_long(h, i, TRUE, v, TRUE, 4); }
WORD WINAPI GetWindowWord(HWND h, int i)
{
    if (i == GWL_ID || i == GWL_HINSTANCE || i == GWL_HWNDPARENT)
        return (WORD)wnd_long(h, i, FALSE, 0, FALSE, 4);
    return (WORD)wnd_long(h, i, FALSE, 0, FALSE, 2);
}
WORD WINAPI SetWindowWord(HWND h, int i, WORD v)
{
    if (i < 0)
        return (WORD)wnd_long(h, i, TRUE, v, FALSE, 4);
    return (WORD)wnd_long(h, i, TRUE, v, FALSE, 2);
}

/* ------------------------------------------------------------------ text */
int WINAPI InternalGetWindowText(HWND h, LPWSTR buf, int n)
{
    LOCK();
    WND *w = wnd_get(h);
    if (!w || n <= 0) {
        UNLOCK();
        return 0;
    }
    user_a2w(w->text, buf, n);
    UNLOCK();
    return lstrlenW(buf);
}

/* direct read of the stored title (other processes' windows) */
int user_window_text(HWND h, char *buf, int n)
{
    LOCK();
    WND *w = wnd_get(h);
    int r = 0;
    if (w && n > 0) {
        lstrcpynA(buf, w->text ? w->text : "", n);
        r = lstrlenA(buf);
    } else if (n > 0)
        buf[0] = 0;
    UNLOCK();
    return r;
}

int WINAPI GetWindowTextA(HWND h, LPSTR buf, int n)
{
    if (!buf || n <= 0)
        return 0;
    buf[0] = 0;
    DWORD pid = 0;
    if (!GetWindowThreadProcessId(h, &pid))
        return 0;
    if (pid != GetCurrentProcessId())
        return user_window_text(h, buf, n);
    DWORD_PTR res = 0;
    if (!SendMessageTimeoutA(h, WM_GETTEXT, n, (LPARAM)buf, SMTO_ABORTIFHUNG, 5000, &res))
        return user_window_text(h, buf, n);
    buf[n - 1] = 0;
    return lstrlenA(buf);
}

int WINAPI GetWindowTextW(HWND h, LPWSTR buf, int n)
{
    if (!buf || n <= 0)
        return 0;
    char *a = HeapAlloc(GetProcessHeap(), 0, n * 2 + 2);
    if (!a)
        return 0;
    GetWindowTextA(h, a, n * 2 + 1);
    user_a2w(a, buf, n);
    HeapFree(GetProcessHeap(), 0, a);
    return lstrlenW(buf);
}

int WINAPI GetWindowTextLengthA(HWND h)
{
    DWORD pid = 0;
    if (!GetWindowThreadProcessId(h, &pid))
        return 0;
    if (pid != GetCurrentProcessId()) {
        LOCK();
        WND *w = wnd_get(h);
        int r = w && w->text ? lstrlenA(w->text) : 0;
        UNLOCK();
        return r;
    }
    return (int)SendMessageA(h, WM_GETTEXTLENGTH, 0, 0);
}

int WINAPI GetWindowTextLengthW(HWND h) { return GetWindowTextLengthA(h); }

BOOL WINAPI SetWindowTextA(HWND h, LPCSTR s)
{
    if (!IsWindow(h)) {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    return (BOOL)SendMessageA(h, WM_SETTEXT, 0, (LPARAM)(s ? s : ""));
}

BOOL WINAPI SetWindowTextW(HWND h, LPCWSTR s)
{
    if (!IsWindow(h)) {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    return (BOOL)SendMessageW(h, WM_SETTEXT, 0, (LPARAM)(s ? s : L""));
}

/* DefWindowProc WM_SETTEXT */
void wnd_set_text(HWND h, const char *s)
{
    LOCK();
    WND *w = wnd_get(h);
    if (w) {
        char *n = user_strdup(s ? s : "");
        if (n) {
            InfSharedFree(w->text);
            w->text = n;
        }
    }
    UNLOCK();
}

/* ------------------------------------------------------------------ properties */
static PROP *prop_find(WND *w, LPCSTR name)
{
    for (PROP *p = w->props; p; p = p->next) {
        if (is_intresource(name)) {
            if (p->atom == (ATOM)(ULONG_PTR)name)
                return p;
        } else if (p->name ? !lstrcmpiA(p->name, name) : (p->atom && p->atom == user_find_atom(name)))
            return p;
    }
    return NULL;
}

BOOL WINAPI SetPropA(HWND h, LPCSTR name, HANDLE data)
{
    if (!name)
        return FALSE;
    LOCK();
    WND *w = wnd_get_valid(h);
    if (!w) {
        UNLOCK();
        return FALSE;
    }
    PROP *p = prop_find(w, name);
    if (!p) {
        p = InfSharedZalloc(sizeof *p);
        if (!p) {
            UNLOCK();
            return FALSE;
        }
        if (is_intresource(name))
            p->atom = (ATOM)(ULONG_PTR)name;
        else
            p->name = user_strdup(name);
        p->next = w->props;
        w->props = p;
    }
    p->data = data;
    UNLOCK();
    return TRUE;
}

HANDLE WINAPI GetPropA(HWND h, LPCSTR name)
{
    if (!name)
        return NULL;
    LOCK();
    WND *w = wnd_get(h);
    PROP *p = w ? prop_find(w, name) : NULL;
    HANDLE r = p ? p->data : NULL;
    UNLOCK();
    return r;
}

HANDLE WINAPI RemovePropA(HWND h, LPCSTR name)
{
    if (!name)
        return NULL;
    LOCK();
    WND *w = wnd_get(h);
    HANDLE r = NULL;
    if (w) {
        PROP *p = prop_find(w, name);
        if (p) {
            r = p->data;
            PROP **pp = &w->props;
            while (*pp != p)
                pp = &(*pp)->next;
            *pp = p->next;
            if (p->name)
                InfSharedFree(p->name);
            InfSharedFree(p);
        }
    }
    UNLOCK();
    return r;
}

static const char *prop_w2a(LPCWSTR n, char *b, int sz)
{
    if (is_intresource((LPCSTR)n))
        return (LPCSTR)n;
    user_w2a_buf(n, -1, b, sz);
    return b;
}

BOOL WINAPI SetPropW(HWND h, LPCWSTR n, HANDLE d)
{
    char b[256];
    return SetPropA(h, prop_w2a(n, b, sizeof b), d);
}
HANDLE WINAPI GetPropW(HWND h, LPCWSTR n)
{
    char b[256];
    return GetPropA(h, prop_w2a(n, b, sizeof b));
}
HANDLE WINAPI RemovePropW(HWND h, LPCWSTR n)
{
    char b[256];
    return RemovePropA(h, prop_w2a(n, b, sizeof b));
}

typedef struct {
    ATOM atom;
    char name[128];
    HANDLE data;
} PROPSNAP;

static int prop_snapshot(HWND h, PROPSNAP *out, int max)
{
    LOCK();
    WND *w = wnd_get(h);
    int n = 0;
    for (PROP *p = w ? w->props : NULL; p && n < max; p = p->next) {
        out[n].atom = p->atom;
        out[n].data = p->data;
        if (p->name)
            lstrcpynA(out[n].name, p->name, sizeof out[n].name);
        else
            out[n].name[0] = 0;
        n++;
    }
    UNLOCK();
    return n;
}

int WINAPI EnumPropsExA(HWND h, PROPENUMPROCEXA fn, LPARAM lp)
{
    PROPSNAP s[64];
    int n = prop_snapshot(h, s, 64), r = -1;
    for (int i = 0; i < n; i++) {
        r = fn(h, s[i].name[0] ? s[i].name : (LPSTR)(ULONG_PTR)s[i].atom, s[i].data, lp);
        if (!r)
            break;
    }
    return r;
}

int WINAPI EnumPropsA(HWND h, PROPENUMPROCA fn)
{
    PROPSNAP s[64];
    int n = prop_snapshot(h, s, 64), r = -1;
    for (int i = 0; i < n; i++) {
        r = fn(h, s[i].name[0] ? s[i].name : (LPCSTR)(ULONG_PTR)s[i].atom, s[i].data);
        if (!r)
            break;
    }
    return r;
}

int WINAPI EnumPropsExW(HWND h, PROPENUMPROCEXW fn, LPARAM lp)
{
    PROPSNAP s[64];
    WCHAR wb[128];
    int n = prop_snapshot(h, s, 64), r = -1;
    for (int i = 0; i < n; i++) {
        user_a2w(s[i].name, wb, 128);
        r = fn(h, s[i].name[0] ? wb : (LPWSTR)(ULONG_PTR)s[i].atom, s[i].data, lp);
        if (!r)
            break;
    }
    return r;
}

int WINAPI EnumPropsW(HWND h, PROPENUMPROCW fn)
{
    PROPSNAP s[64];
    WCHAR wb[128];
    int n = prop_snapshot(h, s, 64), r = -1;
    for (int i = 0; i < n; i++) {
        user_a2w(s[i].name, wb, 128);
        r = fn(h, s[i].name[0] ? wb : (LPCWSTR)(ULONG_PTR)s[i].atom, s[i].data);
        if (!r)
            break;
    }
    return r;
}

/* ------------------------------------------------------------------ enumeration */
static int snapshot_children(WND *parent, HWND *out, int max, BOOL recurse, int n)
{
    for (WND *c = parent->child; c && n < max; c = c->next) {
        out[n++] = c->self;
        if (recurse && c->child)
            n = snapshot_children(c, out, max, TRUE, n);
    }
    return n;
}

BOOL WINAPI EnumWindows(WNDENUMPROC fn, LPARAM lp)
{
    HWND *list = HeapAlloc(GetProcessHeap(), 0, MAX_WINDOWS * sizeof(HWND));
    if (!list)
        return FALSE;
    LOCK();
    int n = snapshot_children(desktop_wnd, list, MAX_WINDOWS, FALSE, 0);
    UNLOCK();
    for (int i = 0; i < n; i++)
        if (IsWindow(list[i]) && !fn(list[i], lp))
            break;
    HeapFree(GetProcessHeap(), 0, list);
    return TRUE;
}

BOOL WINAPI EnumChildWindows(HWND parent, WNDENUMPROC fn, LPARAM lp)
{
    if (!parent)
        return EnumWindows(fn, lp);
    HWND *list = HeapAlloc(GetProcessHeap(), 0, MAX_WINDOWS * sizeof(HWND));
    if (!list)
        return FALSE;
    LOCK();
    WND *p = wnd_get(parent);
    int n = p ? snapshot_children(p, list, MAX_WINDOWS, TRUE, 0) : 0;
    UNLOCK();
    for (int i = 0; i < n; i++)
        if (IsWindow(list[i]) && !fn(list[i], lp))
            break;
    HeapFree(GetProcessHeap(), 0, list);
    return n > 0;
}

BOOL WINAPI EnumThreadWindows(DWORD tid, WNDENUMPROC fn, LPARAM lp)
{
    HWND list[512];
    int n = 0;
    LOCK();
    for (WND *c = desktop_wnd->child; c && n < 512; c = c->next)
        if (c->tid == tid)
            list[n++] = c->self;
    UNLOCK();
    for (int i = 0; i < n; i++)
        if (IsWindow(list[i]) && !fn(list[i], lp))
            return FALSE;
    return TRUE;
}

BOOL WINAPI EnumDesktopWindows(HDESK d, WNDENUMPROC fn, LPARAM lp) { return EnumWindows(fn, lp); }

HWND WINAPI FindWindowExA(HWND parent, HWND after, LPCSTR cls, LPCSTR title)
{
    LOCK();
    WND *p = parent && parent != HWND_MESSAGE ? wnd_get(parent) : (parent == HWND_MESSAGE ? message_root : desktop_wnd);
    if (!p) {
        UNLOCK();
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return NULL;
    }
    ATOM a = 0;
    if (cls) {
        a = is_intresource(cls) ? (ATOM)(ULONG_PTR)cls : user_find_atom(cls);
        if (!a) {
            UNLOCK();
            SetLastError(ERROR_CANNOT_FIND_WND_CLASS);
            return NULL;
        }
    }
    WND *c = p->child;
    if (after) {
        WND *aw = wnd_get(after);
        c = aw && aw->parent == p ? aw->next : NULL;
    }
    HWND r = NULL;
    for (; c; c = c->next) {
        if (a && c->cls->atom != a)
            continue;
        if (title && lstrcmpA(c->text ? c->text : "", title))
            continue;
        r = c->self;
        break;
    }
    UNLOCK();
    if (!r)
        SetLastError(ERROR_FILE_NOT_FOUND);
    return r;
}

HWND WINAPI FindWindowA(LPCSTR cls, LPCSTR title) { return FindWindowExA(NULL, NULL, cls, title); }

HWND WINAPI FindWindowExW(HWND parent, HWND after, LPCWSTR cls, LPCWSTR title)
{
    char c[256], t[512];
    const char *pc = NULL, *pt = NULL;
    if (cls)
        pc = is_intresource((LPCSTR)cls) ? (LPCSTR)cls : (user_w2a_buf(cls, -1, c, sizeof c), c);
    if (title)
        pt = (user_w2a_buf(title, -1, t, sizeof t), t);
    return FindWindowExA(parent, after, pc, pt);
}

HWND WINAPI FindWindowW(LPCWSTR cls, LPCWSTR title) { return FindWindowExW(NULL, NULL, cls, title); }

UINT WINAPI GetWindowModuleFileNameA(HWND h, LPSTR buf, UINT n)
{
    HINSTANCE inst = (HINSTANCE)GetWindowLongA(h, GWL_HINSTANCE);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId()) {
        if (n)
            buf[0] = 0;
        return 0;
    }
    return GetModuleFileNameA(inst, buf, n);
}

UINT WINAPI GetWindowModuleFileNameW(HWND h, LPWSTR buf, UINT n)
{
    char b[MAX_PATH];
    UINT r = GetWindowModuleFileNameA(h, b, sizeof b);
    user_a2w(b, buf, n);
    return r ? lstrlenW(buf) : 0;
}

DWORD WINAPI GetWindowContextHelpId(HWND h)
{
    LOCK();
    WND *w = wnd_get(h);
    DWORD r = w ? w->ctx_help : 0;
    UNLOCK();
    return r;
}

BOOL WINAPI SetWindowContextHelpId(HWND h, DWORD id)
{
    LOCK();
    WND *w = wnd_get(h);
    if (w)
        w->ctx_help = id;
    UNLOCK();
    return w != NULL;
}

/* the process that owns the window's instance (task list) */
BOOL WINAPI InfGetWindowInfo(HWND h, DWORD *style, DWORD *exstyle, HWND *owner, HICON *icon)
{
    LOCK();
    WND *w = wnd_get(h);
    if (w) {
        if (style) *style = w->style;
        if (exstyle) *exstyle = w->exstyle;
        if (owner) *owner = hwnd_of(w->owner);
        if (icon) *icon = w->icon_sm ? w->icon_sm : w->icon ? w->icon : w->cls->iconsm ? w->cls->iconsm : w->cls->icon;
    }
    UNLOCK();
    return w != NULL;
}

BOOL WINAPI GetWindowInfo(HWND h, PWINDOWINFO wi)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    if (!w || !wi) {
        UNLOCK();
        return FALSE;
    }
    wnd_screen_rect(w, &wi->rcWindow);
    wnd_client_screen(w, &wi->rcClient);
    wi->dwStyle = w->style;
    wi->dwExStyle = w->exstyle;
    wi->dwWindowStatus = (w->flags & WF_ACTIVEFRAME) ? WS_ACTIVECAPTION : 0;
    nc_border_size(w, (int *)&wi->cxWindowBorders, (int *)&wi->cyWindowBorders);
    wi->atomWindowType = w->cls->atom;
    wi->wCreatorVersion = 0x0400;
    UNLOCK();
    return TRUE;
}
