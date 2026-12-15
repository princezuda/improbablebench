/* The dialog manager: dialog templates, modeless and modal dialogs,
 * DefDlgProc, IsDialogMessage keyboard navigation and the GetDlgItem family.
 *
 * Design
 *  - The "#32770" class is registered with DLGWINDOWEXTRA and uses
 *    DialogWndProcA, which is DefDlgProcA. DWL_MSGRESULT / DWL_DLGPROC /
 *    DWL_USER are the standard offsets 0 / 4 / 8 in the window extra bytes.
 *    DefDlgProc's own state (DLGINFO: font, base units, saved focus, default
 *    button id, modal record) lives in a window property allocated from the
 *    owner process heap, so an application dialog class that only reserves
 *    DLGWINDOWEXTRA bytes works too. The state is created lazily the first
 *    time DefDlgProc sees a window and freed at WM_NCDESTROY.
 *  - Templates (DLGTEMPLATE and DLGTEMPLATEEX) always carry Unicode strings.
 *    They are parsed in place; titles and class names are converted to ANSI
 *    and every window is created with CreateWindowExA (USER's classes are
 *    ANSI; Unicode application classes get converted messages).
 *  - A dialog made by a ...W function has a Unicode dialog procedure. The
 *    "#32770" window procedure is ANSI, so DefDlgProcA converts the text and
 *    character messages for such a procedure; DefDlgProcW hands an ANSI
 *    dialog procedure its message through user_call_ansi.
 *  - Dialog units are converted with the dialog font's base units:
 *    x = MulDiv(dlu, cxChar, 4), y = MulDiv(dlu, cyChar, 8), where cxChar is
 *    the average width of the 52 Latin letters, rounded, and cyChar the cell
 *    height. A dialog without DS_SETFONT uses the system font's units
 *    (GetDialogBaseUnits) and its controls keep their own default font.
 *  - Modal dialogs: the dialog is created hidden; after WM_INITDIALOG the
 *    owner (the top-level ancestor of hWndParent) is disabled and a
 *    WS_VISIBLE template is shown, then the dialog's own loop pumps
 *    Peek/GetMessage + IsDialogMessage. A dialog without WS_VISIBLE is shown
 *    the first time the queue goes idle; WM_ENTERIDLE(MSGF_DIALOGBOX) goes to the owner each
 *    time it goes idle afterwards (unless DS_NOIDLEMSG). EndDialog records
 *    the result, re-enables the owner, hides the dialog (activation returns
 *    to the owner) and wakes the loop; DialogBox then destroys the dialog.
 *    A WM_QUIT seen by the loop is re-posted and ends the dialog.
 *  - IsDialogMessage runs the WH_MSGFILTER hooks (MSGF_DIALOGBOX) first and
 *    works on any window with controls, dialog or not. The keyboard
 *    interface follows the controls' WM_GETDLGCODE answers. Children with
 *    WS_EX_CONTROLPARENT (DS_CONTROL child dialogs) take part in the tab
 *    order of the dialog around them.
 *  - The default push button follows the focus: a focused push button looks
 *    like the default, otherwise the DM_GETDEFID button does (BM_SETSTYLE).
 *  - Nothing here holds the USER lock while application code runs; the
 *    only direct touch of the window structures is setting WF_DIALOG.
 */
#include "user.h"

#define DLG_PROP "Inf95.DialogInfo"
#define DLG_MAGIC 0x474C4449u   /* 'IDLG' */
#define CW_DEFAULT16 ((short)0x8000)

typedef struct MODALREC {
    HWND dlg, owner;
    BOOL owner_disabled;
    volatile BOOL ended, destroyed;
    INT_PTR result;
} MODALREC;

typedef struct DLGINFO {
    DWORD magic;
    HFONT font;             /* WM_GETFONT */
    HFONT owned_font;       /* made from the template; deleted with the dialog */
    HWND focus;             /* control that had the focus when the dialog was deactivated */
    BOOL focus_select;      /* select its text when it gets the focus back (first focus) */
    UINT defid;             /* DM_SETDEFID, 0 = none */
    int xbase, ybase;       /* dialog base units */
    BOOL unicode_proc;      /* the dialog procedure expects Unicode messages */
    BOOL ended;
    INT_PTR result;
    MODALREC *modal;
    int init;               /* inside creation: activation does not move the focus */
    DWORD tstyle;           /* template style */
} DLGINFO;

static HANDLE heap(void) { return GetProcessHeap(); }

static BOOL own_process(HWND h)
{
    DWORD pid = 0;
    return h && GetWindowThreadProcessId(h, &pid) && pid == GetCurrentProcessId();
}

static char *dup_w2a(LPCWSTR w)
{
    int n = lstrlenW(w);
    char *a = HeapAlloc(heap(), 0, n * 2 + 1);
    if (a)
        user_w2a_buf(w, n, a, n * 2 + 1);
    return a;
}

static char up_char(char c)
{
    BYTE b = (BYTE)c;
    if ((b >= 'a' && b <= 'z') || (b >= 0xE0 && b <= 0xFE && b != 0xF7))
        b -= 0x20;
    return (char)b;
}

/* ------------------------------------------------------------------ base units */
static const char base_alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";

static BOOL font_base_units(HFONT f, int *cx, int *cy)
{
    HDC dc = CreateCompatibleDC(NULL);
    if (!dc)
        return FALSE;
    HGDIOBJ old = SelectObject(dc, f ? (HGDIOBJ)f : GetStockObject(SYSTEM_FONT));
    TEXTMETRICA tm;
    SIZE sz;
    BOOL ok = FALSE;
    if (GetTextMetricsA(dc, &tm) && tm.tmHeight > 0) {
        *cy = tm.tmHeight;
        *cx = tm.tmAveCharWidth > 0 ? tm.tmAveCharWidth : 8;
        ok = TRUE;
        if (GetTextExtentPoint32A(dc, base_alphabet, 52, &sz) && sz.cx > 0)
            *cx = (sz.cx / 26 + 1) / 2;
    }
    if (old)
        SelectObject(dc, old);
    DeleteDC(dc);
    return ok;
}

static LONG sys_base_units;     /* same for every process: the system font is shared */

long WINAPI GetDialogBaseUnits(void)
{
    LONG u = sys_base_units;
    if (!u) {
        int cx = 8, cy = 16;
        if (font_base_units(NULL, &cx, &cy)) {
            u = MAKELONG(cx, cy);
            sys_base_units = u;
        } else
            u = MAKELONG(8, 16);
    }
    return u;
}

/* ------------------------------------------------------------------ private state */
static DLGINFO *dlg_info(HWND h, BOOL create)
{
    if (!h || !own_process(h))
        return NULL;
    DLGINFO *di = (DLGINFO *)GetPropA(h, DLG_PROP);
    if (di && di->magic == DLG_MAGIC)
        return di;
    if (!create)
        return NULL;
    di = HeapAlloc(heap(), HEAP_ZERO_MEMORY, sizeof *di);
    if (!di)
        return NULL;
    di->magic = DLG_MAGIC;
    LONG u = GetDialogBaseUnits();
    di->xbase = LOWORD(u);
    di->ybase = HIWORD(u);
    if (!SetPropA(h, DLG_PROP, (HANDLE)di)) {
        HeapFree(heap(), 0, di);
        return NULL;
    }
    LOCK();
    WND *w = wnd_get(h);
    if (w)
        w->flags |= WF_DIALOG;
    UNLOCK();
    return di;
}

static BOOL is_dialog(HWND h) { return dlg_info(h, FALSE) != NULL; }

static void dlg_free(HWND h)
{
    DLGINFO *di = dlg_info(h, FALSE);
    if (!di)
        return;
    RemovePropA(h, DLG_PROP);
    if (di->modal) {
        di->modal->destroyed = TRUE;
        di->modal = NULL;
    }
    if (di->owned_font)
        DeleteObject(di->owned_font);
    di->magic = 0;
    HeapFree(heap(), 0, di);
}

/* ------------------------------------------------------------------ control lists */
/* the dialog's controls in tab order (z-order), children of WS_EX_CONTROLPARENT
 * containers taking the container's place */
typedef struct CTLLIST {
    HWND *h;
    int n, cap;
    HWND local[64];
} CTLLIST;

static void cl_init(CTLLIST *l)
{
    l->h = l->local;
    l->n = 0;
    l->cap = 64;
}

static void cl_push(CTLLIST *l, HWND c)
{
    if (l->n == l->cap) {
        int nc = l->cap * 2;
        HWND *nh = HeapAlloc(heap(), 0, nc * sizeof(HWND));
        if (!nh)
            return;
        memcpy(nh, l->h, l->n * sizeof(HWND));
        if (l->h != l->local)
            HeapFree(heap(), 0, l->h);
        l->h = nh;
        l->cap = nc;
    }
    l->h[l->n++] = c;
}

static void cl_free(CTLLIST *l)
{
    if (l->h != l->local)
        HeapFree(heap(), 0, l->h);
    l->h = l->local;
    l->n = 0;
}

static BOOL is_container(HWND c)
{
    return (GetWindowLongA(c, GWL_EXSTYLE) & WS_EX_CONTROLPARENT) && (GetWindowLongA(c, GWL_STYLE) & WS_CHILD) &&
           GetWindow(c, GW_CHILD);
}

static void cl_collect(CTLLIST *l, HWND parent, int depth)
{
    for (HWND c = GetWindow(parent, GW_CHILD); c && l->n < 4096; c = GetWindow(c, GW_HWNDNEXT)) {
        if (depth < 8 && is_container(c))
            cl_collect(l, c, depth + 1);
        else
            cl_push(l, c);
    }
}

static int cl_find(const CTLLIST *l, HWND c)
{
    for (int i = 0; i < l->n; i++)
        if (l->h[i] == c)
            return i;
    return -1;
}

/* the entry of the list that is h or contains it */
static HWND cl_control_of(const CTLLIST *l, HWND root, HWND h)
{
    for (HWND c = h; c && c != root; c = GetParent(c))
        if (cl_find(l, c) >= 0)
            return c;
    return NULL;
}

static HWND control_of(HWND root, HWND h)
{
    if (!h)
        return NULL;
    CTLLIST l;
    cl_init(&l);
    cl_collect(&l, root, 0);
    HWND r = cl_control_of(&l, root, h);
    cl_free(&l);
    return r;
}

/* visible and enabled up to (not including) the dialog */
static BOOL ctl_usable(HWND root, HWND c)
{
    for (HWND w = c; w && w != root; w = GetParent(w)) {
        DWORD st = GetWindowLongA(w, GWL_STYLE);
        if (!(st & WS_VISIBLE) || (st & WS_DISABLED))
            return FALSE;
        if (!(st & WS_CHILD))
            break;
    }
    return TRUE;
}

static UINT dlg_code(HWND c, WPARAM wp, LPARAM lp) { return (UINT)SendMessageA(c, WM_GETDLGCODE, wp, lp); }

static BOOL is_class(HWND c, const char *name)
{
    char b[32];
    return GetClassNameA(c, b, sizeof b) && !lstrcmpiA(b, name);
}

/* a control id anywhere in the dialog's tab list (direct children first) */
static HWND find_id(HWND root, UINT id)
{
    HWND c = GetDlgItem(root, (int)id);
    if (c)
        return c;
    CTLLIST l;
    cl_init(&l);
    cl_collect(&l, root, 0);
    for (int i = 0; i < l.n && !c; i++)
        if ((UINT)GetWindowLongA(l.h[i], GWL_ID) == id)
            c = l.h[i];
    cl_free(&l);
    return c;
}

/* ------------------------------------------------------------------ tab and group order */
HWND WINAPI GetNextDlgTabItem(HWND dlg, HWND ctl, BOOL prev)
{
    if (!IsWindow(dlg))
        return NULL;
    CTLLIST l;
    cl_init(&l);
    cl_collect(&l, dlg, 0);
    HWND res = NULL;
    int n = l.n;
    if (n) {
        HWND cur = ctl ? cl_control_of(&l, dlg, ctl) : NULL;
        int start = cur ? cl_find(&l, cur) : -1;
        if (start < 0)
            start = prev ? 0 : n - 1;
        for (int k = 1; k <= n; k++) {
            int i = prev ? (start - k + 2 * n) % n : (start + k) % n;
            HWND c = l.h[i];
            if ((GetWindowLongA(c, GWL_STYLE) & WS_TABSTOP) && ctl_usable(dlg, c)) {
                res = c;
                break;
            }
        }
    }
    cl_free(&l);
    return res;
}

/* the group of cur: its siblings from the nearest WS_GROUP at or before it up
 * to the next WS_GROUP. Returns the index range [*a, *b) in s. */
static int group_of(HWND cur, CTLLIST *s, int *a, int *b)
{
    HWND parent = GetParent(cur);
    for (HWND c = GetWindow(parent, GW_CHILD); c && s->n < 4096; c = GetWindow(c, GW_HWNDNEXT))
        cl_push(s, c);
    int idx = cl_find(s, cur);
    if (idx < 0)
        return -1;
    int i = idx;
    while (i > 0 && !(GetWindowLongA(s->h[i], GWL_STYLE) & WS_GROUP))
        i--;
    int j = idx + 1;
    while (j < s->n && !(GetWindowLongA(s->h[j], GWL_STYLE) & WS_GROUP))
        j++;
    *a = i;
    *b = j;
    return idx;
}

HWND WINAPI GetNextDlgGroupItem(HWND dlg, HWND ctl, BOOL prev)
{
    if (!IsWindow(dlg))
        return NULL;
    CTLLIST l;
    cl_init(&l);
    cl_collect(&l, dlg, 0);
    HWND res = NULL;
    HWND cur = ctl ? cl_control_of(&l, dlg, ctl) : NULL;
    if (!cur) {
        for (int i = 0; i < l.n && !res; i++)
            if (ctl_usable(dlg, l.h[i]))
                res = l.h[i];
    } else {
        CTLLIST s;
        cl_init(&s);
        int a, b;
        int idx = group_of(cur, &s, &a, &b);
        if (idx >= 0) {
            int size = b - a;
            for (int k = 1; k < size && !res; k++) {
                int j = a + ((idx - a) + (prev ? size - k : k)) % size;
                if (ctl_usable(dlg, s.h[j]))
                    res = s.h[j];
            }
        }
        if (!res)
            res = cur;
        cl_free(&s);
    }
    cl_free(&l);
    return res;
}

/* the checked radio button of target's group, if any */
static HWND checked_radio(HWND dlg, HWND target)
{
    CTLLIST s;
    cl_init(&s);
    int a, b;
    HWND res = NULL;
    if (group_of(target, &s, &a, &b) >= 0)
        for (int j = a; j < b && !res; j++) {
            HWND c = s.h[j];
            if (ctl_usable(dlg, c) && (dlg_code(c, 0, 0) & DLGC_RADIOBUTTON) &&
                SendMessageA(c, BM_GETCHECK, 0, 0) == BST_CHECKED)
                res = c;
        }
    cl_free(&s);
    return res;
}

/* ------------------------------------------------------------------ default push button */
static void set_button_type(HWND c, DWORD type)
{
    DWORD st = GetWindowLongA(c, GWL_STYLE);
    if ((st & BS_TYPEMASK) == type)
        return;
    SendMessageA(c, BM_SETSTYLE, (st & 0xFFFF & ~BS_TYPEMASK) | type, TRUE);
}

/* the push button that should look like the default one: the focused push
 * button, else the DM_GETDEFID button; every other one loses the look */
static void dlg_update_default(HWND root, HWND focus)
{
    if (!IsWindow(root))
        return;
    HWND want = NULL;
    if (focus && (dlg_code(focus, 0, 0) & (DLGC_DEFPUSHBUTTON | DLGC_UNDEFPUSHBUTTON)))
        want = focus;
    else if (is_dialog(root)) {
        /* DM_GETDEFID is WM_USER: only real dialogs are asked on a mere focus change */
        LRESULT d = SendMessageA(root, DM_GETDEFID, 0, 0);
        if (HIWORD(d) == DC_HASDEFID) {
            want = find_id(root, LOWORD(d));
            if (want && !(dlg_code(want, 0, 0) & (DLGC_DEFPUSHBUTTON | DLGC_UNDEFPUSHBUTTON)))
                want = NULL;
        }
    }
    CTLLIST l;
    cl_init(&l);
    cl_collect(&l, root, 0);
    for (int i = 0; i < l.n; i++) {
        HWND c = l.h[i];
        if (c != want && (dlg_code(c, 0, 0) & DLGC_DEFPUSHBUTTON))
            set_button_type(c, BS_PUSHBUTTON);
    }
    cl_free(&l);
    if (want && !(dlg_code(want, 0, 0) & DLGC_DEFPUSHBUTTON))
        set_button_type(want, BS_DEFPUSHBUTTON);
}

/* move the focus to a control the way the dialog manager does */
static void dlg_set_focus(HWND root, HWND ctl, BOOL select)
{
    if (!ctl)
        return;
    if (select && (dlg_code(ctl, 0, 0) & DLGC_HASSETSEL))
        SendMessageA(ctl, EM_SETSEL, 0, -1);
    SetFocus(ctl);
    dlg_update_default(root, ctl);
}

/* ------------------------------------------------------------------ focus save / restore */
static void dlg_save_focus(HWND h, DLGINFO *di)
{
    HWND f = GetFocus();
    if (di && f && IsChild(h, f)) {
        di->focus = f;
        di->focus_select = FALSE;
    }
}

static void dlg_restore_focus(HWND h, DLGINFO *di, BOOL select)
{
    if (IsIconic(h))
        return;
    HWND f = di ? di->focus : NULL;
    if (di && di->focus_select)
        select = TRUE;
    if (!f || !IsWindow(f) || !IsChild(h, f) || !ctl_usable(h, f)) {
        f = GetNextDlgTabItem(h, NULL, FALSE);
        if (!f)
            f = GetNextDlgGroupItem(h, NULL, FALSE);
        select = TRUE;
    }
    if (di)
        di->focus_select = FALSE;
    if (!f) {
        if (GetFocus() != h)
            SetFocus(h);
        return;
    }
    HWND cur = GetFocus();
    if (cur == f || (cur && IsChild(f, cur)))
        return;
    dlg_set_focus(h, f, select);
}

/* ------------------------------------------------------------------ WM_NEXTDLGCTL */
static void dlg_next_control(HWND h, WPARAM wp, LPARAM lp)
{
    HWND target;
    if (LOWORD(lp)) {
        target = (HWND)wp;
        if (!target || !IsChild(h, target))
            return;
    } else {
        HWND f = GetFocus();
        target = GetNextDlgTabItem(h, (f && IsChild(h, f)) ? f : NULL, wp != 0);
        if (target && (dlg_code(target, 0, 0) & DLGC_RADIOBUTTON) &&
            SendMessageA(target, BM_GETCHECK, 0, 0) != BST_CHECKED) {
            HWND c = checked_radio(h, target);
            if (c)
                target = c;
        }
    }
    if (target)
        dlg_set_focus(h, target, TRUE);
}

/* ------------------------------------------------------------------ default processing */
static void close_dropdown(void)
{
    HWND f = GetFocus();
    if (!f)
        return;
    HWND combo = is_class(f, "ComboBox") ? f : NULL;
    if (!combo) {
        HWND p = GetParent(f);
        if (p && is_class(p, "ComboBox"))
            combo = p;
    }
    if (combo && SendMessageA(combo, CB_GETDROPPEDSTATE, 0, 0))
        SendMessageA(combo, CB_SHOWDROPDOWN, FALSE, 0);
}

static void dlg_reposition(HWND h)
{
    if (GetWindowLongA(h, GWL_STYLE) & WS_CHILD)
        return;
    RECT r, wa;
    GetWindowRect(h, &r);
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0);
    int x = r.left, y = r.top, w = rect_w(&r), hh = rect_h(&r);
    if (x + w > wa.right)
        x = wa.right - w;
    if (x < wa.left)
        x = wa.left;
    if (y + hh > wa.bottom)
        y = wa.bottom - hh;
    if (y < wa.top)
        y = wa.top;
    if (x != r.left || y != r.top)
        SetWindowPos(h, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

/* the part of DefDlgProc that runs when the dialog procedure did not handle
 * the message; *handled = FALSE means DefWindowProc gets it */
LRESULT dialog_default(HWND h, UINT msg, WPARAM wp, LPARAM lp, BOOL *handled)
{
    DLGINFO *di = dlg_info(h, FALSE);
    *handled = TRUE;
    switch (msg) {
    case WM_ERASEBKGND: {
        HDC dc = (HDC)wp;
        RECT r;
        if (!dc)
            return 0;
        HBRUSH b = (HBRUSH)SendMessageA(h, WM_CTLCOLORDLG, wp, (LPARAM)h);
        if (!b)
            b = GetSysColorBrush(COLOR_BTNFACE);
        if (GetClipBox(dc, &r) == ERROR)
            GetClientRect(h, &r);
        FillRect(dc, &r, b);
        return 1;
    }
    case WM_CTLCOLORMSGBOX:
    case WM_CTLCOLORDLG:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC: {
        /* the Windows 95 look: controls sit on the 3D face colour */
        HDC dc = (HDC)wp;
        if (dc) {
            SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
            SetBkColor(dc, GetSysColor(COLOR_BTNFACE));
            if (msg != WM_CTLCOLORMSGBOX)
                SetBkMode(dc, TRANSPARENT);
        }
        return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
    }
    case WM_SHOWWINDOW:
        if (!wp)
            dlg_save_focus(h, di);
        *handled = FALSE;
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE)
            dlg_save_focus(h, di);
        else if (!HIWORD(wp) && !(di && di->init))
            dlg_restore_focus(h, di, FALSE);
        return 0;
    case WM_SETFOCUS:
        if (!(di && di->init))
            dlg_restore_focus(h, di, TRUE);
        return 0;
    case WM_CLOSE: {
        HWND c = GetDlgItem(h, IDCANCEL);
        if (c && !IsWindowEnabled(c))
            MessageBeep(0);
        else
            PostMessageA(h, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), (LPARAM)c);
        return 0;
    }
    case WM_NEXTDLGCTL:
        dlg_next_control(h, wp, lp);
        return 0;
    case DM_SETDEFID:
        if (di)
            di->defid = (UINT)wp;
        {
            HWND f = GetFocus();
            dlg_update_default(h, (f && IsChild(h, f)) ? control_of(h, f) : NULL);
        }
        return TRUE;
    case DM_GETDEFID:
        if (di && di->defid)
            return MAKELONG(di->defid, DC_HASDEFID);
        return 0;
    case DM_REPOSITION:
        dlg_reposition(h);
        return 0;
    case WM_GETFONT:
        return di ? (LRESULT)di->font : 0;
    case WM_SETFONT:
        if (di)
            di->font = (HFONT)wp;
        return 0;
    case WM_ENTERMENULOOP:
    case WM_LBUTTONDOWN:
    case WM_NCLBUTTONDOWN:
        close_dropdown();
        *handled = FALSE;
        return 0;
    case WM_NCDESTROY:
        dlg_free(h);
        *handled = FALSE;
        return 0;
    }
    *handled = FALSE;
    return 0;
}

/* ------------------------------------------------------------------ DefDlgProc */
typedef INT_PTR(CALLBACK *DLGFN)(HWND, UINT, WPARAM, LPARAM);

/* a Unicode dialog procedure receiving a message that arrived in ANSI form */
static INT_PTR call_w_from_a(DLGFN proc, HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_SETTEXT:
        if (lp && !is_intresource((LPCSTR)lp)) {
            int n = lstrlenA((LPCSTR)lp) + 1;
            WCHAR *u = HeapAlloc(heap(), 0, n * sizeof(WCHAR));
            if (!u)
                return 0;
            user_a2w((LPCSTR)lp, u, n);
            INT_PTR r = proc(h, msg, wp, (LPARAM)u);
            HeapFree(heap(), 0, u);
            return r;
        }
        break;
    case WM_GETTEXT: {
        int n = (int)wp;
        if (n <= 0 || !lp)
            break;
        WCHAR *u = HeapAlloc(heap(), HEAP_ZERO_MEMORY, (n + 1) * sizeof(WCHAR));
        if (!u)
            return 0;
        INT_PTR r = proc(h, msg, wp, (LPARAM)u);
        u[n] = 0;
        user_w2a_buf(u, -1, (LPSTR)lp, n);
        HeapFree(heap(), 0, u);
        return r;
    }
    case WM_CHAR:
    case WM_DEADCHAR:
    case WM_SYSCHAR:
    case WM_SYSDEADCHAR:
    case WM_MENUCHAR: {
        char c = (char)LOWORD(wp);
        WCHAR u = 0;
        MultiByteToWideChar(CP_ACP, 0, &c, 1, &u, 1);
        return proc(h, msg, (msg == WM_MENUCHAR ? (wp & 0xFFFF0000u) : 0) | u, lp);
    }
    }
    return proc(h, msg, wp, lp);
}

static INT_PTR call_dlgproc(HWND h, DLGINFO *di, DLGFN proc, UINT msg, WPARAM wp, LPARAM lp, BOOL unicode)
{
    BOOL uproc = di && di->unicode_proc;
    if (uproc == unicode)
        return proc(h, msg, wp, lp);
    if (unicode)
        return (INT_PTR)user_call_ansi((WNDPROC)(void *)proc, h, msg, wp, lp);
    return call_w_from_a(proc, h, msg, wp, lp);
}

static LRESULT defdlg(HWND h, UINT msg, WPARAM wp, LPARAM lp, BOOL unicode)
{
    DLGINFO *di = dlg_info(h, TRUE);
    BOOL internal = msg >= WM_INF_FIRST && msg <= WM_INF_LAST;
    DLGFN proc = internal ? NULL : (DLGFN)GetWindowLongA(h, DWL_DLGPROC);
    if (proc) {
        SetWindowLongA(h, DWL_MSGRESULT, 0);
        INT_PTR r = call_dlgproc(h, di, proc, msg, wp, lp, unicode);
        if (msg == WM_NCDESTROY) {
            dlg_free(h);
            return unicode ? DefWindowProcW(h, msg, wp, lp) : DefWindowProcA(h, msg, wp, lp);
        }
        if (r || !IsWindow(h)) {
            if (!IsWindow(h))
                return r;
            switch (msg) {
            case WM_CTLCOLORMSGBOX:
            case WM_CTLCOLOREDIT:
            case WM_CTLCOLORLISTBOX:
            case WM_CTLCOLORBTN:
            case WM_CTLCOLORDLG:
            case WM_CTLCOLORSCROLLBAR:
            case WM_CTLCOLORSTATIC:
            case WM_CTLCOLOR:
            case WM_COMPAREITEM:
            case WM_VKEYTOITEM:
            case WM_CHARTOITEM:
            case WM_QUERYDRAGICON:
            case WM_INITDIALOG:
                return r;
            }
            return GetWindowLongA(h, DWL_MSGRESULT);
        }
    }
    BOOL handled = FALSE;
    LRESULT res = internal ? 0 : dialog_default(h, msg, wp, lp, &handled);
    if (handled)
        return res;
    return unicode ? DefWindowProcW(h, msg, wp, lp) : DefWindowProcA(h, msg, wp, lp);
}

LRESULT WINAPI DefDlgProcA(HWND h, UINT msg, WPARAM wp, LPARAM lp) { return defdlg(h, msg, wp, lp, FALSE); }
LRESULT WINAPI DefDlgProcW(HWND h, UINT msg, WPARAM wp, LPARAM lp) { return defdlg(h, msg, wp, lp, TRUE); }

/* the "#32770" class procedure */
LRESULT WINAPI DialogWndProcA(HWND h, UINT msg, WPARAM wp, LPARAM lp) { return defdlg(h, msg, wp, lp, FALSE); }

/* ------------------------------------------------------------------ templates */
typedef struct DLGHDR {
    BOOL ex;
    DWORD style, exstyle, helpid;
    int nitems;
    short x, y, cx, cy;
    LPCWSTR menu, cls, title;
    WORD pointsize, weight;
    BYTE italic, charset;
    LPCWSTR face;
    const WORD *items;
} DLGHDR;

typedef struct DLGITEMREC {
    DWORD helpid, style, exstyle, id;
    short x, y, cx, cy;
    LPCWSTR cls, title;
    const WORD *data;
} DLGITEMREC;

static DWORD rd_dword(const WORD *p) { return (DWORD)p[0] | ((DWORD)p[1] << 16); }

static const WORD *align4(const WORD *p) { return (const WORD *)(((ULONG_PTR)p + 3) & ~(ULONG_PTR)3); }

/* a string, an ordinal (0xFFFF, n) or nothing (0) */
static const WORD *rd_sz_or_ord(const WORD *p, LPCWSTR *out)
{
    if (*p == 0) {
        *out = NULL;
        return p + 1;
    }
    if (*p == 0xFFFF) {
        *out = (LPCWSTR)(ULONG_PTR)p[1];
        return p + 2;
    }
    *out = (LPCWSTR)p;
    while (*p)
        p++;
    return p + 1;
}

static void parse_header(const void *tpl, DLGHDR *h)
{
    const WORD *p = tpl;
    memset(h, 0, sizeof *h);
    if (p[0] == 1 && p[1] == 0xFFFF) {
        h->ex = TRUE;
        h->helpid = rd_dword(p + 2);
        h->exstyle = rd_dword(p + 4);
        h->style = rd_dword(p + 6);
        p += 8;
    } else {
        h->style = rd_dword(p);
        h->exstyle = rd_dword(p + 2);
        p += 4;
    }
    h->nitems = *p++;
    h->x = (short)*p++;
    h->y = (short)*p++;
    h->cx = (short)*p++;
    h->cy = (short)*p++;
    p = rd_sz_or_ord(p, &h->menu);
    p = rd_sz_or_ord(p, &h->cls);
    p = rd_sz_or_ord(p, &h->title);
    if (h->title && is_intresource((LPCSTR)h->title))
        h->title = NULL;
    if (h->style & DS_SETFONT) {
        h->pointsize = *p++;
        if (h->ex) {
            h->weight = *p++;
            h->italic = LOBYTE(*p);
            h->charset = HIBYTE(*p);
            p++;
        }
        h->face = (LPCWSTR)p;
        while (*p)
            p++;
        p++;
    }
    h->items = align4(p);
}

static const WORD *parse_item(const WORD *p, BOOL ex, DLGITEMREC *it)
{
    memset(it, 0, sizeof *it);
    if (ex) {
        it->helpid = rd_dword(p);
        it->exstyle = rd_dword(p + 2);
        it->style = rd_dword(p + 4);
        p += 6;
    } else {
        it->style = rd_dword(p);
        it->exstyle = rd_dword(p + 2);
        p += 4;
    }
    it->x = (short)*p++;
    it->y = (short)*p++;
    it->cx = (short)*p++;
    it->cy = (short)*p++;
    if (ex) {
        it->id = rd_dword(p);
        p += 2;
    } else
        it->id = *p++;
    p = rd_sz_or_ord(p, &it->cls);
    p = rd_sz_or_ord(p, &it->title);
    WORD extra = *p;
    if (extra) {
        it->data = p;
        p = (const WORD *)((const BYTE *)(p + 1) + extra);
    } else
        p++;
    return align4(p);
}

static const char *item_class(LPCWSTR cls, char *buf, int n)
{
    if (!cls)
        return "Static";
    if (is_intresource((LPCSTR)cls)) {
        switch ((WORD)(ULONG_PTR)cls) {
        case 0x80: return "Button";
        case 0x81: return "Edit";
        case 0x82: return "Static";
        case 0x83: return "ListBox";
        case 0x84: return "ScrollBar";
        case 0x85: return "ComboBox";
        }
        return (const char *)cls;       /* an atom */
    }
    user_w2a_buf(cls, -1, buf, n);
    return buf;
}

/* Windows 95 gives every 4.0 dialog the 3D look: bordered edits, list boxes
 * and combo boxes get a sunken client edge instead of the flat border */
static BOOL gets_3d_edge(const char *cls)
{
    if (is_intresource(cls))
        return FALSE;
    return !lstrcmpiA(cls, "Edit") || !lstrcmpiA(cls, "ListBox") || !lstrcmpiA(cls, "ComboBox");
}

static BOOL create_item(HWND dlg, HINSTANCE inst, const DLGITEMREC *it, HFONT font, int xb, int yb, DLGINFO *di)
{
    char clsbuf[256];
    const char *cls = item_class(it->cls, clsbuf, sizeof clsbuf);
    char *title = NULL;
    LPCSTR tp = "";
    if (it->title) {
        if (is_intresource((LPCSTR)it->title))
            tp = (LPCSTR)it->title;       /* e.g. the icon of an SS_ICON static */
        else if ((title = dup_w2a(it->title)))
            tp = title;
    }
    DWORD style = (it->style | WS_CHILD) & ~WS_POPUP, ex = it->exstyle;
    if ((style & WS_BORDER) && gets_3d_edge(cls)) {
        style &= ~WS_BORDER;
        ex |= WS_EX_CLIENTEDGE;
    }
    HWND c = CreateWindowExA(ex, cls, tp, style, MulDiv(it->x, xb, 4), MulDiv(it->y, yb, 8), MulDiv(it->cx, xb, 4),
                             MulDiv(it->cy, yb, 8), dlg, (HMENU)(UINT_PTR)it->id, inst, (LPVOID)it->data);
    if (title)
        HeapFree(heap(), 0, title);
    if (!c) {
        user_log("dialog: control %u of class '%s' could not be created", (unsigned)it->id,
                 is_intresource(cls) ? "#atom" : cls);
        return FALSE;
    }
    if (it->helpid)
        SetWindowContextHelpId(c, it->helpid);
    if (font)
        SendMessageA(c, WM_SETFONT, (WPARAM)font, 0);
    if (di && !di->defid && (dlg_code(c, 0, 0) & DLGC_DEFPUSHBUTTON))
        di->defid = LOWORD(it->id);
    return TRUE;
}

static HMENU load_template_menu(HINSTANCE inst, LPCWSTR name)
{
    if (!name)
        return NULL;
    if (is_intresource((LPCSTR)name))
        return LoadMenuA(inst, (LPCSTR)name);
    char buf[256];
    user_w2a_buf(name, -1, buf, sizeof buf);
    return LoadMenuA(inst, buf);
}

static HFONT template_font(const DLGHDR *hd, BOOL *owned)
{
    *owned = FALSE;
    if (!(hd->style & DS_SETFONT))
        return (hd->style & DS_FIXEDSYS) ? (HFONT)GetStockObject(SYSTEM_FIXED_FONT) : NULL;
    LOGFONTA lf;
    memset(&lf, 0, sizeof lf);
    if (hd->pointsize == 0x7FFF) {
        /* the message box font */
        NONCLIENTMETRICSA ncm;
        memset(&ncm, 0, sizeof ncm);
        ncm.cbSize = sizeof ncm;
        if (SystemParametersInfoA(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0))
            lf = ncm.lfMessageFont;
        else {
            lf.lfHeight = -MulDiv(8, 96, 72);
            lstrcpyA(lf.lfFaceName, "MS Sans Serif");
        }
    } else {
        lf.lfHeight = -MulDiv(hd->pointsize, 96, 72);
        lf.lfWeight = hd->ex ? hd->weight : FW_DONTCARE;
        lf.lfItalic = hd->ex ? hd->italic : 0;
        lf.lfCharSet = hd->ex ? hd->charset : DEFAULT_CHARSET;
        if (hd->face)
            user_w2a_buf(hd->face, -1, lf.lfFaceName, LF_FACESIZE);
        if (!lstrcmpiA(lf.lfFaceName, "MS Shell Dlg") || !lstrcmpiA(lf.lfFaceName, "MS Shell Dlg 2") ||
            !lstrcmpiA(lf.lfFaceName, "Helv") || !lf.lfFaceName[0])
            lstrcpyA(lf.lfFaceName, "MS Sans Serif");
    }
    HFONT f = CreateFontIndirectA(&lf);
    if (f) {
        *owned = TRUE;
        return f;
    }
    return (HFONT)GetStockObject(DEFAULT_GUI_FONT);
}

static HWND dlg_create(HINSTANCE inst, const void *tpl, HWND parent, DLGPROC proc, LPARAM param, BOOL unicode,
                       MODALREC *modal)
{
    if (!tpl) {
        SetLastError(ERROR_RESOURCE_DATA_NOT_FOUND);
        return NULL;
    }
    if (parent && !IsWindow(parent)) {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return NULL;
    }
    if (parent == GetDesktopWindow())
        parent = NULL;
    if (!inst)
        inst = GetModuleHandleA(NULL);

    DLGHDR hd;
    parse_header(tpl, &hd);
    DWORD style = hd.style, ex = hd.exstyle;
    BOOL child = (style & WS_CHILD) != 0;
    if (child && !parent) {
        SetLastError(ERROR_TLW_WITH_WSCHILD);
        return NULL;
    }
    if (style & DS_CONTROL) {
        style &= ~(WS_CAPTION | WS_SYSMENU);
        ex |= WS_EX_CONTROLPARENT;
    }
    if (style & DS_MODALFRAME)
        ex |= WS_EX_DLGMODALFRAME;
    if (style & DS_CONTEXTHELP)
        ex |= WS_EX_CONTEXTHELP;
    if ((style & DS_SYSMODAL) && !child)
        ex |= WS_EX_TOPMOST;

    BOOL own_font;
    HFONT font = template_font(&hd, &own_font);
    int xb, yb;
    if (!font || !font_base_units(font, &xb, &yb)) {
        LONG u = GetDialogBaseUnits();
        xb = LOWORD(u);
        yb = HIWORD(u);
    }

    HMENU menu = child ? NULL : load_template_menu(inst, hd.menu);
    RECT r = { 0, 0, MulDiv(hd.cx, xb, 4), MulDiv(hd.cy, yb, 8) };
    AdjustWindowRectEx(&r, style, menu != NULL, ex);
    int w = rect_w(&r), hgt = rect_h(&r);
    int x, y;
    if (hd.x == CW_DEFAULT16) {
        x = y = CW_USEDEFAULT;
    } else {
        RECT wa;
        SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0);
        if (!child && (style & DS_CENTER)) {
            x = wa.left + (rect_w(&wa) - w) / 2;
            y = wa.top + (rect_h(&wa) - hgt) / 2;
        } else if (!child && (style & DS_CENTERMOUSE)) {
            POINT pt;
            GetCursorPos(&pt);
            x = pt.x - w / 2;
            y = pt.y - hgt / 2;
        } else {
            /* the template places the client area */
            x = r.left + MulDiv(hd.x, xb, 4);
            y = r.top + MulDiv(hd.y, yb, 8);
            if (!child && !(style & DS_ABSALIGN) && parent) {
                POINT o = { 0, 0 };
                ClientToScreen(parent, &o);
                x += o.x;
                y += o.y;
            }
        }
        if (!child) {
            if (x + w > wa.right)
                x = wa.right - w;
            if (x < wa.left)
                x = wa.left;
            if (y + hgt > wa.bottom)
                y = wa.bottom - hgt;
            if (y < wa.top)
                y = wa.top;
        }
    }

    char clsbuf[256];
    const char *clsname = "#32770";
    if (hd.cls) {
        if (is_intresource((LPCSTR)hd.cls))
            clsname = (LPCSTR)hd.cls;
        else {
            user_w2a_buf(hd.cls, -1, clsbuf, sizeof clsbuf);
            clsname = clsbuf;
        }
    }
    char *title = hd.title ? dup_w2a(hd.title) : NULL;
    HWND h = CreateWindowExA(ex, clsname, title ? title : "", style & ~WS_VISIBLE, x, y, w, hgt, parent, menu, inst, NULL);
    if (title)
        HeapFree(heap(), 0, title);
    if (!h) {
        user_log("dialog: the dialog window (class '%s') could not be created",
                 is_intresource(clsname) ? "#atom" : clsname);
        if (menu)
            DestroyMenu(menu);
        if (own_font)
            DeleteObject(font);
        return NULL;
    }

    DLGINFO *di = dlg_info(h, TRUE);
    if (di) {
        di->font = font;
        di->owned_font = own_font ? font : NULL;
        di->xbase = xb;
        di->ybase = yb;
        di->unicode_proc = unicode;
        di->modal = modal;
        di->init = 1;
        di->tstyle = hd.style;
    }
    if (modal)
        modal->dlg = h;
    if (hd.helpid)
        SetWindowContextHelpId(h, hd.helpid);
    SetWindowLongA(h, DWL_DLGPROC, (LONG)(ULONG_PTR)proc);
    if (font)
        SendMessageA(h, WM_SETFONT, (WPARAM)font, 0);

    const WORD *p = hd.items;
    for (int i = 0; i < hd.nitems; i++) {
        DLGITEMREC it;
        p = parse_item(p, hd.ex, &it);
        if (!IsWindow(h))
            return NULL;
        di = dlg_info(h, FALSE);
        if (!create_item(h, inst, &it, font, xb, yb, di) && !(hd.style & DS_NOFAILCREATE)) {
            DestroyWindow(h);
            return NULL;
        }
    }
    if (!IsWindow(h))
        return NULL;

    HWND first = GetNextDlgTabItem(h, NULL, FALSE);
    if (!first)
        first = GetNextDlgGroupItem(h, NULL, FALSE);
    LRESULT init = SendMessageA(h, WM_INITDIALOG, (WPARAM)first, param);
    if (!IsWindow(h))
        return NULL;
    di = dlg_info(h, FALSE);
    if (init && (!(hd.style & DS_CONTROL) || (hd.style & WS_VISIBLE))) {
        /* the dialog procedure asked for the default focus */
        HWND f = GetNextDlgTabItem(h, NULL, FALSE);
        if (!f)
            f = GetNextDlgGroupItem(h, NULL, FALSE);
        if (f) {
            if (modal || child || (hd.style & WS_VISIBLE)) {
                dlg_set_focus(h, f, TRUE);
                if (di)
                    di->focus = f;
            } else if (di) {
                /* a hidden modeless dialog gets it when it is first activated */
                di->focus = f;
                di->focus_select = TRUE;
                dlg_update_default(h, f);
            }
        }
    } else {
        HWND f = GetFocus();
        if (f && IsChild(h, f)) {
            if (di)
                di->focus = f;
            dlg_update_default(h, control_of(h, f));
        } else
            dlg_update_default(h, NULL);
    }
    if (di)
        di->init = 0;
    if (!IsWindow(h))
        return NULL;
    /* a modal dialog's owner loses its input once the dialog is initialised */
    if (modal && !modal->ended && !modal->destroyed && modal->owner && modal->owner != h &&
        IsWindowEnabled(modal->owner)) {
        EnableWindow(modal->owner, FALSE);
        modal->owner_disabled = TRUE;
    }
    if ((hd.style & WS_VISIBLE) && !(di && di->ended) && !(modal && modal->ended) && IsWindow(h)) {
        ShowWindow(h, child ? SW_SHOW : SW_SHOWNORMAL);
        if (modal)
            UpdateWindow(h);
        if (!child && (hd.style & DS_SETFOREGROUND))
            SetForegroundWindow(h);
    }
    return h;
}

static const void *find_template(HINSTANCE inst, LPCSTR name, BOOL unicode)
{
    HRSRC r = unicode ? FindResourceW(inst, (LPCWSTR)name, (LPCWSTR)RT_DIALOG) : FindResourceA(inst, name, RT_DIALOG);
    if (!r) {
        SetLastError(ERROR_RESOURCE_NAME_NOT_FOUND);
        return NULL;
    }
    HGLOBAL g = LoadResource(inst, r);
    return g ? LockResource(g) : NULL;
}

/* ------------------------------------------------------------------ modeless */
HWND WINAPI CreateDialogIndirectParamA(HINSTANCE inst, LPCDLGTEMPLATEA tpl, HWND parent, DLGPROC proc, LPARAM param)
{
    return dlg_create(inst, tpl, parent, proc, param, FALSE, NULL);
}

HWND WINAPI CreateDialogIndirectParamW(HINSTANCE inst, LPCDLGTEMPLATEW tpl, HWND parent, DLGPROC proc, LPARAM param)
{
    return dlg_create(inst, tpl, parent, proc, param, TRUE, NULL);
}

/* flags != 0: the dialog procedure is ANSI */
HWND WINAPI CreateDialogIndirectParamAorW(HINSTANCE inst, LPCVOID tpl, HWND parent, DLGPROC proc, LPARAM param,
                                          DWORD flags)
{
    return dlg_create(inst, tpl, parent, proc, param, flags == 0, NULL);
}

HWND WINAPI CreateDialogParamA(HINSTANCE inst, LPCSTR name, HWND parent, DLGPROC proc, LPARAM param)
{
    if (!inst)
        inst = GetModuleHandleA(NULL);
    const void *t = find_template(inst, name, FALSE);
    return t ? dlg_create(inst, t, parent, proc, param, FALSE, NULL) : NULL;
}

HWND WINAPI CreateDialogParamW(HINSTANCE inst, LPCWSTR name, HWND parent, DLGPROC proc, LPARAM param)
{
    if (!inst)
        inst = GetModuleHandleA(NULL);
    const void *t = find_template(inst, (LPCSTR)name, TRUE);
    return t ? dlg_create(inst, t, parent, proc, param, TRUE, NULL) : NULL;
}

/* ------------------------------------------------------------------ modal */
/* the owner gets its input and the activation back; the dialog is hidden */
static void modal_release(MODALREC *rec)
{
    HWND dlg = rec->dlg, owner = rec->owner;
    BOOL was_active = dlg && GetActiveWindow() == dlg;
    if (rec->owner_disabled) {
        rec->owner_disabled = FALSE;
        if (owner && IsWindow(owner))
            EnableWindow(owner, TRUE);
    }
    if (dlg && IsWindow(dlg) && (GetWindowLongA(dlg, GWL_STYLE) & WS_VISIBLE))
        SetWindowPos(dlg, NULL, 0, 0, 0, 0,
                     SWP_HIDEWINDOW | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (was_active && owner && IsWindow(owner) && IsWindowVisible(owner) && GetActiveWindow() != owner)
        SetForegroundWindow(owner);
}

static void modal_loop(MODALREC *rec, BOOL unicode)
{
    HWND dlg = rec->dlg;
    DWORD style = GetWindowLongA(dlg, GWL_STYLE);
    DLGINFO *di = dlg_info(dlg, FALSE);
    DWORD tstyle = di ? di->tstyle : 0;
    BOOL shown = FALSE;
    QUEUE *q = queue_current();
    LOCK();
    if (q)
        q->modal++;
    UNLOCK();
    for (;;) {
        if (rec->ended || rec->destroyed || !IsWindow(dlg))
            break;
        MSG m;
        BOOL got = unicode ? PeekMessageW(&m, NULL, 0, 0, PM_REMOVE) : PeekMessageA(&m, NULL, 0, 0, PM_REMOVE);
        if (!got) {
            if (!shown) {
                /* first idle moment: the dialog appears */
                shown = TRUE;
                if (!(GetWindowLongA(dlg, GWL_STYLE) & WS_VISIBLE)) {
                    ShowWindow(dlg, (style & WS_CHILD) ? SW_SHOW : SW_SHOWNORMAL);
                    UpdateWindow(dlg);
                }
                if (tstyle & DS_SETFOREGROUND)
                    SetForegroundWindow(dlg);
                if (GetActiveWindow() == dlg) {
                    HWND f = GetFocus();
                    if (!f || (f != dlg && !IsChild(dlg, f)))
                        dlg_restore_focus(dlg, dlg_info(dlg, FALSE), TRUE);
                }
                continue;
            }
            if (!(tstyle & DS_NOIDLEMSG) && rec->owner && IsWindow(rec->owner))
                SendMessageA(rec->owner, WM_ENTERIDLE, MSGF_DIALOGBOX, (LPARAM)dlg);
            if (rec->ended || rec->destroyed || !IsWindow(dlg))
                break;
            BOOL r = unicode ? GetMessageW(&m, NULL, 0, 0) : GetMessageA(&m, NULL, 0, 0);
            if (r == -1)
                break;
            if (!r) {
                PostQuitMessage((int)m.wParam);
                break;
            }
        }
        if (m.message == WM_QUIT) {
            PostQuitMessage((int)m.wParam);
            break;
        }
        if (!IsWindow(dlg)) {
            TranslateMessage(&m);
            unicode ? DispatchMessageW(&m) : DispatchMessageA(&m);
            break;
        }
        if (!(unicode ? IsDialogMessageW(dlg, &m) : IsDialogMessageA(dlg, &m))) {
            TranslateMessage(&m);
            unicode ? DispatchMessageW(&m) : DispatchMessageA(&m);
        }
    }
    LOCK();
    if (q && q->modal > 0)
        q->modal--;
    UNLOCK();
}

static INT_PTR dlg_box(HINSTANCE inst, const void *tpl, HWND parent, DLGPROC proc, LPARAM param, BOOL unicode)
{
    if (!tpl)
        return -1;
    if (parent && !IsWindow(parent)) {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return -1;
    }
    if (parent == GetDesktopWindow())
        parent = NULL;
    MODALREC rec;
    memset(&rec, 0, sizeof rec);
    rec.owner = parent ? GetAncestor(parent, GA_ROOT) : NULL;
    HWND dlg = dlg_create(inst, tpl, parent, proc, param, unicode, &rec);
    if (!dlg) {
        modal_release(&rec);
        return -1;
    }
    rec.dlg = dlg;
    modal_loop(&rec, unicode);
    modal_release(&rec);
    if (!rec.destroyed && IsWindow(dlg)) {
        DLGINFO *di = dlg_info(dlg, FALSE);
        if (di)
            di->modal = NULL;
        DestroyWindow(dlg);
    }
    return rec.result;
}

INT_PTR WINAPI DialogBoxIndirectParamA(HINSTANCE inst, LPCDLGTEMPLATEA tpl, HWND parent, DLGPROC proc, LPARAM param)
{
    return dlg_box(inst, tpl, parent, proc, param, FALSE);
}

INT_PTR WINAPI DialogBoxIndirectParamW(HINSTANCE inst, LPCDLGTEMPLATEW tpl, HWND parent, DLGPROC proc, LPARAM param)
{
    return dlg_box(inst, tpl, parent, proc, param, TRUE);
}

/* flags != 0: the dialog procedure is ANSI */
INT_PTR WINAPI DialogBoxIndirectParamAorW(HINSTANCE inst, LPCVOID tpl, HWND parent, DLGPROC proc, LPARAM param,
                                          DWORD flags)
{
    return dlg_box(inst, tpl, parent, proc, param, flags == 0);
}

INT_PTR WINAPI DialogBoxParamA(HINSTANCE inst, LPCSTR name, HWND parent, DLGPROC proc, LPARAM param)
{
    if (!inst)
        inst = GetModuleHandleA(NULL);
    const void *t = find_template(inst, name, FALSE);
    return t ? dlg_box(inst, t, parent, proc, param, FALSE) : -1;
}

INT_PTR WINAPI DialogBoxParamW(HINSTANCE inst, LPCWSTR name, HWND parent, DLGPROC proc, LPARAM param)
{
    if (!inst)
        inst = GetModuleHandleA(NULL);
    const void *t = find_template(inst, (LPCSTR)name, TRUE);
    return t ? dlg_box(inst, t, parent, proc, param, TRUE) : -1;
}

BOOL WINAPI EndDialog(HWND dlg, INT_PTR result)
{
    DLGINFO *di = dlg_info(dlg, FALSE);
    if (!di) {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    di->ended = TRUE;
    di->result = result;
    MODALREC *rec = di->modal;
    if (rec) {
        rec->ended = TRUE;
        rec->result = result;
        modal_release(rec);
    } else if (!(GetWindowLongA(dlg, GWL_STYLE) & WS_CHILD) && IsWindowVisible(dlg)) {
        /* a modeless dialog ended this way is only hidden, as on Windows */
        SetWindowPos(dlg, NULL, 0, 0, 0, 0, SWP_HIDEWINDOW | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    PostMessageA(dlg, WM_NULL, 0, 0);   /* wake the modal loop */
    return TRUE;
}

/* ------------------------------------------------------------------ IsDialogMessage */
/* a DS_CONTROL child dialog hands the keyboard interface to the dialog around it */
static HWND dlg_root(HWND dlg)
{
    HWND r = dlg;
    for (int guard = 0; guard < 16; guard++) {
        DWORD st = GetWindowLongA(r, GWL_STYLE);
        if (!(st & WS_CHILD) || !(st & DS_CONTROL) || !is_dialog(r))
            break;
        HWND p = GetParent(r);
        if (!p || !is_dialog(p))
            break;
        r = p;
    }
    return r;
}

static void key_tab(HWND root, BOOL prev)
{
    if (is_dialog(root))
        SendMessageA(root, WM_NEXTDLGCTL, prev, 0);
    else
        dlg_next_control(root, prev, 0);
}

static void key_arrow(HWND root, HWND focus, BOOL prev)
{
    HWND cur = control_of(root, focus);
    HWND n = GetNextDlgGroupItem(root, cur ? cur : focus, prev);
    if (!n || n == cur)
        return;
    UINT code = dlg_code(n, 0, 0);
    dlg_set_focus(root, n, TRUE);
    /* moving into a radio button selects it */
    if ((code & DLGC_RADIOBUTTON) && IsWindow(n) && SendMessageA(n, BM_GETCHECK, 0, 0) != BST_CHECKED)
        SendMessageA(n, BM_CLICK, 0, 0);
}

static void key_escape(HWND root)
{
    HWND c = GetDlgItem(root, IDCANCEL);
    if (c && !IsWindowEnabled(c))
        return;
    SendMessageA(root, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), (LPARAM)c);
}

static void key_return(HWND root, HWND focus, UINT code)
{
    if (code & (DLGC_DEFPUSHBUTTON | DLGC_UNDEFPUSHBUTTON)) {
        /* the focused push button */
        HWND b = control_of(root, focus);
        if (!b)
            b = focus;
        if (IsWindowEnabled(b)) {
            HWND p = GetParent(b);
            SendMessageA(p ? p : root, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(b), BN_CLICKED), (LPARAM)b);
        }
        return;
    }
    LRESULT d = SendMessageA(root, DM_GETDEFID, 0, 0);
    if (HIWORD(d) == DC_HASDEFID) {
        UINT id = LOWORD(d);
        HWND b = find_id(root, id);
        if (b && !IsWindowEnabled(b)) {
            MessageBeep(0);
            return;
        }
        HWND p = b ? GetParent(b) : NULL;
        SendMessageA(p ? p : root, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), (LPARAM)b);
        return;
    }
    HWND ok = GetDlgItem(root, IDOK);
    if (ok && !IsWindowEnabled(ok))
        return;
    SendMessageA(root, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), (LPARAM)ok);
}

/* the mnemonic of a label: the character after an unpaired '&' */
static char mnemonic_of(const char *s)
{
    for (; *s; s++)
        if (*s == '&') {
            if (s[1] == '&') {
                s++;
                continue;
            }
            return up_char(s[1]);
        }
    return 0;
}

/* Alt+letter anywhere, a plain letter when the focused control does not want
 * characters: find the button or label with that mnemonic, starting after the
 * focused control so repeated presses cycle */
static BOOL key_mnemonic(HWND root, HWND focus, char ch)
{
    if ((BYTE)ch <= ' ')
        return FALSE;
    ch = up_char(ch);
    CTLLIST l;
    cl_init(&l);
    cl_collect(&l, root, 0);
    BOOL done = FALSE;
    int n = l.n;
    HWND cur = focus ? cl_control_of(&l, root, focus) : NULL;
    int start = cur ? cl_find(&l, cur) : -1;
    if (start < 0)
        start = n - 1;
    char text[256];
    for (int k = 1; k <= n && !done; k++) {
        HWND c = l.h[(start + k) % n];
        if (!ctl_usable(root, c))
            continue;
        UINT code = dlg_code(c, 0, 0);
        if (!(code & (DLGC_BUTTON | DLGC_STATIC)))
            continue;
        if ((code & DLGC_STATIC) && (GetWindowLongA(c, GWL_STYLE) & SS_NOPREFIX) && is_class(c, "Static"))
            continue;
        if (!GetWindowTextA(c, text, sizeof text) || mnemonic_of(text) != ch)
            continue;
        done = TRUE;
        if (code & DLGC_STATIC) {
            /* a label: the next control that takes the focus */
            HWND t = GetNextDlgTabItem(root, c, FALSE);
            if (t)
                dlg_set_focus(root, t, TRUE);
        } else
            SendMessageA(c, BM_CLICK, 0, 0);
    }
    cl_free(&l);
    return done;
}

static char msg_char(const MSG *m, BOOL unicode)
{
    if (!unicode)
        return (char)m->wParam;
    WCHAR w = (WCHAR)m->wParam;
    char c = 0;
    if (WideCharToMultiByte(CP_ACP, 0, &w, 1, &c, 1, NULL, NULL) != 1)
        return 0;
    return c;
}

static BOOL is_dialog_message(HWND dlg, LPMSG m, BOOL unicode)
{
    if (!m)
        return FALSE;
    if (unicode ? CallMsgFilterW(m, MSGF_DIALOGBOX) : CallMsgFilterA(m, MSGF_DIALOGBOX))
        return TRUE;
    if (!dlg || !m->hwnd || !IsWindow(dlg))
        return FALSE;
    if (m->hwnd != dlg && !IsChild(dlg, m->hwnd))
        return FALSE;
    HWND root = dlg_root(dlg);
    HWND before = GetFocus();
    BOOL eaten = FALSE;
    switch (m->message) {
    case WM_KEYDOWN: {
        UINT code = dlg_code(m->hwnd, m->wParam, (LPARAM)m);
        if (code & DLGC_WANTMESSAGE)
            break;
        switch (m->wParam) {
        case VK_TAB:
            if (code & DLGC_WANTTAB)
                break;
            key_tab(root, GetKeyState(VK_SHIFT) < 0);
            eaten = TRUE;
            break;
        case VK_LEFT:
        case VK_UP:
        case VK_RIGHT:
        case VK_DOWN:
            if (code & DLGC_WANTARROWS)
                break;
            key_arrow(root, m->hwnd, m->wParam == VK_LEFT || m->wParam == VK_UP);
            eaten = TRUE;
            break;
        case VK_ESCAPE:
        case VK_CANCEL:
            key_escape(root);
            eaten = TRUE;
            break;
        case VK_RETURN:
        case VK_EXECUTE:
            key_return(root, m->hwnd, code);
            eaten = TRUE;
            break;
        }
        break;
    }
    case WM_CHAR: {
        UINT code = dlg_code(m->hwnd, m->wParam, (LPARAM)m);
        if (code & (DLGC_WANTCHARS | DLGC_WANTMESSAGE))
            break;
        if (m->wParam == '\t' && (code & DLGC_WANTTAB))
            break;
        eaten = key_mnemonic(root, m->hwnd, msg_char(m, unicode));
        break;
    }
    case WM_SYSCHAR:
        eaten = key_mnemonic(root, m->hwnd, msg_char(m, unicode));
        break;
    }
    if (!eaten) {
        TranslateMessage(m);
        if (unicode)
            DispatchMessageW(m);
        else
            DispatchMessageA(m);
    }
    /* the default push button follows focus changes made by clicks too */
    HWND after = GetFocus();
    if (after != before && after && IsWindow(root) && IsChild(root, after))
        dlg_update_default(root, control_of(root, after));
    return TRUE;
}

BOOL WINAPI IsDialogMessageA(HWND dlg, LPMSG m) { return is_dialog_message(dlg, m, FALSE); }
BOOL WINAPI IsDialogMessageW(HWND dlg, LPMSG m) { return is_dialog_message(dlg, m, TRUE); }

/* ------------------------------------------------------------------ controls by id */
HWND WINAPI GetDlgItem(HWND dlg, int id)
{
    HWND loose = NULL;
    for (HWND c = GetWindow(dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        LONG cid = GetWindowLongA(c, GWL_ID);
        if (cid == id)
            return c;
        /* IDC_STATIC (-1) against a 16-bit template id of 0xFFFF */
        if (!loose && id < 0 && id >= -32768 && cid == (id & 0xFFFF))
            loose = c;
    }
    if (!loose && dlg)
        SetLastError(ERROR_CONTROL_ID_NOT_FOUND);
    return loose;
}

int WINAPI GetDlgCtrlID(HWND h)
{
    if (!IsWindow(h)) {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return 0;
    }
    if (!(GetWindowLongA(h, GWL_STYLE) & WS_CHILD))
        return 0;
    return GetWindowLongA(h, GWL_ID);
}

LRESULT WINAPI SendDlgItemMessageA(HWND dlg, int id, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND c = GetDlgItem(dlg, id);
    return c ? SendMessageA(c, msg, wp, lp) : 0;
}

LRESULT WINAPI SendDlgItemMessageW(HWND dlg, int id, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND c = GetDlgItem(dlg, id);
    return c ? SendMessageW(c, msg, wp, lp) : 0;
}

BOOL WINAPI SetDlgItemTextA(HWND dlg, int id, LPCSTR s)
{
    HWND c = GetDlgItem(dlg, id);
    return c ? SetWindowTextA(c, s) : FALSE;
}

BOOL WINAPI SetDlgItemTextW(HWND dlg, int id, LPCWSTR s)
{
    HWND c = GetDlgItem(dlg, id);
    return c ? SetWindowTextW(c, s) : FALSE;
}

UINT WINAPI GetDlgItemTextA(HWND dlg, int id, LPSTR buf, int n)
{
    if (!buf || n <= 0)
        return 0;
    buf[0] = 0;
    HWND c = GetDlgItem(dlg, id);
    return c ? (UINT)GetWindowTextA(c, buf, n) : 0;
}

UINT WINAPI GetDlgItemTextW(HWND dlg, int id, LPWSTR buf, int n)
{
    if (!buf || n <= 0)
        return 0;
    buf[0] = 0;
    HWND c = GetDlgItem(dlg, id);
    return c ? (UINT)GetWindowTextW(c, buf, n) : 0;
}

BOOL WINAPI SetDlgItemInt(HWND dlg, int id, UINT value, BOOL sign)
{
    char buf[16], *p = buf + sizeof buf;
    BOOL neg = sign && (int)value < 0;
    unsigned v = neg ? 0u - value : value;
    *--p = 0;
    do {
        *--p = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    if (neg)
        *--p = '-';
    return SetDlgItemTextA(dlg, id, p);
}

UINT WINAPI GetDlgItemInt(HWND dlg, int id, BOOL *ok, BOOL sign)
{
    char buf[64];
    if (ok)
        *ok = FALSE;
    HWND c = GetDlgItem(dlg, id);
    if (!c || !GetWindowTextA(c, buf, sizeof buf))
        return 0;
    const char *s = buf;
    while (*s == ' ' || *s == '\t')
        s++;
    BOOL neg = FALSE;
    if (sign && (*s == '-' || *s == '+'))
        neg = *s++ == '-';
    if (*s < '0' || *s > '9')
        return 0;
    unsigned long long v = 0;
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (unsigned)(*s++ - '0');
        if (v > 0xFFFFFFFFull)
            return 0;
    }
    while (*s == ' ' || *s == '\t')
        s++;
    if (*s)
        return 0;
    if (sign) {
        if (neg ? v > 0x80000000ull : v > 0x7FFFFFFFull)
            return 0;
        if (ok)
            *ok = TRUE;
        return neg ? (UINT)(0u - (UINT)v) : (UINT)v;
    }
    if (ok)
        *ok = TRUE;
    return (UINT)v;
}

BOOL WINAPI CheckDlgButton(HWND dlg, int id, UINT check)
{
    HWND c = GetDlgItem(dlg, id);
    if (!c)
        return FALSE;
    SendMessageA(c, BM_SETCHECK, check, 0);
    return TRUE;
}

UINT WINAPI IsDlgButtonChecked(HWND dlg, int id)
{
    HWND c = GetDlgItem(dlg, id);
    return c ? (UINT)SendMessageA(c, BM_GETCHECK, 0, 0) : 0;
}

BOOL WINAPI CheckRadioButton(HWND dlg, int first, int last, int check)
{
    BOOL any = FALSE;
    for (HWND c = GetWindow(dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        int id = GetWindowLongA(c, GWL_ID);
        if (id < first || id > last)
            continue;
        SendMessageA(c, BM_SETCHECK, id == check ? BST_CHECKED : BST_UNCHECKED, 0);
        any = TRUE;
    }
    return any;
}

BOOL WINAPI MapDialogRect(HWND dlg, LPRECT r)
{
    if (!r)
        return FALSE;
    int xb, yb;
    DLGINFO *di = dlg_info(dlg, FALSE);
    if (di) {
        xb = di->xbase;
        yb = di->ybase;
    } else {
        if (!IsWindow(dlg)) {
            SetLastError(ERROR_INVALID_WINDOW_HANDLE);
            return FALSE;
        }
        LONG u = GetDialogBaseUnits();
        xb = LOWORD(u);
        yb = HIWORD(u);
    }
    r->left = MulDiv(r->left, xb, 4);
    r->right = MulDiv(r->right, xb, 4);
    r->top = MulDiv(r->top, yb, 8);
    r->bottom = MulDiv(r->bottom, yb, 8);
    return TRUE;
}

/* ------------------------------------------------------------------ in-memory templates
 * A tiny builder for the dialogs USER makes itself (message boxes, the MDI
 * "More Windows" list). Strings are ANSI and stored as Unicode, like any
 * template. The handle is opaque to the callers in msgbox.c and mdi.c. */
typedef struct TPLBUF {
    WORD *w;
    int n, cap;
    BOOL bad;
} TPLBUF;

static void tb_put(TPLBUF *t, WORD v)
{
    if (t->bad)
        return;
    if (t->n == t->cap) {
        int nc = t->cap ? t->cap * 2 : 256;
        WORD *nw = t->w ? HeapReAlloc(heap(), 0, t->w, nc * sizeof(WORD)) : HeapAlloc(heap(), 0, nc * sizeof(WORD));
        if (!nw) {
            t->bad = TRUE;
            return;
        }
        t->w = nw;
        t->cap = nc;
    }
    t->w[t->n++] = v;
}

static void tb_dword(TPLBUF *t, DWORD v)
{
    tb_put(t, LOWORD(v));
    tb_put(t, HIWORD(v));
}

static void tb_str(TPLBUF *t, const char *s)
{
    for (; s && *s; s++) {
        WCHAR u = 0;
        MultiByteToWideChar(CP_ACP, 0, s, 1, &u, 1);
        tb_put(t, u);
    }
    tb_put(t, 0);
}

void *dlgtpl_begin(DWORD style, DWORD exstyle, int x, int y, int cx, int cy, const char *title, int pointsize,
                   const char *face)
{
    TPLBUF *t = HeapAlloc(heap(), HEAP_ZERO_MEMORY, sizeof *t);
    if (!t)
        return NULL;
    tb_dword(t, style);
    tb_dword(t, exstyle);
    tb_put(t, 0);               /* item count, word 4 */
    tb_put(t, (WORD)x);
    tb_put(t, (WORD)y);
    tb_put(t, (WORD)cx);
    tb_put(t, (WORD)cy);
    tb_put(t, 0);               /* no menu */
    tb_put(t, 0);               /* the dialog class */
    tb_str(t, title ? title : "");
    if (style & DS_SETFONT) {
        tb_put(t, (WORD)pointsize);
        tb_str(t, face ? face : "");
    }
    if (t->bad) {
        if (t->w)
            HeapFree(heap(), 0, t->w);
        HeapFree(heap(), 0, t);
        return NULL;
    }
    return t;
}

/* cls: a class name or MAKEINTRESOURCE(0x80..0x85) */
BOOL dlgtpl_item(void *h, DWORD style, DWORD exstyle, int x, int y, int cx, int cy, WORD id, const char *cls,
                 const char *title)
{
    TPLBUF *t = h;
    if (!t || t->bad)
        return FALSE;
    if (t->n & 1)
        tb_put(t, 0);           /* items start on a DWORD boundary */
    tb_dword(t, style);
    tb_dword(t, exstyle);
    tb_put(t, (WORD)x);
    tb_put(t, (WORD)y);
    tb_put(t, (WORD)cx);
    tb_put(t, (WORD)cy);
    tb_put(t, id);
    if (is_intresource(cls)) {
        tb_put(t, 0xFFFF);
        tb_put(t, (WORD)(ULONG_PTR)cls);
    } else
        tb_str(t, cls);
    tb_str(t, title ? title : "");
    tb_put(t, 0);               /* no creation data */
    if (t->bad)
        return FALSE;
    t->w[4]++;
    return TRUE;
}

const void *dlgtpl_data(void *h)
{
    TPLBUF *t = h;
    return t && !t->bad ? t->w : NULL;
}

void dlgtpl_free(void *h)
{
    TPLBUF *t = h;
    if (!t)
        return;
    if (t->w)
        HeapFree(heap(), 0, t->w);
    HeapFree(heap(), 0, t);
}
