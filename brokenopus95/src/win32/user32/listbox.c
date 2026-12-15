/* The LISTBOX control, the list engine under the combo box ("ComboLBox"),
 * and the DlgDir* file-list helpers.
 *
 * Design
 *  - Per-control state is an LB block from the owner process heap, reached
 *    through window slot 0.  USER32's globals are shared by every process, so
 *    nothing about one list box may live in a static.
 *  - Items are one flat array of LBITEM: string, item data, height (owner-draw
 *    variable) and a selection bit.  LBS_NODATA lists use the same array with
 *    no strings, which keeps multiple selection working for a few bytes each.
 *  - Single-selection lists keep the selection in lb->sel; multiple and
 *    extended lists keep the per-item bit.  The caret (the item with the focus
 *    rectangle) and the anchor (origin of an extended range) are separate.
 *  - Three layouts: fixed height (item i at (i - top) * item_h), owner-draw
 *    variable (heights summed from top), and multi-column (items run down a
 *    column of rows_per_col() rows, then to the right; top is always the first
 *    item of a column and horizontal scrolling moves whole columns).
 *  - Painting: WM_PAINT draws every visible item with ODA_DRAWENTIRE.  User
 *    driven changes redraw single items at once through GetDC with the action
 *    Windows uses: focus leaves the old caret (ODA_FOCUS), selections change
 *    (ODA_SELECT), focus arrives at the new caret (ODA_FOCUS).  That order is
 *    what owner-draw code written for Windows expects, including code that
 *    XORs its focus rectangle.  Scrolling simply invalidates.
 *  - Notifications go by WM_COMMAND to lb->notify, the window named as parent
 *    at creation.  A ComboLBox is created by combo.c with the combo as its
 *    parent/owner; ComboLBoxWndProcA stores the combo's handle in window slot
 *    4 at WM_NCCREATE, before this code sees WM_CREATE.  Such a list reports
 *    owner-draw messages the way the combo would (ODT_COMBOBOX, the combo's id
 *    and handle, sent to the combo's parent), asks the combo for its colours
 *    and never takes the focus itself.  The drop-down behaviour (hot tracking,
 *    capture while dropped, closing) lives in combo.c on top of this.
 *  - Notifications, owner-draw callbacks and WM_CTLCOLORLISTBOX run
 *    application code that may destroy the window, so paths re-validate the
 *    state pointer (lb_alive) after sending one.
 */
#include "user.h"

#define LB_SCROLL_TIMER 0x4C42      /* auto-scroll while drag-selecting */
#define LB_SCROLL_RATE 50
#define LB_TYPE_TIMEOUT 1000        /* type-ahead: keys closer than this extend the prefix */
#define LB_DEFAULT_TAB 32           /* dialog units, as Windows */
#define LB_TEXT_MARGIN 2
#define LB_WHEEL_LINES 3

typedef struct LBITEM {
    char *str;                  /* NULL for lists without strings */
    ULONG_PTR data;             /* item data (the item itself for owner-draw lists without strings) */
    WORD h;                     /* LBS_OWNERDRAWVARIABLE height */
    BYTE sel;                   /* multiple/extended selection */
    BYTE save;                  /* selection snapshot for a Ctrl+drag */
} LBITEM;

enum { TRK_NONE, TRK_SINGLE, TRK_RANGE, TRK_CTRLRANGE };

typedef struct LB {
    HWND self;
    HWND notify;                /* receives WM_COMMAND notifications (the parent, or the combo) */
    HWND combo;                 /* ComboLBox: the combo box owning this list */
    UINT id;
    DWORD style;
    BOOL want_v, want_h;        /* created with WS_VSCROLL / WS_HSCROLL */
    LBITEM *items;
    int count, cap;
    int top;                    /* first visible item */
    int sel;                    /* single selection, -1 none */
    int caret;                  /* focus item */
    int anchor;
    int item_h;                 /* fixed item height */
    int font_h;
    int avgw;                   /* average character width: dialog units for tab stops */
    int cw, ch;                 /* client size */
    int hext, hpos;             /* horizontal extent and scroll offset (pixels) */
    int colw;                   /* multi-column width */
    HFONT font;
    int *tabs;                  /* dialog units */
    int ntabs;
    BOOL redraw;
    BOOL focused;
    BOOL tracking;              /* mouse down with capture */
    int track;                  /* TRK_* */
    int track_last;
    BYTE anchor_state;          /* Ctrl+drag: the state the range is set to */
    BOOL dblclk_due;
    BOOL timer_on;
    BOOL in_size, in_sb;
    BOOL changed;               /* a selection changed during the current operation */
    LCID lcid;
    int wheel;
    char type[32];
    int typelen;
    DWORD typetime;
} LB;

/* ------------------------------------------------------------------ small helpers */
static LB *lb_get(HWND h) { return (LB *)GetWindowLongA(h, 0); }
static BOOL lb_alive(HWND h, LB *lb) { return IsWindow(h) && lb_get(h) == lb; }
static void *lb_zalloc(DWORD n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n); }
static void lb_mfree(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}
static char *lb_strdup(const char *s)
{
    int n = lstrlenA(s);
    char *d = HeapAlloc(GetProcessHeap(), 0, n + 1);
    if (d)
        memcpy(d, s, n + 1);
    return d;
}

static BOOL is_od(LB *lb) { return (lb->style & (LBS_OWNERDRAWFIXED | LBS_OWNERDRAWVARIABLE)) != 0; }
static BOOL is_var(LB *lb) { return (lb->style & LBS_OWNERDRAWVARIABLE) != 0; }
static BOOL is_mcol(LB *lb) { return (lb->style & LBS_MULTICOLUMN) != 0; }
static BOOL is_multi(LB *lb) { return (lb->style & (LBS_MULTIPLESEL | LBS_EXTENDEDSEL)) != 0; }
static BOOL is_sorted(LB *lb) { return (lb->style & LBS_SORT) != 0; }
static BOOL has_str(LB *lb)
{
    if (lb->style & LBS_NODATA)
        return FALSE;
    return !is_od(lb) || (lb->style & LBS_HASSTRINGS);
}

static int rows_per_col(LB *lb)
{
    int r = lb->ch / lb->item_h;
    return r < 1 ? 1 : r;
}
static int vis_cols(LB *lb)
{
    int c = lb->colw > 0 ? lb->cw / lb->colw : 1;
    return c < 1 ? 1 : c;
}
static int item_height(LB *lb, int i)
{
    if (is_var(lb) && i >= 0 && i < lb->count)
        return lb->items[i].h;
    return lb->item_h;
}
static BOOL item_sel(LB *lb, int i)
{
    if (i < 0 || i >= lb->count)
        return FALSE;
    return is_multi(lb) ? lb->items[i].sel != 0 : i == lb->sel;
}
static int dlu_x(LB *lb, int dlu) { return dlu * lb->avgw / 4; }

/* ------------------------------------------------------------------ owner-draw identity */
/* A combo's list speaks for the combo: that is what applications compare against */
static void od_ident(LB *lb, UINT *type, UINT *id, HWND *item, HWND *to)
{
    if (lb->combo) {
        *type = ODT_COMBOBOX;
        *id = (UINT)GetWindowLongA(lb->combo, GWL_ID);
        *item = lb->combo;
        *to = GetParent(lb->combo);
    } else {
        *type = ODT_LISTBOX;
        *id = lb->id;
        *item = lb->self;
        *to = lb->notify;
    }
}

static int od_measure(LB *lb, int i, ULONG_PTR data)
{
    MEASUREITEMSTRUCT mis;
    UINT type, id;
    HWND item, to;
    od_ident(lb, &type, &id, &item, &to);
    mis.CtlType = type;
    mis.CtlID = id;
    mis.itemID = (UINT)i;
    mis.itemWidth = lb->cw;
    mis.itemHeight = lb->item_h;
    mis.itemData = data;
    if (to)
        SendMessageA(to, WM_MEASUREITEM, id, (LPARAM)&mis);
    int h = (int)mis.itemHeight;
    if (h < 1)
        h = 1;
    if (h > 255)
        h = 255;
    return h;
}

static void od_delete(LB *lb, int i)
{
    if (lb->style & LBS_NODATA)
        return;
    if (!is_od(lb) && !lb->items[i].data)
        return;
    DELETEITEMSTRUCT d;
    UINT type, id;
    HWND item, to;
    od_ident(lb, &type, &id, &item, &to);
    d.CtlType = type;
    d.CtlID = id;
    d.itemID = (UINT)i;
    d.hwndItem = item;
    d.itemData = lb->items[i].data;
    if (to)
        SendMessageA(to, WM_DELETEITEM, id, (LPARAM)&d);
}

/* <0, 0, >0: the new item (s / data) against item i */
static int lb_compare(LB *lb, const char *s, ULONG_PTR data, int i)
{
    if (has_str(lb)) {
        const char *t = lb->items[i].str ? lb->items[i].str : "";
        return CompareStringA(lb->lcid, NORM_IGNORECASE, s, -1, t, -1) - CSTR_EQUAL;
    }
    COMPAREITEMSTRUCT c;
    UINT type, id;
    HWND item, to;
    od_ident(lb, &type, &id, &item, &to);
    c.CtlType = type;
    c.CtlID = id;
    c.hwndItem = item;
    c.itemID1 = (UINT)-1;
    c.itemData1 = data;
    c.itemID2 = (UINT)i;
    c.itemData2 = lb->items[i].data;
    c.dwLocaleId = lb->lcid;
    return to ? (int)SendMessageA(to, WM_COMPAREITEM, id, (LPARAM)&c) : 0;
}

/* ------------------------------------------------------------------ notifications */
static BOOL lb_notify(LB *lb, UINT code)
{
    HWND h = lb->self;
    if ((code == LBN_SELCHANGE || code == LBN_DBLCLK || code == LBN_SELCANCEL) && !(lb->style & LBS_NOTIFY))
        return TRUE;
    if (lb->notify)
        SendMessageA(lb->notify, WM_COMMAND, MAKEWPARAM(lb->id, code), (LPARAM)h);
    return lb_alive(h, lb);
}

/* ------------------------------------------------------------------ fonts */
static void lb_font_metrics(LB *lb)
{
    static const char alpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    TEXTMETRICA tm;
    SIZE sz;
    int h = 16, avg = 8;
    HDC dc = GetDC(lb->self);
    if (dc) {
        HGDIOBJ old = SelectObject(dc, lb->font ? (HGDIOBJ)lb->font : GetStockObject(SYSTEM_FONT));
        if (GetTextMetricsA(dc, &tm)) {
            h = tm.tmHeight;
            avg = tm.tmAveCharWidth;
        }
        if (GetTextExtentPoint32A(dc, alpha, 52, &sz))
            avg = (sz.cx / 26 + 1) / 2;
        SelectObject(dc, old);
        ReleaseDC(lb->self, dc);
    }
    lb->font_h = h > 0 ? h : 16;
    lb->avgw = avg > 0 ? avg : 1;
}

/* ------------------------------------------------------------------ geometry */
static void lb_sync_size(LB *lb)
{
    RECT r;
    GetClientRect(lb->self, &r);
    lb->cw = r.right;
    lb->ch = r.bottom;
}

/* items fully visible from the current top (single column) */
static int lb_page(LB *lb)
{
    if (is_var(lb)) {
        int y = 0, n = 0;
        for (int i = lb->top; i < lb->count; i++) {
            y += lb->items[i].h;
            if (y > lb->ch)
                break;
            n++;
        }
        return n ? n : 1;
    }
    int n = lb->ch / lb->item_h;
    return n < 1 ? 1 : n;
}

static int lb_max_top(LB *lb)
{
    if (lb->count <= 0)
        return 0;
    if (is_mcol(lb)) {
        int rows = rows_per_col(lb), cols = (lb->count + rows - 1) / rows;
        int t = (cols - vis_cols(lb)) * rows;
        return t > 0 ? t : 0;
    }
    if (is_var(lb)) {
        int y = 0, t = lb->count;
        while (t > 0 && y + lb->items[t - 1].h <= lb->ch) {
            y += lb->items[t - 1].h;
            t--;
        }
        if (t >= lb->count)
            t = lb->count - 1;
        return t;
    }
    int t = lb->count - lb_page(lb);
    return t > 0 ? t : 0;
}

static void lb_item_rect(LB *lb, int i, RECT *r)
{
    if (is_mcol(lb)) {
        int rows = rows_per_col(lb), rel = i - lb->top;
        int col = rel >= 0 ? rel / rows : -((-rel + rows - 1) / rows);
        int row = rel - col * rows;
        r->left = col * lb->colw;
        r->right = r->left + lb->colw;
        r->top = row * lb->item_h;
        r->bottom = r->top + lb->item_h;
        return;
    }
    int w = lb->hext > lb->cw ? lb->hext : lb->cw;
    r->left = -lb->hpos;
    r->right = w - lb->hpos;
    if (is_var(lb)) {
        int y = 0;
        if (i >= lb->top)
            for (int k = lb->top; k < i && k < lb->count; k++)
                y += lb->items[k].h;
        else
            for (int k = i; k < lb->top; k++)
                y -= lb->items[k].h;
        r->top = y;
        r->bottom = y + item_height(lb, i);
    } else {
        r->top = (i - lb->top) * lb->item_h;
        r->bottom = r->top + lb->item_h;
    }
}

/* the nearest item to a client point; *outside tells whether the point is
 * outside the client area (LB_ITEMFROMPOINT's high word) */
static int lb_item_from_pt(LB *lb, int x, int y, BOOL *outside)
{
    BOOL out = x < 0 || y < 0 || x >= lb->cw || y >= lb->ch;
    int i;
    if (outside)
        *outside = out;
    if (lb->count <= 0)
        return -1;
    if (is_mcol(lb)) {
        int rows = rows_per_col(lb);
        int col = x >= 0 ? x / lb->colw : -((-x + lb->colw - 1) / lb->colw);
        int row = y < 0 ? 0 : y / lb->item_h;
        if (row >= rows)
            row = rows - 1;
        i = lb->top + col * rows + row;
    } else if (is_var(lb)) {
        int acc = 0;
        i = lb->top;
        if (y >= 0) {
            while (i < lb->count - 1 && acc + lb->items[i].h <= y) {
                acc += lb->items[i].h;
                i++;
            }
        } else {
            while (i > 0 && y < acc) {
                i--;
                acc -= lb->items[i].h;
            }
        }
    } else {
        int d = y >= 0 ? y / lb->item_h : -((-y + lb->item_h - 1) / lb->item_h);
        i = lb->top + d;
    }
    if (i >= lb->count)
        i = lb->count - 1;
    if (i < 0)
        i = 0;
    return i;
}

/* ------------------------------------------------------------------ scroll bars */
static void lb_set_bars(LB *lb)
{
    SCROLLINFO si;
    if (lb->want_v && !is_mcol(lb)) {
        memset(&si, 0, sizeof si);
        si.cbSize = sizeof si;
        si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
        if (lb->style & LBS_DISABLENOSCROLL)
            si.fMask |= SIF_DISABLENOSCROLL;
        si.nMin = 0;
        si.nMax = lb->count > 0 ? lb->count - 1 : 0;
        si.nPage = is_var(lb) ? (UINT)(lb->count - lb_max_top(lb)) : (UINT)lb_page(lb);
        if (!si.nPage)
            si.nPage = 1;
        si.nPos = lb->top;
        SetScrollInfo(lb->self, SB_VERT, &si, TRUE);
    }
    if (lb->want_h) {
        memset(&si, 0, sizeof si);
        si.cbSize = sizeof si;
        si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
        if (lb->style & LBS_DISABLENOSCROLL)
            si.fMask |= SIF_DISABLENOSCROLL;
        si.nMin = 0;
        if (is_mcol(lb)) {
            int rows = rows_per_col(lb), cols = (lb->count + rows - 1) / rows;
            si.nMax = cols > 0 ? cols - 1 : 0;
            si.nPage = vis_cols(lb);
            si.nPos = lb->top / rows;
        } else {
            si.nMax = lb->hext > 0 ? lb->hext - 1 : 0;
            si.nPage = lb->cw > 0 ? lb->cw : 1;
            si.nPos = lb->hpos;
        }
        SetScrollInfo(lb->self, SB_HORZ, &si, TRUE);
    }
}

static void lb_clamp(LB *lb)
{
    int m = lb_max_top(lb);
    if (lb->top > m)
        lb->top = m;
    if (lb->top < 0)
        lb->top = 0;
    if (is_mcol(lb))
        lb->top -= lb->top % rows_per_col(lb);
    int hm = lb->hext - lb->cw;
    if (hm < 0 || is_mcol(lb))
        hm = 0;
    if (lb->hpos > hm)
        lb->hpos = hm;
    if (lb->hpos < 0)
        lb->hpos = 0;
}

/* showing or hiding a bar changes the client area, which changes the page:
 * settle it in a few passes rather than recursing through WM_SIZE */
static void lb_update_scroll(LB *lb)
{
    if (!lb->redraw || lb->in_sb || (!lb->want_v && !lb->want_h))
        return;
    HWND h = lb->self;
    lb->in_sb = TRUE;
    for (int pass = 0; pass < 3; pass++) {
        int ow = lb->cw, oh = lb->ch;
        lb_set_bars(lb);
        if (!lb_alive(h, lb))
            return;
        lb_sync_size(lb);
        if (lb->cw == ow && lb->ch == oh)
            break;
        lb_clamp(lb);
    }
    lb->in_sb = FALSE;
}

static void lb_invalidate(LB *lb)
{
    if (lb->redraw)
        InvalidateRect(lb->self, NULL, TRUE);
}

static BOOL lb_set_top(LB *lb, int t)
{
    int m = lb_max_top(lb);
    if (t > m)
        t = m;
    if (t < 0)
        t = 0;
    if (is_mcol(lb))
        t -= t % rows_per_col(lb);
    if (t == lb->top)
        return FALSE;
    lb->top = t;
    lb_invalidate(lb);
    lb_update_scroll(lb);
    return TRUE;
}

static void lb_set_hpos(LB *lb, int x)
{
    int m = lb->hext - lb->cw;
    if (m < 0)
        m = 0;
    if (x > m)
        x = m;
    if (x < 0)
        x = 0;
    if (x == lb->hpos)
        return;
    lb->hpos = x;
    lb_invalidate(lb);
    lb_update_scroll(lb);
}

/* scroll so item i is visible; partial accepts a partly visible last row */
static void lb_make_visible(LB *lb, int i, BOOL partial)
{
    if (i < 0 || i >= lb->count)
        return;
    if (is_mcol(lb)) {
        int rows = rows_per_col(lb), col = i / rows, tc = lb->top / rows, vc = vis_cols(lb);
        if (col < tc)
            lb_set_top(lb, col * rows);
        else if (col >= tc + vc)
            lb_set_top(lb, (col - vc + 1) * rows);
        return;
    }
    if (i < lb->top) {
        lb_set_top(lb, i);
        return;
    }
    if (is_var(lb)) {
        int y = 0;
        for (int k = lb->top; k <= i; k++)
            y += lb->items[k].h;
        if (y <= lb->ch)
            return;
        if (partial && y - lb->items[i].h < lb->ch)
            return;
        int t = lb->top;
        while (t < i && y > lb->ch) {
            y -= lb->items[t].h;
            t++;
        }
        lb_set_top(lb, t);
        return;
    }
    int page = lb->ch / lb->item_h;
    if (page < 1)
        page = 1;
    if (i < lb->top + page)
        return;
    if (partial && (i - lb->top) * lb->item_h < lb->ch)
        return;
    lb_set_top(lb, i - page + 1);
}

/* integral height: drop the partial row at the bottom (not for variable
 * heights, LBS_NOINTEGRALHEIGHT, or while a scroll bar is being settled) */
static void lb_integral(LB *lb)
{
    if ((lb->style & LBS_NOINTEGRALHEIGHT) || is_var(lb) || lb->in_size || lb->in_sb || lb->item_h <= 0)
        return;
    RECT cr, wr;
    GetClientRect(lb->self, &cr);
    int rem = cr.bottom % lb->item_h;
    if (!rem || cr.bottom <= lb->item_h)
        return;
    GetWindowRect(lb->self, &wr);
    lb->in_size = TRUE;
    SetWindowPos(lb->self, NULL, 0, 0, wr.right - wr.left, wr.bottom - wr.top - rem,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    lb->in_size = FALSE;
    lb_sync_size(lb);
}

/* ------------------------------------------------------------------ drawing */
typedef struct PCTX {
    HDC dc;
    HBRUSH br;
    COLORREF fg, bg;
    HGDIOBJ oldfont;
    BOOL enabled;
    BOOL focus;
} PCTX;

static BOOL show_focus(LB *lb)
{
    if (lb->combo)      /* the dropped list shows its current item as focused */
        return (GetWindowLongA(lb->self, GWL_STYLE) & WS_POPUP) != 0;
    return lb->focused;
}

static void ctx_begin(LB *lb, HDC dc, PCTX *c)
{
    HWND to = lb->combo ? lb->combo : lb->notify;
    HBRUSH br = NULL;
    c->dc = dc;
    c->oldfont = lb->font ? SelectObject(dc, lb->font) : NULL;
    if (to)
        br = (HBRUSH)SendMessageA(to, WM_CTLCOLORLISTBOX, (WPARAM)dc, (LPARAM)lb->self);
    if (!br)
        br = (HBRUSH)DefWindowProcA(lb->self, WM_CTLCOLORLISTBOX, (WPARAM)dc, (LPARAM)lb->self);
    c->br = br;
    c->fg = GetTextColor(dc);
    c->bg = GetBkColor(dc);
    c->enabled = IsWindowEnabled(lb->self);
    c->focus = show_focus(lb);
}

static void ctx_end(LB *lb, PCTX *c)
{
    if (c->oldfont)
        SelectObject(c->dc, c->oldfont);
}

static int next_tab(LB *lb, int pos)
{
    int step;
    if (lb->ntabs >= 2) {
        int last = 0;
        for (int k = 0; k < lb->ntabs; k++) {
            int t = dlu_x(lb, lb->tabs[k]);
            if (t > pos)
                return t;
            last = t;
        }
        step = dlu_x(lb, LB_DEFAULT_TAB);
        if (step <= 0)
            step = 8;
        return last + ((pos - last) / step + 1) * step;
    }
    step = dlu_x(lb, lb->ntabs == 1 ? lb->tabs[0] : LB_DEFAULT_TAB);
    if (step <= 0)
        step = 8;
    return (pos / step + 1) * step;
}

static void lb_text(LB *lb, HDC dc, int x, int y, const RECT *clip, const char *s)
{
    int n = lstrlenA(s);
    if (!(lb->style & LBS_USETABSTOPS)) {
        ExtTextOutA(dc, x, y, ETO_CLIPPED, clip, s, n, NULL);
        return;
    }
    int pos = 0;
    while (n > 0) {
        int k = 0;
        while (k < n && s[k] != '\t')
            k++;
        if (k) {
            SIZE sz;
            ExtTextOutA(dc, x + pos, y, ETO_CLIPPED, clip, s, k, NULL);
            if (GetTextExtentPoint32A(dc, s, k, &sz))
                pos += sz.cx;
        }
        if (k < n) {
            pos = next_tab(lb, pos);
            k++;
        }
        s += k;
        n -= k;
    }
}

static void draw_item(LB *lb, PCTX *c, int i, const RECT *r, UINT action)
{
    BOOL sel = item_sel(lb, i);
    BOOL focus = c->focus && i == lb->caret;
    if (is_od(lb)) {
        DRAWITEMSTRUCT dis;
        UINT type, id;
        HWND item, to;
        od_ident(lb, &type, &id, &item, &to);
        if (action == ODA_DRAWENTIRE)
            FillRect(c->dc, r, c->br);
        dis.CtlType = type;
        dis.CtlID = id;
        dis.itemID = (UINT)i;
        dis.itemAction = action;
        dis.itemState = (sel ? ODS_SELECTED : 0) | (focus ? ODS_FOCUS : 0) | (!c->enabled ? ODS_DISABLED : 0);
        dis.hwndItem = item;
        dis.hDC = c->dc;
        dis.rcItem = *r;
        dis.itemData = (i >= 0 && i < lb->count) ? lb->items[i].data : 0;
        if (to)
            SendMessageA(to, WM_DRAWITEM, id, (LPARAM)&dis);
        SetTextColor(c->dc, c->fg);
        SetBkColor(c->dc, c->bg);
        return;
    }
    /* plain lists redraw the whole item whatever the action: no XOR state to keep */
    COLORREF fg = c->fg;
    HBRUSH b = c->br;
    if (sel) {
        b = GetSysColorBrush(COLOR_HIGHLIGHT);
        fg = GetSysColor(COLOR_HIGHLIGHTTEXT);
    }
    if (!c->enabled)
        fg = GetSysColor(COLOR_GRAYTEXT);
    FillRect(c->dc, r, b);
    if (i >= 0 && i < lb->count && lb->items[i].str) {
        int y = r->top + (r->bottom - r->top - lb->font_h) / 2;
        SetTextColor(c->dc, fg);
        SetBkMode(c->dc, TRANSPARENT);
        lb_text(lb, c->dc, r->left + LB_TEXT_MARGIN, y, r, lb->items[i].str);
        SetTextColor(c->dc, c->fg);
    }
    if (focus)
        DrawFocusRect(c->dc, r);
}

/* draw one item now (interactive changes); nothing when redraw is off or hidden */
static void lb_repaint(LB *lb, int i, UINT action)
{
    RECT r, cl, t;
    if (!lb->redraw || i < 0 || i >= lb->count || !IsWindowVisible(lb->self))
        return;
    lb_item_rect(lb, i, &r);
    SetRect(&cl, 0, 0, lb->cw, lb->ch);
    if (!IntersectRect(&t, &r, &cl))
        return;
    HDC dc = GetDC(lb->self);
    if (!dc)
        return;
    PCTX c;
    ctx_begin(lb, dc, &c);
    draw_item(lb, &c, i, &r, action);
    ctx_end(lb, &c);
    ReleaseDC(lb->self, dc);
}

static void repaint_focus(LB *lb, int i)
{
    if (show_focus(lb))
        lb_repaint(lb, i, ODA_FOCUS);
}

static void lb_paint(LB *lb, HDC dc, const RECT *upd)
{
    PCTX c;
    RECT r, t, full;
    ctx_begin(lb, dc, &c);
    SetRect(&full, 0, 0, lb->cw, lb->ch);
    if (!upd)
        upd = &full;
    if (is_mcol(lb)) {
        int rows = rows_per_col(lb), used = rows * lb->item_h, i;
        for (i = lb->top; i < lb->count; i++) {
            lb_item_rect(lb, i, &r);
            if (r.left >= lb->cw)
                break;
            if (IntersectRect(&t, &r, upd))
                draw_item(lb, &c, i, &r, ODA_DRAWENTIRE);
        }
        if (used < lb->ch) {
            SetRect(&r, 0, used, lb->cw, lb->ch);
            FillRect(dc, &r, c.br);
        }
        if (i >= lb->count) {
            int n = lb->count - lb->top, col = n / rows, row = n % rows, x = col * lb->colw;
            if (row) {
                SetRect(&r, x, row * lb->item_h, x + lb->colw, used);
                FillRect(dc, &r, c.br);
                x += lb->colw;
            }
            if (x < lb->cw) {
                SetRect(&r, x, 0, lb->cw, used);
                FillRect(dc, &r, c.br);
            }
        }
    } else {
        int y = 0;
        for (int i = lb->top; i < lb->count && y < lb->ch; i++) {
            lb_item_rect(lb, i, &r);
            if (IntersectRect(&t, &r, upd))
                draw_item(lb, &c, i, &r, ODA_DRAWENTIRE);
            y = r.bottom;
        }
        if (y < lb->ch) {
            SetRect(&r, 0, y, lb->cw, lb->ch);
            FillRect(dc, &r, c.br);
        }
    }
    if (lb->count == 0 && c.focus) {
        /* an empty list still shows where the focus is */
        SetRect(&r, 0, 0, is_mcol(lb) ? lb->colw : lb->cw, lb->item_h);
        if (is_od(lb)) {
            DRAWITEMSTRUCT dis;
            UINT type, id;
            HWND item, to;
            od_ident(lb, &type, &id, &item, &to);
            dis.CtlType = type;
            dis.CtlID = id;
            dis.itemID = (UINT)-1;
            dis.itemAction = ODA_FOCUS;
            dis.itemState = ODS_FOCUS | (!c.enabled ? ODS_DISABLED : 0);
            dis.hwndItem = item;
            dis.hDC = dc;
            dis.rcItem = r;
            dis.itemData = 0;
            if (to)
                SendMessageA(to, WM_DRAWITEM, id, (LPARAM)&dis);
        } else {
            DrawFocusRect(dc, &r);
        }
    }
    ctx_end(lb, &c);
}

/* ------------------------------------------------------------------ storage */
static BOOL lb_reserve(LB *lb, int n)
{
    if (n <= lb->cap)
        return TRUE;
    int nc = lb->cap ? lb->cap : 16;
    while (nc < n) {
        if (nc > 0x3FFFFFF)
            return FALSE;
        nc *= 2;
    }
    LBITEM *p = lb->items ? HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, lb->items, nc * sizeof(LBITEM))
                          : lb_zalloc(nc * sizeof(LBITEM));
    if (!p)
        return FALSE;
    lb->items = p;
    lb->cap = nc;
    return TRUE;
}

/* insert at index (-1 = end), or at the sorted position; returns the index,
 * LB_ERR or LB_ERRSPACE */
static int lb_insert(LB *lb, int index, LPCSTR s, BOOL sorted)
{
    HWND h = lb->self;
    ULONG_PTR data = 0;
    char *copy = NULL;
    if (has_str(lb)) {
        copy = lb_strdup(s ? s : "");
        if (!copy) {
            lb_notify(lb, LBN_ERRSPACE);
            return LB_ERRSPACE;
        }
    } else if (!(lb->style & LBS_NODATA)) {
        data = (ULONG_PTR)s;
    }
    if (sorted) {
        int lo = 0, hi = lb->count;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            int c = lb_compare(lb, copy ? copy : "", data, mid);
            if (!lb_alive(h, lb)) {
                lb_mfree(copy);
                return LB_ERR;
            }
            if (c < 0)
                hi = mid;
            else
                lo = mid + 1;
        }
        index = lo;
    } else if (index < 0 || index > lb->count) {
        if (index != -1) {
            lb_mfree(copy);
            return LB_ERR;
        }
        index = lb->count;
    }
    if (!lb_reserve(lb, lb->count + 1)) {
        lb_mfree(copy);
        lb_notify(lb, LBN_ERRSPACE);
        return LB_ERRSPACE;
    }
    memmove(&lb->items[index + 1], &lb->items[index], (lb->count - index) * sizeof(LBITEM));
    LBITEM *it = &lb->items[index];
    memset(it, 0, sizeof *it);
    it->str = copy;
    it->data = data;
    it->h = (WORD)lb->item_h;
    lb->count++;
    if (!is_multi(lb) && lb->sel >= index)
        lb->sel++;
    if (lb->count > 1) {
        if (lb->caret >= index)
            lb->caret++;
        if (lb->anchor >= index)
            lb->anchor++;
    }
    if (is_var(lb)) {
        int ih = od_measure(lb, index, has_str(lb) ? (ULONG_PTR)s : data);
        if (!lb_alive(h, lb))
            return index;
        if (index < lb->count)
            lb->items[index].h = (WORD)ih;
    }
    lb_invalidate(lb);
    lb_update_scroll(lb);
    return index;
}

static int lb_delete(LB *lb, int i)
{
    HWND h = lb->self;
    if (i < 0 || i >= lb->count)
        return LB_ERR;
    od_delete(lb, i);
    if (!lb_alive(h, lb) || i >= lb->count)
        return LB_ERR;
    lb_mfree(lb->items[i].str);
    memmove(&lb->items[i], &lb->items[i + 1], (lb->count - i - 1) * sizeof(LBITEM));
    lb->count--;
    if (!is_multi(lb)) {
        if (lb->sel == i)
            lb->sel = -1;
        else if (lb->sel > i)
            lb->sel--;
    }
    if (lb->caret > i || lb->caret >= lb->count)
        lb->caret--;
    if (lb->caret < 0)
        lb->caret = 0;
    if (lb->anchor > i || lb->anchor >= lb->count)
        lb->anchor--;
    if (lb->anchor < 0)
        lb->anchor = 0;
    lb_clamp(lb);
    lb_invalidate(lb);
    lb_update_scroll(lb);
    return lb->count;
}

/* quiet: the window is going away, no repainting */
static void lb_reset(LB *lb, BOOL quiet)
{
    HWND h = lb->self;
    for (int i = 0; i < lb->count; i++) {
        od_delete(lb, i);
        if (!lb_alive(h, lb))
            return;
    }
    for (int i = 0; i < lb->count; i++)
        lb_mfree(lb->items[i].str);
    lb->count = 0;
    lb->sel = -1;
    lb->caret = 0;
    lb->anchor = 0;
    lb->top = 0;
    lb->track = TRK_NONE;
    if (quiet)
        return;
    lb_invalidate(lb);
    lb_update_scroll(lb);
}

static int lb_set_count(LB *lb, int n)
{
    if (n < 0)
        return LB_ERR;
    if (!lb_reserve(lb, n))
        return LB_ERRSPACE;
    if (n > lb->count)
        memset(&lb->items[lb->count], 0, (n - lb->count) * sizeof(LBITEM));
    for (int i = lb->count; i < n; i++)
        lb->items[i].h = (WORD)lb->item_h;
    lb->count = n;
    if (lb->sel >= n)
        lb->sel = -1;
    if (lb->caret >= n)
        lb->caret = n > 0 ? n - 1 : 0;
    if (lb->anchor >= n)
        lb->anchor = n > 0 ? n - 1 : 0;
    lb_clamp(lb);
    lb_invalidate(lb);
    lb_update_scroll(lb);
    return 0;
}

/* ------------------------------------------------------------------ searching */
static BOOL lb_match(LB *lb, int i, LPCSTR s, int plen, BOOL exact)
{
    LBITEM *it = &lb->items[i];
    if (!has_str(lb)) {
        if (lb->style & LBS_NODATA)
            return FALSE;
        if (is_sorted(lb))
            return lb_compare(lb, "", (ULONG_PTR)s, i) == 0;
        return it->data == (ULONG_PTR)s;
    }
    const char *t = it->str ? it->str : "";
    if (!s)
        s = "";
    int sl = plen >= 0 ? plen : lstrlenA(s), tl = lstrlenA(t);
    if (exact)
        return CompareStringA(lb->lcid, NORM_IGNORECASE, t, tl, s, sl) == CSTR_EQUAL;
    if (tl < sl)
        return FALSE;
    return CompareStringA(lb->lcid, NORM_IGNORECASE, t, sl, s, sl) == CSTR_EQUAL;
}

/* search after 'start' (-1: from the top), wrapping round to 'start' itself */
static int lb_find(LB *lb, int start, LPCSTR s, int plen, BOOL exact)
{
    HWND h = lb->self;
    int n = lb->count;
    if (n <= 0)
        return LB_ERR;
    if (start < -1 || start >= n)
        start = -1;
    for (int k = 1; k <= n && k <= lb->count; k++) {
        int i = (start + k) % n;
        if (i >= lb->count)
            break;
        BOOL m = lb_match(lb, i, s, plen, exact);
        if (!lb_alive(h, lb))
            return LB_ERR;
        if (m)
            return i;
    }
    return LB_ERR;
}

/* ------------------------------------------------------------------ selection */
static void set_item_sel(LB *lb, int i, BOOL on)
{
    if (i < 0 || i >= lb->count)
        return;
    BYTE v = on ? 1 : 0;
    if (lb->items[i].sel == v)
        return;
    lb->items[i].sel = v;
    lb->changed = TRUE;
    lb_repaint(lb, i, ODA_SELECT);
}

static void set_cur(LB *lb, int i)
{
    if (i == lb->sel)
        return;
    int old = lb->sel;
    lb->sel = i;
    lb->changed = TRUE;
    lb_repaint(lb, old, ODA_SELECT);
    lb_repaint(lb, i, ODA_SELECT);
}

static void select_range(LB *lb, int a, int b, BOOL on, BOOL clear_others)
{
    if (a > b) {
        int t = a;
        a = b;
        b = t;
    }
    for (int i = 0; i < lb->count; i++) {
        if (i >= a && i <= b)
            set_item_sel(lb, i, on);
        else if (clear_others)
            set_item_sel(lb, i, FALSE);
    }
}

/* hide the focus rectangle during a change; show_caret puts it back */
static void hide_caret(LB *lb)
{
    int old = lb->caret;
    lb->caret = -1;
    repaint_focus(lb, old);
}
static void show_caret(LB *lb, int i, BOOL partial)
{
    lb->caret = i;
    lb_make_visible(lb, i, partial);
    repaint_focus(lb, i);
}

static void set_caret(LB *lb, int i, BOOL partial)
{
    if (i == lb->caret) {
        lb_make_visible(lb, i, partial);
        return;
    }
    hide_caret(lb);
    show_caret(lb, i, partial);
}

/* the keyboard's move: caret to i, selection by list type and modifiers */
static void lb_goto(LB *lb, int i, BOOL shift, BOOL ctrl)
{
    if (lb->count <= 0)
        return;
    if (i < 0)
        i = 0;
    if (i >= lb->count)
        i = lb->count - 1;
    hide_caret(lb);
    if (lb->style & LBS_NOSEL) {
    } else if (!is_multi(lb)) {
        set_cur(lb, i);
    } else if (lb->style & LBS_EXTENDEDSEL) {
        if (shift)
            select_range(lb, lb->anchor, i, TRUE, !ctrl);
        else if (!ctrl) {
            select_range(lb, i, i, TRUE, TRUE);
            lb->anchor = i;
        }
    }
    show_caret(lb, i, FALSE);
}

static void lb_scroll_timer(LB *lb, BOOL on)
{
    if (on && !lb->timer_on) {
        SetTimer(lb->self, LB_SCROLL_TIMER, LB_SCROLL_RATE, NULL);
        lb->timer_on = TRUE;
    } else if (!on && lb->timer_on) {
        KillTimer(lb->self, LB_SCROLL_TIMER);
        lb->timer_on = FALSE;
    }
}

static void lb_end_track(LB *lb)
{
    if (!lb->tracking)
        return;
    lb->tracking = FALSE;
    lb_scroll_timer(lb, FALSE);
    if (GetCapture() == lb->self)
        ReleaseCapture();
}

/* ------------------------------------------------------------------ keyboard */
static void lb_hscroll(LB *lb, int code, WPARAM wp);

static void lb_keydown(LB *lb, UINT vk)
{
    HWND h = lb->self;
    int caret = lb->caret;
    if ((lb->style & LBS_WANTKEYBOARDINPUT) && lb->notify && !lb->combo) {
        LRESULT r = SendMessageA(lb->notify, WM_VKEYTOITEM, MAKEWPARAM(vk, caret), (LPARAM)h);
        if (!lb_alive(h, lb) || r == -2)
            return;
        if (r >= 0 && r < lb->count)
            caret = (int)r;
    }
    if (lb->count <= 0)
        return;
    BOOL shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0;
    int i = caret < 0 ? 0 : caret, rows = is_mcol(lb) ? rows_per_col(lb) : 1;
    int page = is_mcol(lb) ? rows * vis_cols(lb) : lb_page(lb);
    if (!is_mcol(lb) && page > 1)
        page--;
    lb->changed = FALSE;
    /* with nothing selected, the first movement selects the focus item itself */
    BOOL none = !is_multi(lb) && !(lb->style & LBS_NOSEL) && lb->sel < 0 && caret < lb->count;
    BOOL move = vk == VK_UP || vk == VK_DOWN || vk == VK_LEFT || vk == VK_RIGHT || vk == VK_PRIOR || vk == VK_NEXT;
    BOOL hscrolls = (vk == VK_LEFT || vk == VK_RIGHT) && !is_mcol(lb) && lb->want_h && lb->hext > lb->cw;
    if (none && move && !hscrolls) {
        lb_goto(lb, i, shift, ctrl);
        if (lb->changed)
            lb_notify(lb, LBN_SELCHANGE);
        return;
    }
    switch (vk) {
    case VK_UP:
        i--;
        break;
    case VK_DOWN:
        i++;
        break;
    case VK_LEFT:
        if (is_mcol(lb))
            i -= rows;
        else if (lb->want_h && lb->hext > lb->cw) {
            lb_hscroll(lb, SB_LINELEFT, 0);
            return;
        } else
            i--;
        break;
    case VK_RIGHT:
        if (is_mcol(lb))
            i += rows;
        else if (lb->want_h && lb->hext > lb->cw) {
            lb_hscroll(lb, SB_LINERIGHT, 0);
            return;
        } else
            i++;
        break;
    case VK_PRIOR:
        i -= page;
        break;
    case VK_NEXT:
        i += page;
        break;
    case VK_HOME:
        i = 0;
        break;
    case VK_END:
        i = lb->count - 1;
        break;
    case VK_SPACE:
        if (i >= lb->count)
            i = lb->count - 1;
        if (lb->style & LBS_MULTIPLESEL) {
            set_item_sel(lb, i, !lb->items[i].sel);
            lb->anchor = i;
        } else if (lb->style & LBS_EXTENDEDSEL) {
            if (ctrl) {
                set_item_sel(lb, i, !lb->items[i].sel);
                lb->anchor = i;
            } else if (shift) {
                select_range(lb, lb->anchor, i, TRUE, TRUE);
            } else {
                select_range(lb, i, i, TRUE, TRUE);
                lb->anchor = i;
            }
        } else {
            return;
        }
        if (lb->changed)
            lb_notify(lb, LBN_SELCHANGE);
        return;
    default:
        return;
    }
    lb_goto(lb, i, shift, ctrl);
    if (lb->changed)
        lb_notify(lb, LBN_SELCHANGE);
}

static void lb_char(LB *lb, UINT ch)
{
    HWND h = lb->self;
    if (!has_str(lb)) {
        if ((lb->style & LBS_WANTKEYBOARDINPUT) && lb->notify && !lb->combo) {
            LRESULT r = SendMessageA(lb->notify, WM_CHARTOITEM, MAKEWPARAM(ch, lb->caret), (LPARAM)h);
            if (!lb_alive(h, lb))
                return;
            if (r >= 0 && r < lb->count) {
                lb->changed = FALSE;
                lb_goto(lb, (int)r, FALSE, FALSE);
                if (lb->changed)
                    lb_notify(lb, LBN_SELCHANGE);
            }
        }
        return;
    }
    if (ch < ' ' || lb->count <= 0)
        return;
    DWORD now = GetTickCount();
    if (now - lb->typetime > LB_TYPE_TIMEOUT)
        lb->typelen = 0;
    if (ch == ' ' && (is_multi(lb) || lb->typelen == 0))
        return;
    lb->typetime = now;
    if (lb->typelen < (int)sizeof lb->type - 1)
        lb->type[lb->typelen++] = (char)ch;
    lb->type[lb->typelen] = 0;
    /* one key repeated cycles through the items starting with it */
    BOOL same = TRUE;
    for (int k = 1; k < lb->typelen; k++)
        if (CompareStringA(lb->lcid, NORM_IGNORECASE, &lb->type[k], 1, lb->type, 1) != CSTR_EQUAL)
            same = FALSE;
    int i = same ? lb_find(lb, lb->caret, lb->type, 1, FALSE)
                 : lb_find(lb, lb->caret - 1, lb->type, lb->typelen, FALSE);
    if (!lb_alive(h, lb) || i < 0)
        return;
    lb->changed = FALSE;
    lb_goto(lb, i, FALSE, FALSE);
    if (lb->changed)
        lb_notify(lb, LBN_SELCHANGE);
}

/* ------------------------------------------------------------------ mouse */
static void lb_track_move(LB *lb, int i)
{
    if (i == lb->track_last || i < 0 || i >= lb->count)
        return;
    lb->track_last = i;
    lb->changed = FALSE;
    hide_caret(lb);
    switch (lb->track) {
    case TRK_SINGLE:
        if (!(lb->style & LBS_NOSEL))
            set_cur(lb, i);
        break;
    case TRK_RANGE:
        select_range(lb, lb->anchor, i, TRUE, TRUE);
        break;
    case TRK_CTRLRANGE: {
        int a = lb->anchor < i ? lb->anchor : i, b = lb->anchor < i ? i : lb->anchor;
        for (int k = 0; k < lb->count; k++)
            set_item_sel(lb, k, (k >= a && k <= b) ? lb->anchor_state : lb->items[k].save);
        break;
    }
    }
    show_caret(lb, i, FALSE);
    if (lb->changed)
        lb_notify(lb, LBN_SELCHANGE);
}

static void lb_lbuttondown(LB *lb, int x, int y, UINT keys, BOOL dbl)
{
    HWND h = lb->self;
    if (!lb->focused) {
        /* a combo's list leaves the focus with the combo (and so its edit) */
        HWND f = GetFocus();
        if (!lb->combo)
            SetFocus(h);
        else if (f != lb->combo && !IsChild(lb->combo, f))
            SetFocus(lb->combo);
        if (!lb_alive(h, lb))
            return;
    }
    if (lb->count <= 0)
        return;
    BOOL out;
    int i = lb_item_from_pt(lb, x, y, &out);
    if (i < 0)
        return;
    BOOL shift = (keys & MK_SHIFT) != 0, ctrl = (keys & MK_CONTROL) != 0;
    lb->changed = FALSE;
    hide_caret(lb);
    if (lb->style & LBS_NOSEL) {
        lb->track = TRK_SINGLE;
    } else if (lb->style & LBS_MULTIPLESEL) {
        set_item_sel(lb, i, !lb->items[i].sel);
        lb->anchor = i;
        lb->track = TRK_NONE;
    } else if (lb->style & LBS_EXTENDEDSEL) {
        if (shift && ctrl) {
            for (int k = 0; k < lb->count; k++)
                lb->items[k].save = lb->items[k].sel;
            lb->anchor_state = 1;
            lb->track = TRK_CTRLRANGE;
            select_range(lb, lb->anchor, i, TRUE, FALSE);
        } else if (shift) {
            select_range(lb, lb->anchor, i, TRUE, TRUE);
            lb->track = TRK_RANGE;
        } else if (ctrl) {
            for (int k = 0; k < lb->count; k++)
                lb->items[k].save = lb->items[k].sel;
            lb->anchor = i;
            lb->anchor_state = lb->items[i].sel ? 0 : 1;
            set_item_sel(lb, i, lb->anchor_state);
            lb->track = TRK_CTRLRANGE;
        } else {
            select_range(lb, i, i, TRUE, TRUE);
            lb->anchor = i;
            lb->track = TRK_RANGE;
        }
    } else {
        set_cur(lb, i);
        lb->track = TRK_SINGLE;
        lb->changed = TRUE;     /* a click notifies even on the selected item */
    }
    show_caret(lb, i, TRUE);
    lb->track_last = i;
    lb->dblclk_due = dbl;
    lb->tracking = TRUE;
    SetCapture(h);
    if (lb->changed)
        lb_notify(lb, LBN_SELCHANGE);
}

static void lb_mousemove(LB *lb, int x, int y)
{
    if (!lb->tracking || lb->track == TRK_NONE || lb->count <= 0)
        return;
    BOOL beyond = is_mcol(lb) ? (x < 0 || x >= lb->cw) : (y < 0 || y >= lb->ch);
    lb_scroll_timer(lb, beyond);
    /* the move itself selects the edge item; the timer walks past it */
    if (x < 0)
        x = 0;
    if (x >= lb->cw)
        x = lb->cw - 1;
    if (y < 0)
        y = 0;
    if (y >= lb->ch)
        y = lb->ch - 1;
    lb_track_move(lb, lb_item_from_pt(lb, x, y, NULL));
}

static void lb_autoscroll(LB *lb)
{
    POINT pt;
    if (!lb->tracking || lb->track == TRK_NONE) {
        lb_scroll_timer(lb, FALSE);
        return;
    }
    GetCursorPos(&pt);
    ScreenToClient(lb->self, &pt);
    int i = lb->track_last, step = is_mcol(lb) ? rows_per_col(lb) : 1;
    int lo = is_mcol(lb) ? pt.x : pt.y, hi = is_mcol(lb) ? lb->cw : lb->ch;
    if (lo < 0)
        i -= step;
    else if (lo >= hi)
        i += step;
    else {
        lb_scroll_timer(lb, FALSE);
        return;
    }
    if (i < 0)
        i = 0;
    if (i >= lb->count)
        i = lb->count - 1;
    lb_track_move(lb, i);
}

static void lb_lbuttonup(LB *lb)
{
    if (!lb->tracking)
        return;
    BOOL dbl = lb->dblclk_due;
    lb->dblclk_due = FALSE;
    lb_end_track(lb);
    if (dbl)
        lb_notify(lb, LBN_DBLCLK);
}

/* ------------------------------------------------------------------ scrolling messages */
static int track_pos(LB *lb, int bar, WPARAM wp)
{
    SCROLLINFO si;
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SIF_TRACKPOS;
    if (GetScrollInfo(lb->self, bar, &si))
        return si.nTrackPos;
    return HIWORD(wp);
}

static void lb_vscroll(LB *lb, int code, WPARAM wp)
{
    if (is_mcol(lb))
        return;
    int t = lb->top, p = lb_page(lb);
    switch (code) {
    case SB_LINEUP:
        t--;
        break;
    case SB_LINEDOWN:
        t++;
        break;
    case SB_PAGEUP:
        if (is_var(lb)) {
            /* back up by as many items as fit above the current top */
            int y = 0;
            while (t > 0 && y + lb->items[t - 1].h <= lb->ch) {
                y += lb->items[t - 1].h;
                t--;
            }
            if (t == lb->top && t > 0)
                t--;
        } else
            t -= p;
        break;
    case SB_PAGEDOWN:
        t += p;
        break;
    case SB_THUMBTRACK:
    case SB_THUMBPOSITION:
        t = track_pos(lb, SB_VERT, wp);
        break;
    case SB_TOP:
        t = 0;
        break;
    case SB_BOTTOM:
        t = lb->count;
        break;
    default:
        return;
    }
    lb_set_top(lb, t);
}

static void lb_hscroll(LB *lb, int code, WPARAM wp)
{
    if (is_mcol(lb)) {
        int rows = rows_per_col(lb), col = lb->top / rows, vc = vis_cols(lb);
        switch (code) {
        case SB_LINELEFT:
            col--;
            break;
        case SB_LINERIGHT:
            col++;
            break;
        case SB_PAGELEFT:
            col -= vc;
            break;
        case SB_PAGERIGHT:
            col += vc;
            break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION:
            col = track_pos(lb, SB_HORZ, wp);
            break;
        case SB_LEFT:
            col = 0;
            break;
        case SB_RIGHT:
            col = lb->count;
            break;
        default:
            return;
        }
        if (col < 0)
            col = 0;
        if (col > lb->count)
            col = lb->count;
        lb_set_top(lb, col * rows);
        return;
    }
    int x = lb->hpos;
    switch (code) {
    case SB_LINELEFT:
        x -= lb->avgw;
        break;
    case SB_LINERIGHT:
        x += lb->avgw;
        break;
    case SB_PAGELEFT:
        x -= lb->cw;
        break;
    case SB_PAGERIGHT:
        x += lb->cw;
        break;
    case SB_THUMBTRACK:
    case SB_THUMBPOSITION:
        x = track_pos(lb, SB_HORZ, wp);
        break;
    case SB_LEFT:
        x = 0;
        break;
    case SB_RIGHT:
        x = lb->hext;
        break;
    default:
        return;
    }
    lb_set_hpos(lb, x);
}

/* ------------------------------------------------------------------ LB_DIR */
/* DDL_READONLY/HIDDEN/SYSTEM/ARCHIVE have the FILE_ATTRIBUTE_* values */
#define DDL_FILEBITS (DDL_READONLY | DDL_HIDDEN | DDL_SYSTEM | DDL_ARCHIVE)

static BOOL dir_file_wanted(DWORD fa, UINT attr)
{
    if (attr & DDL_EXCLUSIVE) {
        UINT want = attr & DDL_FILEBITS;
        if (want)
            return (fa & want) != 0;
        if (attr & (DDL_DIRECTORY | DDL_DRIVES))
            return FALSE;
        return !(fa & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_READONLY));
    }
    if ((fa & FILE_ATTRIBUTE_HIDDEN) && !(attr & DDL_HIDDEN))
        return FALSE;
    if ((fa & FILE_ATTRIBUTE_SYSTEM) && !(attr & DDL_SYSTEM))
        return FALSE;
    return TRUE;
}

/* files as "name", directories as "[name]", drives as "[-c-]" (Windows 95) */
static int lb_dir(LB *lb, UINT attr, LPCSTR spec)
{
    HWND h = lb->self;
    char name[MAX_PATH + 4];
    int last = LB_ERR;
    if (!has_str(lb))
        return LB_ERR;
    if (!spec || !*spec)
        spec = "*.*";
    if ((attr & (DDL_DRIVES | DDL_EXCLUSIVE)) != (DDL_DRIVES | DDL_EXCLUSIVE) || (attr & (DDL_FILEBITS | DDL_DIRECTORY))) {
        WIN32_FIND_DATAA fd;
        HANDLE f = FindFirstFileA(spec, &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do {
                DWORD fa = fd.dwFileAttributes;
                const char *nm = fd.cFileName;
                if (fa & FILE_ATTRIBUTE_DIRECTORY) {
                    if (!(attr & DDL_DIRECTORY))
                        continue;
                    if (nm[0] == '.' && !nm[1])
                        continue;
                    if ((fa & FILE_ATTRIBUTE_HIDDEN) && !(attr & DDL_HIDDEN))
                        continue;
                    rtl_snprintf(name, sizeof name, "[%s]", nm);
                } else {
                    if (!dir_file_wanted(fa, attr))
                        continue;
                    lstrcpynA(name, nm, sizeof name);
                }
                int r = lb_insert(lb, -1, name, is_sorted(lb));
                if (!lb_alive(h, lb)) {
                    FindClose(f);
                    return LB_ERR;
                }
                if (r == LB_ERRSPACE) {
                    FindClose(f);
                    return LB_ERRSPACE;
                }
                if (r >= 0)
                    last = r;
            } while (FindNextFileA(f, &fd));
            FindClose(f);
        }
    }
    if (attr & DDL_DRIVES) {
        DWORD m = GetLogicalDrives();
        for (int d = 0; d < 26; d++) {
            if (!(m & (1u << d)))
                continue;
            rtl_snprintf(name, sizeof name, "[-%c-]", 'a' + d);
            int r = lb_insert(lb, -1, name, is_sorted(lb));
            if (!lb_alive(h, lb))
                return LB_ERR;
            if (r == LB_ERRSPACE)
                return LB_ERRSPACE;
            if (r >= 0)
                last = r;
        }
    }
    return last;
}

/* ------------------------------------------------------------------ creation */
static void lb_fix_style(DWORD *ps)
{
    DWORD s = *ps;
    if (s & LBS_OWNERDRAWVARIABLE) {
        if (s & LBS_MULTICOLUMN)
            s = (s & ~LBS_OWNERDRAWVARIABLE) | LBS_OWNERDRAWFIXED;
        else
            s &= ~LBS_OWNERDRAWFIXED;
    }
    if ((s & LBS_NODATA) && ((s & (LBS_HASSTRINGS | LBS_SORT)) || !(s & LBS_OWNERDRAWFIXED)))
        s &= ~LBS_NODATA;
    if (s & LBS_EXTENDEDSEL)
        s &= ~LBS_MULTIPLESEL;
    if (s & LBS_NOSEL)
        s &= ~(LBS_MULTIPLESEL | LBS_EXTENDEDSEL);
    *ps = s;
}

static LRESULT lb_create(HWND h, CREATESTRUCTA *cs)
{
    LB *lb = lb_zalloc(sizeof *lb);
    if (!lb)
        return -1;
    lb->self = h;
    lb->notify = cs->hwndParent;
    lb->combo = (HWND)GetWindowLongA(h, 4);
    if (lb->combo && !IsWindow(lb->combo))
        lb->combo = NULL;
    lb->id = (UINT)GetWindowLongA(h, GWL_ID);
    lb->style = cs->style;
    lb_fix_style(&lb->style);
    lb->want_v = (cs->style & WS_VSCROLL) != 0;
    lb->want_h = (cs->style & WS_HSCROLL) != 0;
    lb->sel = -1;
    lb->redraw = !(lb->style & LBS_NOREDRAW);
    lb->lcid = GetUserDefaultLCID();
    SetWindowLongA(h, 0, (LONG)lb);
    lb_sync_size(lb);
    lb_font_metrics(lb);
    lb->item_h = lb->font_h;
    lb->colw = lb->avgw * 16;
    if (lb->style & LBS_OWNERDRAWFIXED) {
        lb->item_h = od_measure(lb, 0, 0);
        if (!lb_alive(h, lb))
            return -1;
    }
    lb_integral(lb);
    /* replace DefWindowProc's placeholder range even when drawing starts off */
    BOOL redraw = lb->redraw;
    lb->redraw = TRUE;
    lb_update_scroll(lb);
    lb->redraw = redraw;
    return 0;
}

static void lb_destroy(LB *lb)
{
    for (int i = 0; i < lb->count; i++)
        lb_mfree(lb->items[i].str);
    lb_mfree(lb->items);
    lb_mfree(lb->tabs);
    lb_mfree(lb);
}

/* ------------------------------------------------------------------ the window procedure */
LRESULT WINAPI ListBoxWndProcA(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    LB *lb = lb_get(h);
    if (!lb) {
        if (msg == WM_CREATE)
            return lb_create(h, (CREATESTRUCTA *)lp);
        if (msg == WM_GETDLGCODE)
            return DLGC_WANTARROWS | DLGC_WANTCHARS;
        return DefWindowProcA(h, msg, wp, lp);
    }
    switch (msg) {
    /* -------------------------------------------------- window messages */
    case WM_DESTROY:
        lb_end_track(lb);
        lb_scroll_timer(lb, FALSE);
        lb_reset(lb, TRUE);
        return 0;
    case WM_NCDESTROY:
        SetWindowLongA(h, 0, 0);
        lb_destroy(lb);
        return DefWindowProcA(h, msg, wp, lp);
    case WM_PAINT:
    case WM_PRINTCLIENT: {
        if (wp) {
            RECT r;
            SetRect(&r, 0, 0, lb->cw, lb->ch);
            lb_paint(lb, (HDC)wp, &r);
            return 0;
        }
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (dc && lb->redraw)
            lb_paint(lb, dc, &ps.rcPaint);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;       /* WM_PAINT covers the whole client area */
    case WM_SIZE:
        lb_sync_size(lb);
        if (!lb->in_sb && !lb->in_size)
            lb_integral(lb);
        lb_clamp(lb);
        lb_update_scroll(lb);
        lb_invalidate(lb);
        return 0;
    case WM_SETFONT:
        lb->font = (HFONT)wp;
        lb_font_metrics(lb);
        if (!is_od(lb))
            lb->item_h = lb->font_h;
        lb_integral(lb);
        lb_clamp(lb);
        lb_update_scroll(lb);
        if (LOWORD(lp))
            InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_GETFONT:
        return (LRESULT)lb->font;
    case WM_SETREDRAW:
        lb->redraw = wp != 0;
        if (lb->redraw) {
            lb_clamp(lb);
            lb_update_scroll(lb);
            InvalidateRect(h, NULL, TRUE);
        }
        return 0;
    case WM_ENABLE:
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_STYLECHANGED:
        if (wp == (WPARAM)GWL_STYLE && lp) {
            DWORD s = ((STYLESTRUCT *)lp)->styleNew;
            /* the list layout bits are fixed at creation; the rest follow */
            const DWORD fixed = LBS_OWNERDRAWFIXED | LBS_OWNERDRAWVARIABLE | LBS_HASSTRINGS | LBS_NODATA |
                                LBS_MULTICOLUMN | LBS_MULTIPLESEL | LBS_EXTENDEDSEL | LBS_NOSEL;
            lb->style = (lb->style & fixed) | (s & ~fixed);
            InvalidateRect(h, NULL, TRUE);
        }
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTARROWS | DLGC_WANTCHARS;
    case WM_SETFOCUS:
        lb->focused = TRUE;
        if (lb->count)
            repaint_focus(lb, lb->caret);
        else
            InvalidateRect(h, NULL, TRUE);
        lb_notify(lb, LBN_SETFOCUS);
        return 0;
    case WM_KILLFOCUS:
        if (lb->tracking) {
            lb_end_track(lb);
            if (!lb_alive(h, lb))
                return 0;
        }
        if (lb->count) {
            int c = lb->caret;
            lb->caret = -1;         /* ODA_FOCUS without ODS_FOCUS */
            lb_repaint(lb, c, ODA_FOCUS);
            lb->caret = c;
        }
        lb->focused = FALSE;
        if (!lb->count)
            InvalidateRect(h, NULL, TRUE);
        lb_notify(lb, LBN_KILLFOCUS);
        return 0;
    case WM_KEYDOWN:
        lb_keydown(lb, (UINT)wp);
        return 0;
    case WM_CHAR:
        lb_char(lb, (UINT)(BYTE)wp);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        lb_lbuttondown(lb, (short)LOWORD(lp), (short)HIWORD(lp), (UINT)wp, msg == WM_LBUTTONDBLCLK);
        return 0;
    case WM_MOUSEMOVE:
        lb_mousemove(lb, (short)LOWORD(lp), (short)HIWORD(lp));
        return 0;
    case WM_LBUTTONUP:
        lb_lbuttonup(lb);
        return 0;
    case WM_TIMER:
        if (wp == LB_SCROLL_TIMER) {
            lb_autoscroll(lb);
            return 0;
        }
        return DefWindowProcA(h, msg, wp, lp);
    case WM_CAPTURECHANGED:
        if (lb->tracking && (HWND)lp != h) {
            lb->tracking = FALSE;
            lb->dblclk_due = FALSE;
            lb_scroll_timer(lb, FALSE);
            lb_notify(lb, LBN_SELCANCEL);
        }
        return 0;
    case WM_CANCELMODE:
        lb_end_track(lb);
        return 0;
    case WM_VSCROLL:
        lb_vscroll(lb, LOWORD(wp), wp);
        return 0;
    case WM_HSCROLL:
        lb_hscroll(lb, LOWORD(wp), wp);
        return 0;
    case WM_MOUSEWHEEL: {
        lb->wheel += (short)HIWORD(wp);
        int notches = lb->wheel / WHEEL_DELTA;
        lb->wheel -= notches * WHEEL_DELTA;
        if (notches) {
            if (is_mcol(lb))
                lb_set_top(lb, lb->top - notches * rows_per_col(lb));
            else
                lb_set_top(lb, lb->top - notches * LB_WHEEL_LINES);
        }
        return 0;
    }

    /* -------------------------------------------------- adding and removing */
    case LB_ADDSTRING:
    case LB_ADDFILE:
        return lb_insert(lb, -1, (LPCSTR)lp, is_sorted(lb));
    case LB_INSERTSTRING:
        return lb_insert(lb, (int)wp, (LPCSTR)lp, FALSE);
    case LB_DELETESTRING:
        return lb_delete(lb, (int)wp);
    case LB_RESETCONTENT:
        lb_reset(lb, FALSE);
        return 0;
    case LB_DIR:
        return lb_dir(lb, (UINT)wp, (LPCSTR)lp);
    case LB_SETCOUNT:
        if (!(lb->style & LBS_NODATA))
            return LB_ERR;
        return lb_set_count(lb, (int)wp);
    case LB_INITSTORAGE:
        if ((int)wp > 0 && !lb_reserve(lb, lb->count + (int)wp))
            return LB_ERRSPACE;
        return lb->cap;

    /* -------------------------------------------------- items */
    case LB_GETCOUNT:
        return lb->count;
    case LB_GETTEXT: {
        int i = (int)wp;
        if (i < 0 || i >= lb->count || !lp || (lb->style & LBS_NODATA))
            return LB_ERR;
        if (!has_str(lb)) {
            *(ULONG_PTR *)lp = lb->items[i].data;
            return sizeof(ULONG_PTR);
        }
        const char *s = lb->items[i].str ? lb->items[i].str : "";
        int n = lstrlenA(s);
        memcpy((char *)lp, s, n + 1);
        return n;
    }
    case LB_GETTEXTLEN: {
        int i = (int)wp;
        if (i < 0 || i >= lb->count)
            return LB_ERR;
        if (!has_str(lb))
            return sizeof(ULONG_PTR);
        return lstrlenA(lb->items[i].str);
    }
    case LB_GETITEMDATA: {
        int i = (int)wp;
        if (i < 0 || i >= lb->count)
            return LB_ERR;
        return (LRESULT)lb->items[i].data;
    }
    case LB_SETITEMDATA: {
        int i = (int)wp;
        if (lb->style & LBS_NODATA)
            return LB_ERR;
        if (i == -1) {
            for (int k = 0; k < lb->count; k++)
                lb->items[k].data = (ULONG_PTR)lp;
            return 0;
        }
        if (i < 0 || i >= lb->count)
            return LB_ERR;
        lb->items[i].data = (ULONG_PTR)lp;
        return TRUE;
    }
    case LB_FINDSTRING:
        return lb_find(lb, (int)wp, (LPCSTR)lp, -1, FALSE);
    case LB_FINDSTRINGEXACT:
        return lb_find(lb, (int)wp, (LPCSTR)lp, -1, TRUE);
    case LB_SELECTSTRING: {
        int i = lb_find(lb, (int)wp, (LPCSTR)lp, -1, FALSE);
        if (i < 0 || !lb_alive(h, lb))
            return LB_ERR;
        if (lb->style & LBS_NOSEL)
            set_caret(lb, i, FALSE);
        else if (is_multi(lb)) {
            set_item_sel(lb, i, TRUE);
            set_caret(lb, i, FALSE);
        } else {
            hide_caret(lb);
            set_cur(lb, i);
            show_caret(lb, i, FALSE);
        }
        return i;
    }

    /* -------------------------------------------------- selection */
    case LB_SETCURSEL: {
        int i = (int)wp;
        if (is_multi(lb) || (lb->style & LBS_NOSEL))
            return LB_ERR;
        if (i < 0 || i >= lb->count) {
            set_cur(lb, -1);        /* the caret stays where it was */
            return LB_ERR;
        }
        hide_caret(lb);
        set_cur(lb, i);
        show_caret(lb, i, FALSE);
        return i;
    }
    case LB_GETCURSEL:
        if (is_multi(lb))
            return lb->count ? lb->caret : LB_ERR;
        return lb->sel >= 0 ? lb->sel : LB_ERR;
    case LB_SETSEL: {
        int i = (int)lp;
        if (!is_multi(lb))
            return LB_ERR;
        if (i == -1) {
            for (int k = 0; k < lb->count; k++)
                set_item_sel(lb, k, wp != 0);
            return 0;
        }
        if (i < 0 || i >= lb->count)
            return LB_ERR;
        set_item_sel(lb, i, wp != 0);
        set_caret(lb, i, TRUE);
        return 0;
    }
    case LB_GETSEL: {
        int i = (int)wp;
        if (i < 0 || i >= lb->count)
            return LB_ERR;
        return item_sel(lb, i) ? 1 : 0;
    }
    case LB_GETSELCOUNT: {
        if (!is_multi(lb))
            return LB_ERR;
        int n = 0;
        for (int k = 0; k < lb->count; k++)
            n += lb->items[k].sel != 0;
        return n;
    }
    case LB_GETSELITEMS: {
        if (!is_multi(lb))
            return LB_ERR;
        int n = 0, max = (int)wp;
        int *out = (int *)lp;
        if (!out)
            return LB_ERR;
        for (int k = 0; k < lb->count && n < max; k++)
            if (lb->items[k].sel)
                out[n++] = k;
        return n;
    }
    case LB_SELITEMRANGE: {
        if (!is_multi(lb))
            return LB_ERR;
        int a = LOWORD(lp), b = HIWORD(lp);
        if (a > b) {
            int t = a;
            a = b;
            b = t;
        }
        for (int k = a; k <= b && k < lb->count; k++)
            set_item_sel(lb, k, wp != 0);
        return 0;
    }
    case LB_SELITEMRANGEEX: {
        if (!is_multi(lb))
            return LB_ERR;
        int a = (int)wp, b = (int)lp;
        BOOL on = a <= b;
        if (!on) {
            int t = a;
            a = b;
            b = t;
        }
        if (a < 0)
            a = 0;
        for (int k = a; k <= b && k < lb->count; k++)
            set_item_sel(lb, k, on);
        return 0;
    }
    case LB_SETANCHORINDEX: {
        int i = (int)wp;
        if (i < -1 || i >= lb->count)
            return LB_ERR;
        lb->anchor = i < 0 ? 0 : i;
        return 0;
    }
    case LB_GETANCHORINDEX:
        return lb->anchor;
    case LB_SETCARETINDEX: {
        int i = (int)wp;
        if (i < 0 || i >= lb->count)
            return LB_ERR;
        set_caret(lb, i, LOWORD(lp) != 0);
        return 0;
    }
    case LB_GETCARETINDEX:
        if (!is_multi(lb) && lb->sel >= 0)
            return lb->sel;
        return lb->caret;

    /* -------------------------------------------------- view */
    case LB_GETTOPINDEX:
        return lb->top;
    case LB_SETTOPINDEX: {
        int i = (int)wp;
        if (i < 0 || (i >= lb->count && lb->count))
            return LB_ERR;
        lb_set_top(lb, i);
        return 0;
    }
    case LB_GETITEMRECT: {
        int i = (int)wp;
        RECT *r = (RECT *)lp;
        if (!r || i < 0 || (i >= lb->count && !(i == 0 && lb->count == 0)))
            return LB_ERR;
        lb_item_rect(lb, i, r);
        return 1;
    }
    case LB_ITEMFROMPOINT: {
        BOOL out;
        int i = lb_item_from_pt(lb, (short)LOWORD(lp), (short)HIWORD(lp), &out);
        if (i < 0)
            return MAKELONG(0, 1);
        return MAKELONG(i, out ? 1 : 0);
    }
    case LB_SETITEMHEIGHT: {
        int ih = LOWORD(lp);
        if (ih < 1 || ih > 255)
            return LB_ERR;
        if (is_var(lb)) {
            int i = (int)wp;
            if (i < 0 || i >= lb->count)
                return LB_ERR;
            lb->items[i].h = (WORD)ih;
        } else {
            lb->item_h = ih;
            lb_integral(lb);
        }
        lb_clamp(lb);
        lb_update_scroll(lb);
        lb_invalidate(lb);
        return 0;
    }
    case LB_GETITEMHEIGHT: {
        int i = (int)wp;
        if (is_var(lb)) {
            if (i < 0 || i >= lb->count)
                return lb->count ? LB_ERR : lb->item_h;
            return lb->items[i].h;
        }
        return lb->item_h;
    }
    case LB_SETCOLUMNWIDTH:
        if ((int)wp <= 0)
            return LB_ERR;
        lb->colw = (int)wp;
        lb_clamp(lb);
        lb_update_scroll(lb);
        lb_invalidate(lb);
        return 0;
    case LB_GETHORIZONTALEXTENT:
        return lb->hext;
    case LB_SETHORIZONTALEXTENT:
        if (is_mcol(lb))
            return 0;
        lb->hext = (int)wp < 0 ? 0 : (int)wp;
        lb_clamp(lb);
        lb_update_scroll(lb);
        lb_invalidate(lb);
        return 0;
    case LB_SETTABSTOPS: {
        if (!(lb->style & LBS_USETABSTOPS))
            return FALSE;
        int n = (int)wp;
        int *t = NULL;
        if (n > 0 && lp) {
            t = lb_zalloc(n * sizeof(int));
            if (!t)
                return FALSE;
            memcpy(t, (const int *)lp, n * sizeof(int));
        } else
            n = 0;
        lb_mfree(lb->tabs);
        lb->tabs = t;
        lb->ntabs = n;
        lb_invalidate(lb);
        return TRUE;
    }
    case LB_SETLOCALE: {
        LCID old = lb->lcid;
        lb->lcid = (LCID)wp;
        return (LRESULT)old;
    }
    case LB_GETLOCALE:
        return (LRESULT)lb->lcid;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

/* ------------------------------------------------------------------ DlgDir* */
static BOOL has_wild(const char *s)
{
    for (; *s; s++)
        if (*s == '*' || *s == '?')
            return TRUE;
    return FALSE;
}

static BOOL set_dir(const char *d)
{
    if (SetCurrentDirectoryA(d))
        return TRUE;
    if (d[0] && d[1] == ':' && !d[2]) {
        /* a bare drive: its root when the drive has no current directory of its own */
        char r[4] = { d[0], ':', '\\', 0 };
        return SetCurrentDirectoryA(r);
    }
    return FALSE;
}

/* split "c:\dir\*.txt" into a directory to change to and the spec that stays */
static BOOL dir_split(const char *in, char *dir, int ndir, char *spec, int nspec)
{
    int n = lstrlenA(in), cut = -1;
    dir[0] = 0;
    if (!n) {
        lstrcpynA(spec, "*.*", nspec);
        return TRUE;
    }
    if (!has_wild(in)) {
        DWORD a = GetFileAttributesA(in);
        if ((a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) || (n == 2 && in[1] == ':')) {
            lstrcpynA(dir, in, ndir);
            lstrcpynA(spec, "*.*", nspec);
            return TRUE;
        }
    }
    for (int i = 0; i < n; i++)
        if (in[i] == '\\' || in[i] == '/' || in[i] == ':')
            cut = i;
    if (cut < 0) {
        lstrcpynA(spec, in, nspec);
        return TRUE;
    }
    lstrcpynA(spec, in[cut + 1] ? in + cut + 1 : "*.*", nspec);
    int keep = cut;             /* "dir\x" -> "dir" */
    if (in[cut] == ':' || cut == 0 || in[cut - 1] == ':')
        keep = cut + 1;         /* "c:x" -> "c:", "\x" -> "\", "c:\x" -> "c:\" */
    if (keep >= ndir)
        return FALSE;
    memcpy(dir, in, keep);
    dir[keep] = 0;
    return TRUE;
}

static int dir_list(HWND dlg, LPSTR path, int id_list, int id_static, UINT type, BOOL combo)
{
    char dir[MAX_PATH], spec[MAX_PATH];
    if (!dir_split(path ? path : "", dir, sizeof dir, spec, sizeof spec))
        return FALSE;
    if (dir[0] && !set_dir(dir))
        return FALSE;
    /* the directory part is consumed and the spec stays in the buffer; written
     * only when it changed and fits, since callers often pass a literal "*.*" */
    if (path && dir[0] && lstrlenA(spec) <= lstrlenA(path))
        lstrcpyA(path, spec);
    if (id_list) {
        HWND l = GetDlgItem(dlg, id_list);
        if (!l)
            return FALSE;
        UINT m_reset = combo ? CB_RESETCONTENT : LB_RESETCONTENT, m_dir = combo ? CB_DIR : LB_DIR;
        UINT files = type & (DDL_FILEBITS | DDL_EXCLUSIVE);
        SendMessageA(l, m_reset, 0, 0);
        /* files by the spec; directories and drives always in full, for navigation */
        if (!(type & DDL_EXCLUSIVE) || (type & DDL_FILEBITS) || !(type & (DDL_DIRECTORY | DDL_DRIVES)))
            SendMessageA(l, m_dir, files, (LPARAM)spec);
        if (type & DDL_DIRECTORY)
            SendMessageA(l, m_dir, DDL_DIRECTORY | DDL_EXCLUSIVE, (LPARAM) "*.*");
        if (type & DDL_DRIVES)
            SendMessageA(l, m_dir, DDL_DRIVES | DDL_EXCLUSIVE, (LPARAM) "*.*");
    }
    if (id_static) {
        char cur[MAX_PATH];
        DWORD n = GetCurrentDirectoryA(sizeof cur, cur);
        if (n && n < sizeof cur) {
            for (char *p = cur; *p; p++)
                if (*p >= 'A' && *p <= 'Z')
                    *p += 'a' - 'A';
            HWND s = GetDlgItem(dlg, id_static);
            if (s)
                SetWindowTextA(s, cur);
        }
    }
    return TRUE;
}

/* "[dir]" -> "dir\", "[-c-]" -> "c:", files unchanged; TRUE for a directory or drive */
static BOOL dir_select(HWND dlg, LPSTR out, int n, int id, BOOL combo)
{
    HWND l = GetDlgItem(dlg, id);
    if (out && n > 0)
        out[0] = 0;
    if (!l || !out || n <= 0)
        return FALSE;
    int cur = (int)SendMessageA(l, combo ? CB_GETCURSEL : LB_GETCURSEL, 0, 0);
    if (cur < 0)
        return FALSE;
    int len = (int)SendMessageA(l, combo ? CB_GETLBTEXTLEN : LB_GETTEXTLEN, cur, 0);
    if (len < 0)
        return FALSE;
    char *t = HeapAlloc(GetProcessHeap(), 0, len + 4);
    if (!t)
        return FALSE;
    int got = (int)SendMessageA(l, combo ? CB_GETLBTEXT : LB_GETTEXT, cur, (LPARAM)t);
    if (got < 0)
        got = 0;
    t[got < len ? got : len] = 0;
    BOOL isdir = FALSE;
    if (t[0] == '[') {
        int k = lstrlenA(t);
        isdir = TRUE;
        if (k == 5 && t[1] == '-' && t[3] == '-' && t[4] == ']') {
            t[0] = t[2];
            t[1] = ':';
            t[2] = 0;
        } else {
            if (k >= 2 && t[k - 1] == ']')
                k--;
            memmove(t, t + 1, k - 1);
            t[k - 1] = '\\';
            t[k] = 0;
        }
    }
    lstrcpynA(out, t, n);
    HeapFree(GetProcessHeap(), 0, t);
    return isdir;
}

int WINAPI DlgDirListA(HWND hDlg, LPSTR lpPathSpec, int nIDListBox, int nIDStaticPath, UINT uFileType)
{
    return dir_list(hDlg, lpPathSpec, nIDListBox, nIDStaticPath, uFileType, FALSE);
}

int WINAPI DlgDirListComboBoxA(HWND hDlg, LPSTR lpPathSpec, int nIDComboBox, int nIDStaticPath, UINT uFiletype)
{
    return dir_list(hDlg, lpPathSpec, nIDComboBox, nIDStaticPath, uFiletype, TRUE);
}

WINBOOL WINAPI DlgDirSelectExA(HWND hwndDlg, LPSTR lpString, int chCount, int idListBox)
{
    return dir_select(hwndDlg, lpString, chCount, idListBox, FALSE);
}

WINBOOL WINAPI DlgDirSelectComboBoxExA(HWND hwndDlg, LPSTR lpString, int cchOut, int idComboBox)
{
    return dir_select(hwndDlg, lpString, cchOut, idComboBox, TRUE);
}

/* the path buffer is in/out: the directory part is consumed, the spec stays */
static int dir_list_w(HWND dlg, LPWSTR path, int id_list, int id_static, UINT type, BOOL combo)
{
    char a[MAX_PATH * 2];
    int n = 0;
    if (!path)
        return dir_list(dlg, NULL, id_list, id_static, type, combo);
    while (path[n])
        n++;
    user_w2a_buf(path, n, a, sizeof a);
    int r = dir_list(dlg, a, id_list, id_static, type, combo);
    if (r)
        user_a2w(a, path, n + 1);
    return r;
}

int WINAPI DlgDirListW(HWND hDlg, LPWSTR lpPathSpec, int nIDListBox, int nIDStaticPath, UINT uFileType)
{
    return dir_list_w(hDlg, lpPathSpec, nIDListBox, nIDStaticPath, uFileType, FALSE);
}

int WINAPI DlgDirListComboBoxW(HWND hDlg, LPWSTR lpPathSpec, int nIDComboBox, int nIDStaticPath, UINT uFiletype)
{
    return dir_list_w(hDlg, lpPathSpec, nIDComboBox, nIDStaticPath, uFiletype, TRUE);
}

static BOOL dir_select_w(HWND dlg, LPWSTR out, int n, int id, BOOL combo)
{
    char a[MAX_PATH * 2];
    if (!out || n <= 0)
        return FALSE;
    BOOL r = dir_select(dlg, a, sizeof a, id, combo);
    user_a2w(a, out, n);
    return r;
}

WINBOOL WINAPI DlgDirSelectExW(HWND hwndDlg, LPWSTR lpString, int chCount, int idListBox)
{
    return dir_select_w(hwndDlg, lpString, chCount, idListBox, FALSE);
}

WINBOOL WINAPI DlgDirSelectComboBoxExW(HWND hwndDlg, LPWSTR lpString, int cchOut, int idComboBox)
{
    return dir_select_w(hwndDlg, lpString, cchOut, idComboBox, TRUE);
}
