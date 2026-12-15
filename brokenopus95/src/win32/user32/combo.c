/* The COMBOBOX control and the combo side of its list, "ComboLBox".
 *
 * Design
 *  - State is a CB block from the owner process heap in window slot 0 (USER32
 *    globals are shared by every process, so none of it may be static).
 *  - Three kinds: CBS_SIMPLE (edit on top, list child always visible below),
 *    CBS_DROPDOWN (edit + button, popup list) and CBS_DROPDOWNLIST (a drawn
 *    selection field + button, popup list).
 *  - Windows 95 look: the combo draws its own 2-pixel sunken edge inside its
 *    client area; the arrow is DrawFrameControl(DFC_SCROLL,
 *    DFCS_SCROLLCOMBOBOX), pushed while the mouse holds it.  The field is
 *    field_ih + 6 pixels tall: edge, a 1-pixel margin, the item area.
 *  - Drop-down geometry: the window is always exactly the field.  The height
 *    the application asks for (at creation, or later through MoveWindow /
 *    SetWindowPos, caught in WM_WINDOWPOSCHANGING) minus the field is kept as
 *    drop_h, the dropped list's height, and the window is held to the field.
 *  - The list is a "ComboLBox": a WS_POPUP|WS_BORDER topmost tool window for
 *    the drop-down kinds (owned by the combo's top-level window, so the combo
 *    destroys it itself) and a WS_CHILD for CBS_SIMPLE.  It is created with
 *    the combo as parent/owner; ComboLBoxWndProcA records the combo in window
 *    slot 4 at WM_NCCREATE, which listbox.c reads at WM_CREATE to answer
 *    owner-draw and colour messages as the combo.  All item storage, drawing,
 *    keyboard movement and type-ahead are the list box's; the combo talks to
 *    it with LB_ messages and hears back through LBN_ notifications.
 *  - While dropped, the list holds the mouse capture.  ComboLBoxWndProcA then
 *    does the combo part: hot tracking (LB_SETCURSEL, which notifies nobody),
 *    accept on button-up over an item, close on a click outside, drag from the
 *    button into the list, auto-scroll while dragging past its ends, and its
 *    own scroll bar (tracked through the non-client code, then the capture is
 *    taken back).  Losing the capture or the focus closes the list.
 *  - Selection bookkeeping: 'committed' is the selection last reported with
 *    CBN_SELCHANGE.  Keyboard moves report at once; mouse hot tracking reports
 *    when the list closes with a choice; a cancelled drop puts the
 *    uncommitted highlight back.
 *  - The edit child (id 1001) is subclassed so the keys that belong to the
 *    combo (F4, Alt+Up/Down, Up/Down/PgUp/PgDn, Enter/Esc while dropped) and
 *    its focus changes reach the combo without changing the edit control.
 */
#include "user.h"

#define CB_EDIT_ID 1001
#define CB_LIST_ID 1000
#define CB_EDGE 2                   /* the sunken client edge */
#define CB_LIST_BORDER 2            /* WS_BORDER, both sides */
#define CBL_SCROLL_TIMER 0x4342     /* drop-down: drag past the ends */
#define CBL_SCROLL_RATE 60

enum { CBK_SIMPLE, CBK_DROPDOWN, CBK_LIST };
enum { CLOSE_OK, CLOSE_CANCEL, CLOSE_QUIET };

typedef struct CB {
    HWND self, parent, edit, list;
    UINT id;
    DWORD style;
    int kind;
    HFONT font;
    int font_h;
    int field_ih;               /* the selection field's item height (CB_SETITEMHEIGHT -1) */
    int field_h;                /* client height of the field: field_ih + 2 + 2 * CB_EDGE */
    int drop_h;                 /* the dropped list's total height */
    int drop_w;                 /* CB_SETDROPPEDWIDTH */
    RECT btn;                   /* client coordinates */
    RECT text;                  /* the item area: edit rectangle / drawn face */
    WNDPROC edit_proc;
    BOOL dropped;
    BOOL extui;
    BOOL focus;                 /* the combo (or its edit) has the focus */
    BOOL btn_down;              /* the arrow is drawn pushed */
    BOOL drag;                  /* the button is still held since the list dropped */
    BOOL list_down;             /* the button went down inside the dropped list */
    BOOL entered;               /* ...and the pointer has been inside the list since */
    BOOL sbtrack;               /* the dropped list's scroll bar is being tracked */
    BOOL timer_on;
    BOOL setting;               /* the combo is setting the edit text itself */
    BOOL in_size;
    int committed;
    int wheel;
} CB;

/* ------------------------------------------------------------------ helpers */
static CB *cb_get(HWND h) { return (CB *)GetWindowLongA(h, 0); }
static BOOL cb_alive(HWND h, CB *cb) { return IsWindow(h) && cb_get(h) == cb; }
static void *cb_zalloc(DWORD n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n); }
static void cb_mfree(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}
static BOOL cb_od(CB *cb) { return (cb->style & (CBS_OWNERDRAWFIXED | CBS_OWNERDRAWVARIABLE)) != 0; }
static BOOL cb_has_str(CB *cb) { return !cb_od(cb) || (cb->style & CBS_HASSTRINGS); }

static LRESULT lbsend(CB *cb, UINT m, WPARAM wp, LPARAM lp)
{
    return cb->list ? SendMessageA(cb->list, m, wp, lp) : LB_ERR;
}

static int cb_cursel(CB *cb) { return (int)lbsend(cb, LB_GETCURSEL, 0, 0); }

static BOOL cb_notify(CB *cb, UINT code)
{
    HWND h = cb->self;
    if (cb->parent)
        SendMessageA(cb->parent, WM_COMMAND, MAKEWPARAM(cb->id, code), (LPARAM)h);
    return cb_alive(h, cb);
}

/* the item's text in a heap block (NULL: none) */
static char *cb_item_text(CB *cb, int i)
{
    if (i < 0 || !cb_has_str(cb))
        return NULL;
    int n = (int)lbsend(cb, LB_GETTEXTLEN, i, 0);
    if (n < 0)
        return NULL;
    char *t = HeapAlloc(GetProcessHeap(), 0, n + 1);
    if (!t)
        return NULL;
    int got = (int)lbsend(cb, LB_GETTEXT, i, (LPARAM)t);
    t[got >= 0 && got <= n ? got : 0] = 0;
    return t;
}

/* CBS_UPPERCASE / CBS_LOWERCASE for the list's strings (Windows-1252) */
static void cb_case(char *s, BOOL upper)
{
    for (; *s; s++) {
        BYTE c = (BYTE)*s;
        if (upper) {
            if ((c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7))
                *s = (char)(c - 0x20);
        } else {
            if ((c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7))
                *s = (char)(c + 0x20);
        }
    }
}

static int cb_font_height(CB *cb)
{
    TEXTMETRICA tm;
    int h = 16;
    HDC dc = GetDC(cb->self);
    if (dc) {
        HGDIOBJ old = SelectObject(dc, cb->font ? (HGDIOBJ)cb->font : GetStockObject(SYSTEM_FONT));
        if (GetTextMetricsA(dc, &tm))
            h = tm.tmHeight;
        SelectObject(dc, old);
        ReleaseDC(cb->self, dc);
    }
    return h > 0 ? h : 16;
}

static void cb_set_field_ih(CB *cb, int ih)
{
    if (ih < 1)
        ih = 1;
    if (ih > 255)
        ih = 255;
    cb->field_ih = ih;
    cb->field_h = ih + 2 + 2 * CB_EDGE;
}

/* the selection field's height: the font's, or the owner's answer for item -1 */
static void cb_measure_field(CB *cb)
{
    cb->font_h = cb_font_height(cb);
    int ih = cb->font_h + 2;
    if (cb_od(cb) && cb->parent) {
        MEASUREITEMSTRUCT mis;
        RECT r;
        GetClientRect(cb->self, &r);
        mis.CtlType = ODT_COMBOBOX;
        mis.CtlID = cb->id;
        mis.itemID = (UINT)-1;
        mis.itemWidth = r.right;
        mis.itemHeight = cb->font_h;
        mis.itemData = 0;
        SendMessageA(cb->parent, WM_MEASUREITEM, cb->id, (LPARAM)&mis);
        ih = (int)mis.itemHeight;
    }
    cb_set_field_ih(cb, ih);
}

/* ------------------------------------------------------------------ geometry */
static void cb_layout(CB *cb)
{
    RECT c;
    GetClientRect(cb->self, &c);
    int w = c.right;
    if (cb->kind == CBK_SIMPLE) {
        SetRectEmpty(&cb->btn);
        SetRect(&cb->text, CB_EDGE + 1, CB_EDGE + 1, w - CB_EDGE - 1, cb->field_h - CB_EDGE - 1);
        if (cb->list) {
            int lh = c.bottom - cb->field_h;
            SetWindowPos(cb->list, NULL, 0, cb->field_h, w, lh > 0 ? lh : 0, SWP_NOZORDER | SWP_NOACTIVATE);
        }
    } else {
        RECT in;
        int bw = GetSystemMetrics(SM_CXVSCROLL);
        SetRect(&in, CB_EDGE, CB_EDGE, w - CB_EDGE, c.bottom - CB_EDGE);
        if (in.right < in.left)
            in.right = in.left;
        if (bw > in.right - in.left)
            bw = in.right - in.left;
        SetRect(&cb->btn, in.right - bw, in.top, in.right, in.bottom);
        SetRect(&cb->text, in.left + 1, in.top + 1, cb->btn.left - 1, in.bottom - 1);
    }
    if (cb->text.right < cb->text.left)
        cb->text.right = cb->text.left;
    if (cb->text.bottom < cb->text.top)
        cb->text.bottom = cb->text.top;
    if (cb->edit)
        SetWindowPos(cb->edit, NULL, cb->text.left, cb->text.top, cb->text.right - cb->text.left,
                     cb->text.bottom - cb->text.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

static int cb_nc_height(CB *cb)
{
    RECT wr, cr;
    GetWindowRect(cb->self, &wr);
    GetClientRect(cb->self, &cr);
    return (wr.bottom - wr.top) - cr.bottom;
}

/* drop-down kinds: the window is exactly the field */
static void cb_fix_height(CB *cb)
{
    if (cb->kind == CBK_SIMPLE)
        return;
    RECT wr;
    GetWindowRect(cb->self, &wr);
    int want = cb->field_h + cb_nc_height(cb);
    if (wr.bottom - wr.top == want)
        return;
    cb->in_size = TRUE;
    SetWindowPos(cb->self, NULL, 0, 0, wr.right - wr.left, want, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    cb->in_size = FALSE;
}

static int cb_drop_width(CB *cb)
{
    RECT wr;
    GetWindowRect(cb->self, &wr);
    int w = wr.right - wr.left;
    return cb->drop_w > w ? cb->drop_w : w;
}

/* a list height holding whole items (unless CBS_NOINTEGRALHEIGHT) */
static int cb_list_height(CB *cb, int avail, int ih)
{
    if (avail < ih + CB_LIST_BORDER)
        avail = ih + CB_LIST_BORDER;
    if (!(cb->style & (CBS_NOINTEGRALHEIGHT | CBS_OWNERDRAWVARIABLE)))
        avail = (avail - CB_LIST_BORDER) / ih * ih + CB_LIST_BORDER;
    return avail;
}

/* ------------------------------------------------------------------ the field */
static void cb_set_edit(CB *cb, const char *s, BOOL select)
{
    if (!cb->edit)
        return;
    cb->setting = TRUE;
    SetWindowTextA(cb->edit, s ? s : "");
    cb->setting = FALSE;
    if (select)
        SendMessageA(cb->edit, EM_SETSEL, 0, -1);
}

/* show item i in the field: the edit's text, or a repaint of the drawn face */
static void cb_update_field(CB *cb, int i, BOOL select)
{
    if (cb->edit) {
        char *t = cb_item_text(cb, i);
        cb_set_edit(cb, t ? t : "", select);
        cb_mfree(t);
    } else {
        InvalidateRect(cb->self, NULL, FALSE);
    }
}

/* the list follows what is typed (CBS_SIMPLE, or a drop-down while open) */
static void cb_sync_list(CB *cb)
{
    if (!cb->edit || !cb_has_str(cb))
        return;
    int n = GetWindowTextLengthA(cb->edit);
    char *t = HeapAlloc(GetProcessHeap(), 0, n + 1);
    if (!t)
        return;
    GetWindowTextA(cb->edit, t, n + 1);
    int i = t[0] ? (int)lbsend(cb, LB_FINDSTRING, (WPARAM)-1, (LPARAM)t) : -1;
    cb_mfree(t);
    if (i != cb_cursel(cb))
        lbsend(cb, LB_SETCURSEL, i, 0);
}

/* ------------------------------------------------------------------ drop-down */
static void cbl_timer(CB *cb, BOOL on)
{
    if (!cb->list)
        return;
    if (on && !cb->timer_on) {
        SetTimer(cb->list, CBL_SCROLL_TIMER, CBL_SCROLL_RATE, NULL);
        cb->timer_on = TRUE;
    } else if (!on && cb->timer_on) {
        KillTimer(cb->list, CBL_SCROLL_TIMER);
        cb->timer_on = FALSE;
    }
}

static void cb_button_up(CB *cb)
{
    if (!cb->btn_down)
        return;
    cb->btn_down = FALSE;
    InvalidateRect(cb->self, &cb->btn, FALSE);
}

static void cb_close(CB *cb, int mode)
{
    HWND h = cb->self;
    if (!cb->dropped)
        return;
    cb->dropped = FALSE;
    cbl_timer(cb, FALSE);
    cb->drag = cb->list_down = cb->entered = FALSE;
    cb_button_up(cb);
    if (mode == CLOSE_CANCEL && cb_cursel(cb) != cb->committed)
        lbsend(cb, LB_SETCURSEL, cb->committed, 0);     /* the highlight goes back */
    if (mode == CLOSE_OK && !cb_notify(cb, CBN_SELENDOK))
        return;
    if (mode == CLOSE_CANCEL && !cb_notify(cb, CBN_SELENDCANCEL))
        return;
    if (cb->list) {
        SetWindowPos(cb->list, NULL, 0, 0, 0, 0,
                     SWP_HIDEWINDOW | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        if (GetCapture() == cb->list)
            ReleaseCapture();
    }
    InvalidateRect(h, NULL, FALSE);
    int cur = cb_cursel(cb);
    BOOL changed = mode == CLOSE_OK && cur != cb->committed;
    if (changed && (cur >= 0 || !cb->edit))     /* never wipe typed text that matched nothing */
        cb_update_field(cb, cur, cb->focus);
    if (!cb_notify(cb, CBN_CLOSEUP))
        return;
    if (changed) {
        cb->committed = cur;
        cb_notify(cb, CBN_SELCHANGE);
    }
}

static void cb_drop(CB *cb)
{
    HWND h = cb->self;
    if (cb->dropped || cb->kind == CBK_SIMPLE || !cb->list)
        return;
    if (!cb_notify(cb, CBN_DROPDOWN) || cb->dropped)
        return;
    RECT wr, area;
    GetWindowRect(h, &wr);
    if (!SystemParametersInfoA(SPI_GETWORKAREA, 0, &area, 0) || IsRectEmpty(&area))
        SetRect(&area, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    int ih = (int)lbsend(cb, LB_GETITEMHEIGHT, 0, 0);
    if (ih <= 0)
        ih = cb->font_h;
    int w = cb_drop_width(cb), lh = cb_list_height(cb, cb->drop_h, ih);
    int x = wr.left, y = wr.bottom;
    /* below the field if it fits, else above if that has more room; clipped to the work area */
    if (y + lh > area.bottom) {
        int below = area.bottom - wr.bottom, above = wr.top - area.top;
        if (above >= lh || above > below) {
            if (lh > above)
                lh = cb_list_height(cb, above, ih);
            y = wr.top - lh;
        } else {
            lh = cb_list_height(cb, below, ih);
        }
    }
    if (x + w > area.right)
        x = area.right - w;
    if (x < area.left)
        x = area.left;
    cb->committed = cb_cursel(cb);
    cb->drag = cb->list_down = cb->entered = FALSE;
    SetWindowPos(cb->list, HWND_TOPMOST, x, y, w, lh, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (!cb_alive(h, cb))
        return;
    cb->dropped = TRUE;
    if (cb->committed >= 0) {
        lbsend(cb, LB_SETTOPINDEX, cb->committed, 0);
        lbsend(cb, LB_SETCURSEL, cb->committed, 0);
    } else {
        lbsend(cb, LB_SETTOPINDEX, 0, 0);
    }
    InvalidateRect(h, NULL, FALSE);
    SetCapture(cb->list);
}

static void cb_toggle(CB *cb)
{
    if (cb->dropped)
        cb_close(cb, CLOSE_OK);
    else
        cb_drop(cb);
}

/* ------------------------------------------------------------------ focus */
static void cb_focus_in(CB *cb)
{
    if (cb->focus)
        return;
    cb->focus = TRUE;
    if (cb->edit)
        SendMessageA(cb->edit, EM_SETSEL, 0, -1);
    else
        InvalidateRect(cb->self, NULL, FALSE);
    cb_notify(cb, CBN_SETFOCUS);
}

static void cb_focus_out(CB *cb, HWND to)
{
    HWND h = cb->self;
    if (!cb->focus)
        return;
    if (to && (to == h || to == cb->edit || to == cb->list))
        return;
    cb->focus = FALSE;
    if (cb->dropped) {
        cb_close(cb, CLOSE_CANCEL);
        if (!cb_alive(h, cb))
            return;
    }
    if (!cb->edit)
        InvalidateRect(h, NULL, FALSE);
    cb_notify(cb, CBN_KILLFOCUS);
}

/* ------------------------------------------------------------------ keyboard */
/* a movement key for the list: it moves its selection and reports LBN_SELCHANGE */
static void cb_list_key(CB *cb, UINT vk)
{
    if (cb->edit && !cb->dropped && cb_has_str(cb)) {
        /* start from the item the edit names, when it names one */
        int n = GetWindowTextLengthA(cb->edit);
        char *t = HeapAlloc(GetProcessHeap(), 0, n + 1);
        if (t) {
            GetWindowTextA(cb->edit, t, n + 1);
            int i = t[0] ? (int)lbsend(cb, LB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)t) : -1;
            cb_mfree(t);
            if (i >= 0 && i != cb_cursel(cb)) {
                lbsend(cb, LB_SETCURSEL, i, 0);
                cb->committed = i;
            }
        }
    }
    /* straight to the list engine: ComboLBoxWndProcA's own WM_KEYDOWN comes back here */
    if (cb->list)
        ListBoxWndProcA(cb->list, WM_KEYDOWN, vk, 0);
}

/* TRUE when the key was the combo's */
static BOOL cb_key(CB *cb, UINT vk, BOOL alt)
{
    if (alt) {
        if (vk != VK_DOWN && vk != VK_UP)
            return FALSE;
        cb_toggle(cb);
        return TRUE;
    }
    switch (vk) {
    case VK_F4:
        if (cb->extui || cb->kind == CBK_SIMPLE)
            return FALSE;
        cb_toggle(cb);
        return TRUE;
    case VK_RETURN:
        if (!cb->dropped)
            return FALSE;
        cb_close(cb, CLOSE_OK);
        return TRUE;
    case VK_ESCAPE:
        if (!cb->dropped)
            return FALSE;
        cb_close(cb, CLOSE_CANCEL);
        return TRUE;
    case VK_DOWN:
        if (cb->extui && !cb->dropped && cb->kind != CBK_SIMPLE) {
            cb_drop(cb);
            return TRUE;
        }
        cb_list_key(cb, vk);
        return TRUE;
    case VK_UP:
    case VK_PRIOR:
    case VK_NEXT:
        cb_list_key(cb, vk);
        return TRUE;
    case VK_HOME:
    case VK_END:
        if (cb->edit && !cb->dropped)
            return FALSE;       /* the edit's caret */
        cb_list_key(cb, vk);
        return TRUE;
    case VK_LEFT:
    case VK_RIGHT:
        if (cb->edit)
            return FALSE;
        cb_list_key(cb, vk);
        return TRUE;
    }
    return FALSE;
}

static void cb_wheel(CB *cb, WPARAM wp)
{
    HWND h = cb->self;
    cb->wheel += (short)HIWORD(wp);
    while (cb->wheel >= WHEEL_DELTA && cb_alive(h, cb)) {
        cb->wheel -= WHEEL_DELTA;
        cb_list_key(cb, VK_UP);
    }
    while (cb->wheel <= -WHEEL_DELTA && cb_alive(h, cb)) {
        cb->wheel += WHEEL_DELTA;
        cb_list_key(cb, VK_DOWN);
    }
}

/* ------------------------------------------------------------------ the edit child */
static LRESULT CALLBACK cb_edit_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND combo = GetParent(h);
    CB *cb = combo ? cb_get(combo) : NULL;
    if (!cb || cb->edit != h || !cb->edit_proc)
        return DefWindowProcA(h, msg, wp, lp);
    WNDPROC orig = cb->edit_proc;
    switch (msg) {
    case WM_KEYDOWN:
        if (cb_key(cb, (UINT)wp, FALSE))
            return 0;
        break;
    case WM_SYSKEYDOWN:
        if ((wp == VK_DOWN || wp == VK_UP) && (lp & (1 << 29)) && cb_key(cb, (UINT)wp, TRUE))
            return 0;
        break;
    case WM_CHAR:
        if (cb->dropped && (wp == '\r' || wp == 27))
            return 0;
        break;
    case WM_GETDLGCODE: {
        LRESULT r = CallWindowProcA(orig, h, msg, wp, lp);
        if (cb->dropped)
            r |= DLGC_WANTALLKEYS;
        return r;
    }
    case WM_SETFOCUS: {
        LRESULT r = CallWindowProcA(orig, h, msg, wp, lp);
        if ((cb = cb_get(combo)) && cb->edit == h)
            cb_focus_in(cb);
        return r;
    }
    case WM_KILLFOCUS: {
        LRESULT r = CallWindowProcA(orig, h, msg, wp, lp);
        if ((cb = cb_get(combo)) && cb->edit == h)
            cb_focus_out(cb, (HWND)wp);
        return r;
    }
    case WM_MOUSEWHEEL:
        return SendMessageA(combo, msg, wp, lp);
    }
    return CallWindowProcA(orig, h, msg, wp, lp);
}

static void cb_edit_notify(CB *cb, UINT code)
{
    switch (code) {
    case EN_CHANGE:
        if (cb->setting)
            break;
        if (cb->kind == CBK_SIMPLE || cb->dropped)
            cb_sync_list(cb);
        cb_notify(cb, CBN_EDITCHANGE);
        break;
    case EN_UPDATE:
        if (!cb->setting)
            cb_notify(cb, CBN_EDITUPDATE);
        break;
    case EN_ERRSPACE:
        cb_notify(cb, CBN_ERRSPACE);
        break;
    }
}

static void cb_list_notify(CB *cb, UINT code)
{
    HWND h = cb->self;
    switch (code) {
    case LBN_SELCHANGE: {
        /* a keyboard move, or a click in a CBS_SIMPLE list */
        int cur = cb_cursel(cb);
        cb_update_field(cb, cur, cb->focus);
        if (!cb_alive(h, cb))
            return;
        cb->committed = cur;
        cb_notify(cb, CBN_SELCHANGE);
        break;
    }
    case LBN_DBLCLK:
        cb_notify(cb, CBN_DBLCLK);
        break;
    case LBN_ERRSPACE:
        cb_notify(cb, CBN_ERRSPACE);
        break;
    }
}

/* ------------------------------------------------------------------ painting */
static HBRUSH cb_ctlcolor(CB *cb, HDC dc)
{
    UINT m = IsWindowEnabled(cb->self) ? WM_CTLCOLOREDIT : WM_CTLCOLORSTATIC;
    HBRUSH b = cb->parent ? (HBRUSH)SendMessageA(cb->parent, m, (WPARAM)dc, (LPARAM)cb->self) : NULL;
    if (!b)
        b = (HBRUSH)DefWindowProcA(cb->self, m, (WPARAM)dc, (LPARAM)cb->self);
    return b;
}

/* fill outer minus inner */
static void fill_frame(HDC dc, const RECT *o, const RECT *i, HBRUSH b)
{
    RECT r;
    SetRect(&r, o->left, o->top, o->right, i->top);
    FillRect(dc, &r, b);
    SetRect(&r, o->left, i->bottom, o->right, o->bottom);
    FillRect(dc, &r, b);
    SetRect(&r, o->left, i->top, i->left, i->bottom);
    FillRect(dc, &r, b);
    SetRect(&r, i->right, i->top, o->right, i->bottom);
    FillRect(dc, &r, b);
}

/* CBS_DROPDOWNLIST: the selected item, highlighted while the combo has the focus */
static void cb_paint_face(CB *cb, HDC dc, HBRUSH br, BOOL enabled)
{
    RECT t = cb->text;
    int cur = cb->dropped ? cb->committed : cb_cursel(cb);     /* not the hot-tracked item */
    BOOL hl = cb->focus;
    if (cb_od(cb)) {
        DRAWITEMSTRUCT dis;
        FillRect(dc, &t, br);
        dis.CtlType = ODT_COMBOBOX;
        dis.CtlID = cb->id;
        dis.itemID = (UINT)cur;
        dis.itemAction = ODA_DRAWENTIRE;
        dis.itemState = ODS_COMBOBOXEDIT | (hl ? ODS_SELECTED | ODS_FOCUS : 0) | (!enabled ? ODS_DISABLED : 0);
        dis.hwndItem = cb->self;
        dis.hDC = dc;
        dis.rcItem = t;
        dis.itemData = cur >= 0 ? (ULONG_PTR)lbsend(cb, LB_GETITEMDATA, cur, 0) : 0;
        if (cb->parent)
            SendMessageA(cb->parent, WM_DRAWITEM, cb->id, (LPARAM)&dis);
        return;
    }
    COLORREF fg = GetTextColor(dc);
    if (hl) {
        FillRect(dc, &t, GetSysColorBrush(COLOR_HIGHLIGHT));
        fg = GetSysColor(COLOR_HIGHLIGHTTEXT);
    } else {
        FillRect(dc, &t, br);
    }
    if (!enabled)
        fg = GetSysColor(COLOR_GRAYTEXT);
    char *s = cb_item_text(cb, cur);
    if (s) {
        int y = t.top + (t.bottom - t.top - cb->font_h) / 2;
        SetTextColor(dc, fg);
        SetBkMode(dc, TRANSPARENT);
        ExtTextOutA(dc, t.left + 2, y, ETO_CLIPPED, &t, s, lstrlenA(s), NULL);
        cb_mfree(s);
    }
    if (hl)
        DrawFocusRect(dc, &t);
}

static void cb_paint(CB *cb, HDC dc)
{
    RECT c, e;
    BOOL enabled = IsWindowEnabled(cb->self);
    GetClientRect(cb->self, &c);
    HGDIOBJ oldf = cb->font ? SelectObject(dc, cb->font) : NULL;
    HBRUSH br = cb_ctlcolor(cb, dc);
    if (cb->kind == CBK_SIMPLE) {
        SetRect(&e, 0, 0, c.right, cb->field_h);
        DrawEdge(dc, &e, EDGE_SUNKEN, BF_RECT);
        InflateRect(&e, -CB_EDGE, -CB_EDGE);
        fill_frame(dc, &e, &cb->text, br);
    } else {
        RECT b = cb->btn, f;
        e = c;
        DrawEdge(dc, &e, EDGE_SUNKEN, BF_RECT);
        InflateRect(&e, -CB_EDGE, -CB_EDGE);
        UINT st = DFCS_SCROLLCOMBOBOX | (cb->btn_down ? DFCS_PUSHED | DFCS_FLAT : 0) | (!enabled ? DFCS_INACTIVE : 0);
        if (b.right > b.left)
            DrawFrameControl(dc, &b, DFC_SCROLL, st);
        SetRect(&f, e.left, e.top, cb->btn.left, e.bottom);
        fill_frame(dc, &f, &cb->text, br);
        if (cb->kind == CBK_LIST)
            cb_paint_face(cb, dc, br, enabled);
    }
    if (oldf)
        SelectObject(dc, oldf);
}

/* ------------------------------------------------------------------ creation */
static LRESULT cb_create(HWND h, CREATESTRUCTA *cs)
{
    CB *cb = cb_zalloc(sizeof *cb);
    if (!cb)
        return -1;
    cb->self = h;
    cb->parent = cs->hwndParent;
    cb->id = (UINT)GetWindowLongA(h, GWL_ID);
    cb->style = cs->style;
    switch (cs->style & 3) {
    case CBS_DROPDOWN:
        cb->kind = CBK_DROPDOWN;
        break;
    case CBS_DROPDOWNLIST:
        cb->kind = CBK_LIST;
        break;
    default:
        cb->kind = CBK_SIMPLE;
        break;
    }
    if (cb->style & CBS_OWNERDRAWVARIABLE)
        cb->style &= ~CBS_OWNERDRAWFIXED;
    cb->committed = -1;
    SetWindowLongA(h, 0, (LONG)cb);
    cb_measure_field(cb);
    if (!cb_alive(h, cb))
        return -1;

    RECT wr, cr;
    GetWindowRect(h, &wr);
    GetClientRect(h, &cr);
    if (cb->kind != CBK_SIMPLE) {
        cb->drop_h = cs->cy - (cb->field_h + cb_nc_height(cb));
        if (cb->drop_h < 0)
            cb->drop_h = 0;
    }
    HINSTANCE inst = (HINSTANCE)GetWindowLongA(h, GWL_HINSTANCE);
    DWORD dis = (cs->style & WS_DISABLED) ? WS_DISABLED : 0;

    /* the list */
    DWORD ls = LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | dis;
    if (cb->style & CBS_SORT)
        ls |= LBS_SORT;
    if (cb->style & CBS_HASSTRINGS)
        ls |= LBS_HASSTRINGS;
    if (cb->style & CBS_OWNERDRAWFIXED)
        ls |= LBS_OWNERDRAWFIXED;
    if (cb->style & CBS_OWNERDRAWVARIABLE)
        ls |= LBS_OWNERDRAWVARIABLE;
    if (cb->style & CBS_DISABLENOSCROLL)
        ls |= LBS_DISABLENOSCROLL;
    if (cs->style & WS_HSCROLL)
        ls |= WS_HSCROLL;
    if (cb->kind == CBK_SIMPLE) {
        int lh = cr.bottom - cb->field_h;
        cb->list = CreateWindowExA(WS_EX_CLIENTEDGE, "ComboLBox", NULL, ls | WS_CHILD | WS_VISIBLE, 0, cb->field_h,
                                   cr.right, lh > 0 ? lh : 0, h, (HMENU)CB_LIST_ID, inst, NULL);
    } else {
        int lh = cb_list_height(cb, cb->drop_h, cb->font_h);
        cb->list = CreateWindowExA(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, "ComboLBox", NULL, ls | WS_POPUP | WS_BORDER,
                                   wr.left, wr.bottom, wr.right - wr.left, lh, h, NULL, inst, NULL);
    }
    if (!cb_alive(h, cb) || !cb->list)
        return -1;

    /* the edit */
    if (cb->kind != CBK_LIST) {
        DWORD es = WS_CHILD | WS_VISIBLE | ES_LEFT | dis;
        if (cb->style & CBS_AUTOHSCROLL)
            es |= ES_AUTOHSCROLL;
        if (cb->style & CBS_UPPERCASE)
            es |= ES_UPPERCASE;
        if (cb->style & CBS_LOWERCASE)
            es |= ES_LOWERCASE;
        if (cb->style & CBS_OEMCONVERT)
            es |= ES_OEMCONVERT;
        cb_layout(cb);
        cb->edit = CreateWindowExA(0, "Edit", NULL, es, cb->text.left, cb->text.top, cb->text.right - cb->text.left,
                                   cb->text.bottom - cb->text.top, h, (HMENU)CB_EDIT_ID, inst, NULL);
        if (!cb_alive(h, cb) || !cb->edit)
            return -1;
        cb->edit_proc = (WNDPROC)SetWindowLongA(cb->edit, GWL_WNDPROC, (LONG)cb_edit_proc);
    }
    cb_layout(cb);
    cb_fix_height(cb);
    return 0;
}

static void cb_destroy(CB *cb)
{
    /* no notifications to a window on its way out */
    if (cb->dropped) {
        cb->dropped = FALSE;
        cbl_timer(cb, FALSE);
        if (GetCapture() == cb->list)
            ReleaseCapture();
    }
    if (cb->edit && cb->edit_proc && IsWindow(cb->edit)) {
        SetWindowLongA(cb->edit, GWL_WNDPROC, (LONG)cb->edit_proc);
        cb->edit_proc = NULL;
    }
    if (cb->list && cb->kind != CBK_SIMPLE) {
        HWND l = cb->list;
        cb->list = NULL;
        DestroyWindow(l);       /* owned by the top-level window, not a child: ours to destroy */
    }
}

/* ------------------------------------------------------------------ COMBOBOX */
static LRESULT cb_add(CB *cb, UINT m, WPARAM wp, LPARAM lp)
{
    LRESULT r;
    if (lp && cb_has_str(cb) && (cb->style & (CBS_UPPERCASE | CBS_LOWERCASE))) {
        int n = lstrlenA((LPCSTR)lp);
        char *t = HeapAlloc(GetProcessHeap(), 0, n + 1);
        if (!t)
            return CB_ERRSPACE;
        memcpy(t, (LPCSTR)lp, n + 1);
        cb_case(t, (cb->style & CBS_UPPERCASE) != 0);
        r = lbsend(cb, m, wp, (LPARAM)t);
        cb_mfree(t);
    } else {
        r = lbsend(cb, m, wp, lp);
    }
    cb->committed = cb_cursel(cb);
    return r;
}

LRESULT WINAPI ComboBoxWndProcA(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    CB *cb = cb_get(h);
    if (!cb) {
        switch (msg) {
        case WM_NCCREATE: {
            /* the combo's own scroll-bar styles are for its list */
            DWORD s = (DWORD)GetWindowLongA(h, GWL_STYLE);
            if (s & (WS_VSCROLL | WS_HSCROLL))
                SetWindowLongA(h, GWL_STYLE, s & ~(WS_VSCROLL | WS_HSCROLL));
            return DefWindowProcA(h, msg, wp, lp);
        }
        case WM_CREATE:
            return cb_create(h, (CREATESTRUCTA *)lp);
        case WM_GETDLGCODE:
            return DLGC_WANTARROWS | DLGC_WANTCHARS;
        }
        return DefWindowProcA(h, msg, wp, lp);
    }
    switch (msg) {
    /* -------------------------------------------------- window messages */
    case WM_DESTROY:
        cb_destroy(cb);
        return 0;
    case WM_NCDESTROY:
        SetWindowLongA(h, 0, 0);
        cb_mfree(cb);
        return DefWindowProcA(h, msg, wp, lp);
    case WM_PAINT:
    case WM_PRINTCLIENT: {
        if (wp) {
            cb_paint(cb, (HDC)wp);
            return 0;
        }
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (dc)
            cb_paint(cb, dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_WINDOWPOSCHANGING: {
        WINDOWPOS *p = (WINDOWPOS *)lp;
        if (cb->kind != CBK_SIMPLE && p && !(p->flags & SWP_NOSIZE) && !cb->in_size) {
            int want = cb->field_h + cb_nc_height(cb);
            if (p->cy > want)
                cb->drop_h = p->cy - want;  /* the extra height is the drop-down's */
            p->cy = want;
        }
        return DefWindowProcA(h, msg, wp, lp);
    }
    case WM_SIZE:
        cb_layout(cb);
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_MOVE:
    case WM_SHOWWINDOW:
        if (cb->dropped && (msg == WM_MOVE || !wp))
            cb_close(cb, CLOSE_QUIET);
        return DefWindowProcA(h, msg, wp, lp);
    case WM_SETFONT: {
        cb->font = (HFONT)wp;
        if (cb->edit)
            SendMessageA(cb->edit, WM_SETFONT, wp, FALSE);
        if (cb->list)
            SendMessageA(cb->list, WM_SETFONT, wp, FALSE);
        cb->font_h = cb_font_height(cb);
        if (!cb_od(cb))
            cb_set_field_ih(cb, cb->font_h + 2);
        cb_fix_height(cb);
        cb_layout(cb);
        if (LOWORD(lp))
            InvalidateRect(h, NULL, TRUE);
        return 0;
    }
    case WM_GETFONT:
        return (LRESULT)cb->font;
    case WM_ENABLE:
        if (!wp && cb->dropped)
            cb_close(cb, CLOSE_CANCEL);
        if (cb->edit)
            EnableWindow(cb->edit, wp != 0);
        if (cb->list)
            EnableWindow(cb->list, wp != 0);
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_SETTEXT: {
        if (cb->edit)
            return SendMessageA(cb->edit, WM_SETTEXT, wp, lp);
        int i = lp ? (int)lbsend(cb, LB_FINDSTRINGEXACT, (WPARAM)-1, lp) : -1;
        if (i < 0)
            return CB_ERR;
        lbsend(cb, LB_SETCURSEL, i, 0);
        cb->committed = i;
        InvalidateRect(h, NULL, FALSE);
        return TRUE;
    }
    case WM_GETTEXT: {
        if (cb->edit)
            return SendMessageA(cb->edit, WM_GETTEXT, wp, lp);
        char *out = (char *)lp;
        int n = (int)wp;
        if (!out || n <= 0)
            return 0;
        char *t = cb_item_text(cb, cb_cursel(cb));
        int k = t ? lstrlenA(t) : 0;
        if (k > n - 1)
            k = n - 1;
        if (k)
            memcpy(out, t, k);
        out[k] = 0;
        cb_mfree(t);
        return k;
    }
    case WM_GETTEXTLENGTH: {
        if (cb->edit)
            return SendMessageA(cb->edit, WM_GETTEXTLENGTH, 0, 0);
        int cur = cb_cursel(cb);
        if (cur < 0 || !cb_has_str(cb))
            return 0;
        return lbsend(cb, LB_GETTEXTLEN, cur, 0);
    }
    case WM_GETDLGCODE: {
        LRESULT r = DLGC_WANTARROWS | DLGC_WANTCHARS;
        MSG *m = (MSG *)lp;
        if (cb->dropped && m && m->message == WM_KEYDOWN && (m->wParam == VK_RETURN || m->wParam == VK_ESCAPE))
            r |= DLGC_WANTMESSAGE;
        return r;
    }
    case WM_SETFOCUS:
        if (cb->edit) {
            SetFocus(cb->edit);     /* the edit's WM_SETFOCUS reports it */
            return 0;
        }
        cb_focus_in(cb);
        return 0;
    case WM_KILLFOCUS:
        cb_focus_out(cb, (HWND)wp);
        return 0;
    case WM_KEYDOWN:
        if (cb_key(cb, (UINT)wp, FALSE))
            return 0;
        return DefWindowProcA(h, msg, wp, lp);
    case WM_SYSKEYDOWN:
        if ((wp == VK_DOWN || wp == VK_UP) && (lp & (1 << 29)) && cb_key(cb, (UINT)wp, TRUE))
            return 0;
        return DefWindowProcA(h, msg, wp, lp);
    case WM_CHAR:
        if (cb->edit)
            return SendMessageA(cb->edit, msg, wp, lp);
        if (wp == '\r' || wp == 27 || wp == '\t')
            return 0;
        lbsend(cb, WM_CHAR, wp, lp);   /* type-ahead in the list */
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        HWND f = GetFocus();
        if (f != h && (!f || !IsChild(h, f))) {
            SetFocus(h);
            if (!cb_alive(h, cb))
                return 0;
        }
        if (cb->kind == CBK_SIMPLE)
            return 0;
        if (cb->dropped) {
            cb_close(cb, CLOSE_CANCEL);
            return 0;
        }
        if (cb->kind == CBK_LIST || PtInRect(&cb->btn, pt)) {
            cb->btn_down = TRUE;
            InvalidateRect(h, &cb->btn, FALSE);
            cb_drop(cb);
            if (!cb_alive(h, cb))
                return 0;
            if (cb->dropped)
                cb->drag = TRUE;
            else
                cb_button_up(cb);
        }
        return 0;
    }
    case WM_LBUTTONUP:
        cb_button_up(cb);
        return 0;
    case WM_MOUSEWHEEL:
        if (cb->dropped)
            return lbsend(cb, msg, wp, lp);
        if (cb->kind == CBK_SIMPLE)
            return lbsend(cb, msg, wp, lp);
        if (!cb->focus)
            return DefWindowProcA(h, msg, wp, lp);
        cb_wheel(cb, wp);
        return 0;
    case WM_CANCELMODE:
        if (cb->dropped)
            cb_close(cb, CLOSE_CANCEL);
        return 0;
    case WM_COMMAND: {
        HWND from = (HWND)lp;
        if (from && from == cb->edit)
            cb_edit_notify(cb, HIWORD(wp));
        else if (from && from == cb->list)
            cb_list_notify(cb, HIWORD(wp));
        return 0;
    }
    case WM_CTLCOLORMSGBOX:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSCROLLBAR:
    case WM_CTLCOLORSTATIC:
        if (cb->parent) {
            LRESULT r = SendMessageA(cb->parent, msg, wp, lp);
            if (r)
                return r;
        }
        return DefWindowProcA(h, msg, wp, lp);
    case WM_MEASUREITEM:
    case WM_DRAWITEM:
    case WM_DELETEITEM:
    case WM_COMPAREITEM:
        return cb->parent ? SendMessageA(cb->parent, msg, wp, lp) : 0;

    /* -------------------------------------------------- the list */
    case CB_ADDSTRING:
        return cb_add(cb, LB_ADDSTRING, 0, lp);
    case CB_INSERTSTRING:
        return cb_add(cb, LB_INSERTSTRING, wp, lp);
    case CB_DELETESTRING: {
        LRESULT r = lbsend(cb, LB_DELETESTRING, wp, 0);
        cb->committed = cb_cursel(cb);
        if (!cb->edit)
            InvalidateRect(h, NULL, FALSE);
        return r;
    }
    case CB_RESETCONTENT:
        lbsend(cb, LB_RESETCONTENT, 0, 0);
        cb->committed = -1;
        cb_update_field(cb, -1, FALSE);
        return CB_OKAY;
    case CB_DIR: {
        LRESULT r = lbsend(cb, LB_DIR, wp, lp);
        cb->committed = cb_cursel(cb);
        return r;
    }
    case CB_GETCOUNT:
        return lbsend(cb, LB_GETCOUNT, 0, 0);
    case CB_GETCURSEL:
        return cb_cursel(cb);
    case CB_SETCURSEL: {
        LRESULT r = lbsend(cb, LB_SETCURSEL, wp, 0);
        int cur = cb_cursel(cb);
        cb->committed = cur;
        cb_update_field(cb, cur, cb->focus);
        return r;
    }
    case CB_SELECTSTRING: {
        LRESULT r = lbsend(cb, LB_SELECTSTRING, wp, lp);
        if (r >= 0) {
            cb->committed = (int)r;
            cb_update_field(cb, (int)r, cb->focus);
        }
        return r;
    }
    case CB_FINDSTRING:
        return lbsend(cb, LB_FINDSTRING, wp, lp);
    case CB_FINDSTRINGEXACT:
        return lbsend(cb, LB_FINDSTRINGEXACT, wp, lp);
    case CB_GETLBTEXT:
        return lbsend(cb, LB_GETTEXT, wp, lp);
    case CB_GETLBTEXTLEN:
        return lbsend(cb, LB_GETTEXTLEN, wp, 0);
    case CB_GETITEMDATA:
        return lbsend(cb, LB_GETITEMDATA, wp, 0);
    case CB_SETITEMDATA: {
        LRESULT r = lbsend(cb, LB_SETITEMDATA, wp, lp);
        if (!cb->edit && cb_od(cb))
            InvalidateRect(h, NULL, FALSE);
        return r;
    }
    case CB_GETTOPINDEX:
        return lbsend(cb, LB_GETTOPINDEX, 0, 0);
    case CB_SETTOPINDEX:
        return lbsend(cb, LB_SETTOPINDEX, wp, 0);
    case CB_GETHORIZONTALEXTENT:
        return lbsend(cb, LB_GETHORIZONTALEXTENT, 0, 0);
    case CB_SETHORIZONTALEXTENT:
        lbsend(cb, LB_SETHORIZONTALEXTENT, wp, 0);
        return 0;
    case CB_SETLOCALE:
        return lbsend(cb, LB_SETLOCALE, wp, 0);
    case CB_GETLOCALE:
        return lbsend(cb, LB_GETLOCALE, 0, 0);
    case CB_INITSTORAGE:
        return lbsend(cb, LB_INITSTORAGE, wp, lp);
    case CB_SETITEMHEIGHT: {
        int ih = (int)(short)LOWORD(lp);
        if (ih < 1 || ih > 255)
            return CB_ERR;
        if ((int)wp == -1) {
            cb_set_field_ih(cb, ih);
            cb_fix_height(cb);
            cb_layout(cb);
            InvalidateRect(h, NULL, TRUE);
            return 0;
        }
        return lbsend(cb, LB_SETITEMHEIGHT, wp, MAKELPARAM(ih, 0));
    }
    case CB_GETITEMHEIGHT:
        if ((int)wp == -1)
            return cb->field_ih;
        return lbsend(cb, LB_GETITEMHEIGHT, wp, 0);

    /* -------------------------------------------------- the drop-down */
    case CB_SHOWDROPDOWN:
        if (wp)
            cb_drop(cb);
        else
            cb_close(cb, CLOSE_QUIET);
        return TRUE;
    case CB_GETDROPPEDSTATE:
        return cb->kind == CBK_SIMPLE ? TRUE : cb->dropped;
    case CB_GETDROPPEDCONTROLRECT: {
        RECT *r = (RECT *)lp;
        if (!r)
            return CB_ERR;
        GetWindowRect(h, r);
        if (cb->kind != CBK_SIMPLE) {
            int ih = (int)lbsend(cb, LB_GETITEMHEIGHT, 0, 0);
            r->right = r->left + cb_drop_width(cb);
            r->bottom += cb_list_height(cb, cb->drop_h, ih > 0 ? ih : cb->font_h);
        }
        return TRUE;
    }
    case CB_SETEXTENDEDUI:
        cb->extui = wp != 0;
        return CB_OKAY;
    case CB_GETEXTENDEDUI:
        return cb->extui;
    case CB_GETDROPPEDWIDTH:
        return cb_drop_width(cb);
    case CB_SETDROPPEDWIDTH:
        if ((int)wp < 0)
            return CB_ERR;
        cb->drop_w = (int)wp;
        return cb_drop_width(cb);

    /* -------------------------------------------------- the edit */
    case CB_LIMITTEXT:
        if (!cb->edit)
            return CB_ERR;
        SendMessageA(cb->edit, EM_LIMITTEXT, wp, 0);
        return TRUE;
    case CB_GETEDITSEL:
        if (!cb->edit)
            return CB_ERR;
        return SendMessageA(cb->edit, EM_GETSEL, wp, lp);
    case CB_SETEDITSEL:
        if (!cb->edit)
            return CB_ERR;
        SendMessageA(cb->edit, EM_SETSEL, (WPARAM)(int)(short)LOWORD(lp), (LPARAM)(int)(short)HIWORD(lp));
        return TRUE;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

/* ------------------------------------------------------------------ ComboLBox */
static CB *cbl_combo(HWND list)
{
    HWND combo = (HWND)GetWindowLongA(list, 4);
    if (!combo || !IsWindow(combo))
        return NULL;
    CB *cb = cb_get(combo);
    return cb && cb->list == list ? cb : NULL;
}

/* hot tracking: highlight the item under a client point, telling nobody */
static void cbl_hot(CB *cb, HWND l, int x, int y)
{
    LRESULT r = SendMessageA(l, LB_ITEMFROMPOINT, 0, MAKELPARAM(x, y));
    if (HIWORD(r))
        return;
    int i = LOWORD(r);
    if (i >= (int)SendMessageA(l, LB_GETCOUNT, 0, 0))
        return;
    if ((int)SendMessageA(l, LB_GETCURSEL, 0, 0) != i)
        SendMessageA(l, LB_SETCURSEL, i, 0);
}

static void cbl_buttondown(CB *cb, HWND l, LPARAM lp)
{
    HWND combo = cb->self;
    POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) }, sp;
    RECT cr, wr;
    GetClientRect(l, &cr);
    if (PtInRect(&cr, pt)) {
        cb->list_down = TRUE;
        cb->entered = TRUE;
        cbl_hot(cb, l, pt.x, pt.y);
        return;
    }
    sp = pt;
    ClientToScreen(l, &sp);
    GetWindowRect(l, &wr);
    if (PtInRect(&wr, sp)) {
        /* the list's own scroll bar: the non-client code tracks it, then the capture comes back */
        LRESULT ht = SendMessageA(l, WM_NCHITTEST, 0, MAKELPARAM(sp.x, sp.y));
        if (ht == HTVSCROLL || ht == HTHSCROLL) {
            cb->sbtrack = TRUE;
            DefWindowProcA(l, WM_NCLBUTTONDOWN, ht, MAKELPARAM(sp.x, sp.y));
            if (!cb_alive(combo, cb))
                return;
            cb->sbtrack = FALSE;
            if (cb->dropped && GetCapture() != l)
                SetCapture(l);
        }
        return;
    }
    /* anywhere else, the combo's own button included: close without a choice */
    cb_close(cb, CLOSE_CANCEL);
}

static void cbl_mousemove(CB *cb, HWND l, WPARAM keys, LPARAM lp)
{
    POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
    RECT cr;
    GetClientRect(l, &cr);
    if (PtInRect(&cr, pt)) {
        cbl_timer(cb, FALSE);
        if (keys & MK_LBUTTON)
            cb->entered = TRUE;
        cbl_hot(cb, l, pt.x, pt.y);
        return;
    }
    /* dragging past the top or bottom scrolls, once the pointer has been inside */
    BOOL held = (keys & MK_LBUTTON) && (cb->list_down || cb->drag) && cb->entered;
    cbl_timer(cb, held && (pt.y < 0 || pt.y >= cr.bottom));
}

static void cbl_autoscroll(CB *cb, HWND l)
{
    POINT pt;
    RECT cr;
    GetCursorPos(&pt);
    ScreenToClient(l, &pt);
    GetClientRect(l, &cr);
    int n = (int)SendMessageA(l, LB_GETCOUNT, 0, 0), i;
    if (n <= 0 || (pt.y >= 0 && pt.y < cr.bottom)) {
        cbl_timer(cb, FALSE);
        return;
    }
    if (pt.y < 0) {
        i = (int)SendMessageA(l, LB_GETTOPINDEX, 0, 0) - 1;
    } else {
        LRESULT r = SendMessageA(l, LB_ITEMFROMPOINT, 0, MAKELPARAM(0, cr.bottom > 0 ? cr.bottom - 1 : 0));
        i = LOWORD(r) + 1;
    }
    if (i < 0)
        i = 0;
    if (i >= n)
        i = n - 1;
    if ((int)SendMessageA(l, LB_GETCURSEL, 0, 0) != i)
        SendMessageA(l, LB_SETCURSEL, i, 0);
}

static void cbl_buttonup(CB *cb, HWND l, LPARAM lp)
{
    POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
    RECT cr;
    BOOL chose = cb->list_down || cb->drag;
    cbl_timer(cb, FALSE);
    cb->drag = cb->list_down = cb->entered = FALSE;
    cb_button_up(cb);
    if (!cb->dropped)
        return;
    GetClientRect(l, &cr);
    if (chose && PtInRect(&cr, pt)) {
        cbl_hot(cb, l, pt.x, pt.y);
        cb_close(cb, CLOSE_OK);
    }
    /* released elsewhere (the click that opened it, or a drag that left): stay open */
}

LRESULT WINAPI ComboLBoxWndProcA(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCCREATE) {
        /* before WM_CREATE: listbox.c reads the combo from slot 4 there */
        CREATESTRUCTA *cs = (CREATESTRUCTA *)lp;
        if (cs)
            SetWindowLongA(h, 4, (LONG)cs->hwndParent);
        return ListBoxWndProcA(h, msg, wp, lp);
    }
    CB *cb = cbl_combo(h);
    if (!cb || cb->kind == CBK_SIMPLE)
        return ListBoxWndProcA(h, msg, wp, lp);
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        if (!cb->dropped)
            return 0;
        cbl_buttondown(cb, h, lp);
        return 0;
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
        if (cb->dropped) {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            RECT wr;
            ClientToScreen(h, &pt);
            GetWindowRect(h, &wr);
            if (!PtInRect(&wr, pt))
                cb_close(cb, CLOSE_CANCEL);
        }
        return 0;
    case WM_MOUSEMOVE:
        if (cb->dropped)
            cbl_mousemove(cb, h, wp, lp);
        return 0;
    case WM_LBUTTONUP:
        cbl_buttonup(cb, h, lp);
        return 0;
    case WM_TIMER:
        if (wp == CBL_SCROLL_TIMER) {
            cbl_autoscroll(cb, h);
            return 0;
        }
        break;
    case WM_CAPTURECHANGED:
        if (cb->dropped && !cb->sbtrack && (HWND)lp != h)
            cb_close(cb, CLOSE_CANCEL);
        return 0;
    case WM_CANCELMODE:
        if (cb->dropped)
            cb_close(cb, CLOSE_CANCEL);
        return 0;
    case WM_NCDESTROY:
        /* destroyed ahead of the combo (with its owner): forget it */
        cb->list = NULL;
        cb->dropped = FALSE;
        cb->timer_on = FALSE;
        break;
    case WM_KEYDOWN:
        /* keys normally arrive through the combo; closing keys sent here still close */
        if (cb->dropped && (wp == VK_RETURN || wp == VK_ESCAPE || wp == VK_F4) && cb_key(cb, (UINT)wp, FALSE))
            return 0;
        break;
    }
    return ListBoxWndProcA(h, msg, wp, lp);
}
