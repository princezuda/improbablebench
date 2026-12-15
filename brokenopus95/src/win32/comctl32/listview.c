/* SysListView32: items with icons, labels and sub-items shown as large
 * icons, small icons, a list, or a report with a column header. Handles
 * selection and focus, keyboard navigation and incremental search, the
 * scroll bars, callback items (LVN_GETDISPINFO), owner data, sorting,
 * in-place label editing, custom draw and the LVN_* notifications. */
#include "cc.h"

typedef struct {
    char *text;
    int image;
} LVSUB;

typedef struct {
    char *text;
    int image;
    UINT state;
    LPARAM lparam;
    int indent;
    LVSUB *sub;
    int nsub;
    POINT pos;              /* icon views: top-left of the cell, view coordinates */
    BOOL placed;            /* position set by the application */
} LVI;

typedef struct {
    int fmt;
    int cx;
    char *text;
    int sub;
    int image;
} LVCOL;

typedef struct {
    HWND self, notify, header, edit;
    LVI **items;
    int n, alloc;
    LVCOL *cols;
    int ncols;
    HIMAGELIST il_normal, il_small, il_state;
    COLORREF bk, text, textbk;
    HFONT font;
    int font_h;
    UINT cbmask;            /* LVM_SETCALLBACKMASK */
    DWORD exstyle;
    /* owner data */
    int odcount;
    BYTE *odstate;          /* LVIS_SELECTED | LVIS_CUT | LVIS_DROPHILITED per item */
    int focus;
    int mark;               /* selection anchor */
    int hot;
    /* geometry and scrolling */
    int top;                /* report: first visible row */
    int scrollx;            /* report: horizontal pixels; list: first column */
    POINT origin;           /* icon views */
    int list_colw;          /* list view column width (0 = computed) */
    int icon_sx, icon_sy;   /* icon spacing */
    BOOL has_focus;
    BOOL unicode_parent;
    BOOL in_update;
    /* mouse */
    BOOL lbutton_down;
    POINT down_pt;
    int down_item;
    BOOL edit_pending;
    int edit_item;
    BOOL edit_cancel;
    WNDPROC edit_orig;
    /* incremental search */
    char isearch[64];
    DWORD isearch_time;
    BOOL destroying;
} LV;

#define LVTIMER_EDIT 1

static LV *lv_of(HWND h) { return CC_GETSTATE(h); }
static DWORD view(LV *lv) { return GetWindowLongA(lv->self, GWL_STYLE) & LVS_TYPEMASK; }
static DWORD style(LV *lv) { return GetWindowLongA(lv->self, GWL_STYLE); }
static BOOL ownerdata(LV *lv) { return (style(lv) & LVS_OWNERDATA) != 0; }
static int count(LV *lv) { return ownerdata(lv) ? lv->odcount : lv->n; }

static void update_all(LV *lv);

/* ------------------------------------------------------------------ notifications */
static LRESULT notify_hdr(LV *lv, UINT code, NMHDR *nm) { return cc_notify(lv->self, lv->notify, code, nm); }

static LRESULT notify_code(LV *lv, UINT code)
{
    NMHDR nm;
    return notify_hdr(lv, code, &nm);
}

static LPARAM item_param(LV *lv, int i)
{
    if (ownerdata(lv) || i < 0 || i >= lv->n)
        return 0;
    return lv->items[i]->lparam;
}

static LRESULT notify_lv(LV *lv, UINT code, int item, int sub, UINT newst, UINT oldst, UINT changed, POINT pt)
{
    NMLISTVIEW nm;
    memset(&nm, 0, sizeof nm);
    nm.iItem = item;
    nm.iSubItem = sub;
    nm.uNewState = newst;
    nm.uOldState = oldst;
    nm.uChanged = changed;
    nm.ptAction = pt;
    nm.lParam = item_param(lv, item);
    return notify_hdr(lv, code, &nm.hdr);
}

/* LVN_GETDISPINFO for the parts of an item the application supplies */
static void get_dispinfo(LV *lv, int i, int sub, UINT mask, char *buf, int n, int *image, UINT *state, int *indent)
{
    if (lv->unicode_parent) {
        NMLVDISPINFOW di;
        WCHAR wbuf[260];
        memset(&di, 0, sizeof di);
        di.item.mask = mask;
        di.item.iItem = i;
        di.item.iSubItem = sub;
        di.item.stateMask = lv->cbmask;
        di.item.lParam = item_param(lv, i);
        wbuf[0] = 0;
        di.item.pszText = wbuf;
        di.item.cchTextMax = 260;
        notify_hdr(lv, LVN_GETDISPINFOW, &di.hdr);
        if ((mask & LVIF_TEXT) && buf) {
            if (di.item.pszText && di.item.pszText != LPSTR_TEXTCALLBACKW)
                cc_w2a(di.item.pszText, buf, n);
            else
                buf[0] = 0;
        }
        if ((mask & LVIF_IMAGE) && image)
            *image = di.item.iImage;
        if ((mask & LVIF_STATE) && state)
            *state = di.item.state;
        if ((mask & LVIF_INDENT) && indent)
            *indent = di.item.iIndent;
        if (di.item.mask & LVIF_DI_SETITEM && !ownerdata(lv) && i >= 0 && i < lv->n) {
            LVI *it = lv->items[i];
            if ((mask & LVIF_TEXT) && buf && sub == 0 && CC_ISCALLBACK(it->text))
                it->text = cc_strdup(buf);
            if ((mask & LVIF_IMAGE) && image && sub == 0 && it->image == I_IMAGECALLBACK)
                it->image = *image;
        }
        return;
    }
    NMLVDISPINFOA di;
    char abuf[260];
    memset(&di, 0, sizeof di);
    di.item.mask = mask;
    di.item.iItem = i;
    di.item.iSubItem = sub;
    di.item.stateMask = lv->cbmask;
    di.item.lParam = item_param(lv, i);
    abuf[0] = 0;
    di.item.pszText = abuf;
    di.item.cchTextMax = sizeof abuf;
    notify_hdr(lv, LVN_GETDISPINFOA, &di.hdr);
    if ((mask & LVIF_TEXT) && buf) {
        if (di.item.pszText && di.item.pszText != LPSTR_TEXTCALLBACKA)
            lstrcpynA(buf, di.item.pszText, n);
        else
            buf[0] = 0;
    }
    if ((mask & LVIF_IMAGE) && image)
        *image = di.item.iImage;
    if ((mask & LVIF_STATE) && state)
        *state = di.item.state;
    if ((mask & LVIF_INDENT) && indent)
        *indent = di.item.iIndent;
    if (di.item.mask & LVIF_DI_SETITEM && !ownerdata(lv) && i >= 0 && i < lv->n) {
        LVI *it = lv->items[i];
        if ((mask & LVIF_TEXT) && buf && sub == 0 && CC_ISCALLBACK(it->text))
            it->text = cc_strdup(buf);
        if ((mask & LVIF_IMAGE) && image && sub == 0 && it->image == I_IMAGECALLBACK)
            it->image = *image;
    }
}

/* ------------------------------------------------------------------ item access */
static const char *item_text(LV *lv, int i, int sub, char *buf, int n)
{
    buf[0] = 0;
    if (i < 0 || i >= count(lv))
        return buf;
    if (ownerdata(lv)) {
        get_dispinfo(lv, i, sub, LVIF_TEXT, buf, n, NULL, NULL, NULL);
        return buf;
    }
    LVI *it = lv->items[i];
    const char *s = NULL;
    if (sub == 0)
        s = it->text;
    else if (sub < it->nsub)
        s = it->sub[sub].text;
    if (CC_ISCALLBACK(s)) {
        get_dispinfo(lv, i, sub, LVIF_TEXT, buf, n, NULL, NULL, NULL);
        return buf;
    }
    if (s)
        lstrcpynA(buf, s, n);
    return buf;
}

static int item_image(LV *lv, int i, int sub)
{
    if (i < 0 || i >= count(lv))
        return -1;
    int img = -1;
    if (ownerdata(lv)) {
        get_dispinfo(lv, i, sub, LVIF_IMAGE, NULL, 0, &img, NULL, NULL);
        return img;
    }
    LVI *it = lv->items[i];
    img = sub == 0 ? it->image : (sub < it->nsub ? it->sub[sub].image : -1);
    if (img == I_IMAGECALLBACK)
        get_dispinfo(lv, i, sub, LVIF_IMAGE, NULL, 0, &img, NULL, NULL);
    return img;
}

static int item_indent(LV *lv, int i)
{
    if (ownerdata(lv)) {
        int ind = 0;
        get_dispinfo(lv, i, 0, LVIF_INDENT, NULL, 0, NULL, NULL, &ind);
        return ind;
    }
    return i >= 0 && i < lv->n ? lv->items[i]->indent : 0;
}

static UINT item_state(LV *lv, int i)
{
    if (i < 0 || i >= count(lv))
        return 0;
    UINT st;
    if (ownerdata(lv)) {
        st = lv->odstate ? lv->odstate[i] : 0;
        if (lv->cbmask & ~(LVIS_SELECTED | LVIS_FOCUSED)) {
            UINT cb = 0;
            get_dispinfo(lv, i, 0, LVIF_STATE, NULL, 0, NULL, &cb, NULL);
            st = (st & ~lv->cbmask) | (cb & lv->cbmask);
        }
    } else {
        st = lv->items[i]->state;
        if (lv->cbmask) {
            UINT cb = 0;
            get_dispinfo(lv, i, 0, LVIF_STATE, NULL, 0, NULL, &cb, NULL);
            st = (st & ~lv->cbmask) | (cb & lv->cbmask);
        }
    }
    if (i == lv->focus)
        st |= LVIS_FOCUSED;
    else
        st &= ~LVIS_FOCUSED;
    return st;
}

/* ------------------------------------------------------------------ metrics */
static void icon_size(HIMAGELIST il, int *cx, int *cy, int def)
{
    if (!il || !ImageList_GetIconSize(il, cx, cy)) {
        *cx = def;
        *cy = def;
    }
}

static int small_cx(LV *lv)
{
    int cx, cy;
    icon_size(lv->il_small, &cx, &cy, 0);
    return lv->il_small ? cx : 0;
}

static int state_cx(LV *lv)
{
    int cx, cy;
    if (!lv->il_state)
        return 0;
    icon_size(lv->il_state, &cx, &cy, 0);
    return cx;
}

static int row_height(LV *lv)
{
    int cx, cy, sy = 0;
    if (lv->il_small) {
        icon_size(lv->il_small, &cx, &cy, 16);
        sy = cy;
    }
    if (lv->il_state) {
        icon_size(lv->il_state, &cx, &cy, 16);
        sy = CC_MAX(sy, cy);
    }
    return CC_MAX(lv->font_h, sy) + 2;
}

static int header_height(LV *lv)
{
    if (view(lv) != LVS_REPORT || !lv->header || !IsWindowVisible(lv->header))
        return 0;
    RECT r;
    GetWindowRect(lv->header, &r);
    return r.bottom - r.top;
}

static void client(LV *lv, RECT *r)
{
    GetClientRect(lv->self, r);
    r->top += header_height(lv);
}

static int per_page(LV *lv)
{
    RECT r;
    client(lv, &r);
    int n = (r.bottom - r.top) / row_height(lv);
    return n > 0 ? n : 1;
}

static int text_width(LV *lv, const char *s)
{
    HDC dc = GetDC(lv->self);
    HGDIOBJ o = SelectObject(dc, lv->font ? lv->font : cc_gui_font());
    int w = cc_text_width(dc, s);
    SelectObject(dc, o);
    ReleaseDC(lv->self, dc);
    return w;
}

static int list_col_width(LV *lv)
{
    if (lv->list_colw > 0)
        return lv->list_colw;
    int w = 0;
    char buf[260];
    int n = count(lv);
    if (n > 200)
        n = 200;    /* estimate from the first items rather than asking for every one */
    for (int i = 0; i < n; i++)
        w = CC_MAX(w, text_width(lv, item_text(lv, i, 0, buf, sizeof buf)));
    return CC_MAX(small_cx(lv) + state_cx(lv) + w + 12, 60);
}

static void column_rect(LV *lv, int c, RECT *r)
{
    SetRectEmpty(r);
    if (!lv->header || c < 0 || c >= lv->ncols)
        return;
    SendMessageA(lv->header, HDM_GETITEMRECT, c, (LPARAM)r);
    OffsetRect(r, -lv->scrollx, 0);
}

static int total_col_width(LV *lv)
{
    int w = 0;
    for (int c = 0; c < lv->ncols; c++)
        w += lv->cols[c].cx;
    return w;
}

static void small_cell(LV *lv, int *cw, int *ch)
{
    int w = 0;
    char buf[260];
    int n = CC_MIN(count(lv), 200);
    for (int i = 0; i < n; i++)
        w = CC_MAX(w, text_width(lv, item_text(lv, i, 0, buf, sizeof buf)));
    *cw = CC_MIN(small_cx(lv) + state_cx(lv) + w + 12, 180);
    if (*cw < 60)
        *cw = 60;
    *ch = row_height(lv);
}

static void arrange(LV *lv)
{
    DWORD v = view(lv);
    if ((v != LVS_ICON && v != LVS_SMALLICON) || ownerdata(lv))
        return;
    RECT rc;
    GetClientRect(lv->self, &rc);
    int cw, ch;
    if (v == LVS_ICON) {
        cw = lv->icon_sx;
        ch = lv->icon_sy;
    } else
        small_cell(lv, &cw, &ch);
    BOOL left = (style(lv) & LVS_ALIGNMASK) == LVS_ALIGNLEFT;
    int per = left ? CC_MAX(1, (rc.bottom - 2) / ch) : CC_MAX(1, (rc.right - 2) / cw);
    int k = 0;
    for (int i = 0; i < lv->n; i++) {
        LVI *it = lv->items[i];
        if (it->placed && !(style(lv) & LVS_AUTOARRANGE))
            continue;
        int a = k % per, b = k / per;
        it->pos.x = 2 + (left ? b : a) * cw;
        it->pos.y = 2 + (left ? a : b) * ch;
        k++;
    }
}

/* item rectangles in client coordinates */
typedef struct {
    RECT bounds, icon, label, state;
} IRECTS;

static void item_rects(LV *lv, int i, IRECTS *r)
{
    memset(r, 0, sizeof *r);
    DWORD v = view(lv);
    int rh = row_height(lv);
    int scx = state_cx(lv), icx = small_cx(lv);
    char buf[260];
    if (v == LVS_REPORT) {
        RECT c0;
        column_rect(lv, 0, &c0);
        int y = header_height(lv) + (i - lv->top) * rh;
        int ind = item_indent(lv, i) * (icx ? icx : 16);
        int x = c0.left + ind + 2;
        SetRect(&r->state, x, y, x + scx, y + rh);
        x += scx;
        SetRect(&r->icon, x, y, x + icx, y + rh);
        x += icx;
        int right = c0.right;
        if (!(lv->exstyle & LVS_EX_FULLROWSELECT)) {
            int tw = text_width(lv, item_text(lv, i, 0, buf, sizeof buf)) + 6;
            if (x + tw < right)
                right = x + tw;
        }
        SetRect(&r->label, x, y, CC_MAX(x, right), y + rh);
        SetRect(&r->bounds, c0.left, y, c0.left + total_col_width(lv), y + rh);
        if (!(lv->exstyle & LVS_EX_FULLROWSELECT))
            r->bounds.right = CC_MAX(r->bounds.right, r->label.right);
        return;
    }
    if (v == LVS_LIST) {
        int per = per_page(lv), cw = list_col_width(lv);
        int col = i / per - lv->scrollx, row = i % per;
        int x = col * cw, y = row * rh;
        SetRect(&r->state, x, y, x + scx, y + rh);
        x += scx;
        SetRect(&r->icon, x, y, x + icx, y + rh);
        x += icx;
        int tw = text_width(lv, item_text(lv, i, 0, buf, sizeof buf)) + 6;
        SetRect(&r->label, x, y, CC_MIN(x + tw, col * cw + cw - 2), y + rh);
        SetRect(&r->bounds, r->state.left, y, r->label.right, y + rh);
        return;
    }
    if (ownerdata(lv) || i < 0 || i >= lv->n)
        return;
    LVI *it = lv->items[i];
    int x = it->pos.x - lv->origin.x, y = it->pos.y - lv->origin.y;
    if (v == LVS_SMALLICON) {
        SetRect(&r->state, x, y, x + scx, y + rh);
        x += scx;
        SetRect(&r->icon, x, y, x + icx, y + rh);
        x += icx;
        int tw = text_width(lv, item_text(lv, i, 0, buf, sizeof buf)) + 6;
        SetRect(&r->label, x, y, x + tw, y + rh);
        SetRect(&r->bounds, r->state.left, y, r->label.right, y + rh);
        return;
    }
    /* large icons: icon centred in the cell, label wrapped beneath */
    int icx2, icy2;
    icon_size(lv->il_normal, &icx2, &icy2, 32);
    int cw = lv->icon_sx;
    int ix = x + (cw - icx2) / 2;
    SetRect(&r->icon, ix, y + 2, ix + icx2, y + 2 + icy2);
    SetRect(&r->state, r->icon.left - scx, r->icon.bottom - scx, r->icon.left, r->icon.bottom);
    item_text(lv, i, 0, buf, sizeof buf);
    HDC dc = GetDC(lv->self);
    HGDIOBJ o = SelectObject(dc, lv->font ? lv->font : cc_gui_font());
    RECT t = { 0, 0, cw - 4, 0 };
    DrawTextA(dc, buf, -1, &t, DT_CALCRECT | DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
    SelectObject(dc, o);
    ReleaseDC(lv->self, dc);
    int th = t.bottom;
    BOOL full = (item_state(lv, i) & LVIS_FOCUSED) && lv->has_focus;
    if (!full && th > 2 * lv->font_h)
        th = 2 * lv->font_h;
    if (style(lv) & LVS_NOLABELWRAP)
        th = lv->font_h;
    int tw = CC_MIN(t.right + 4, cw);
    int lx = x + (cw - tw) / 2;
    SetRect(&r->label, lx, r->icon.bottom + 2, lx + tw, r->icon.bottom + 2 + th + 1);
    UnionRect(&r->bounds, &r->icon, &r->label);
}

static void view_rect(LV *lv, RECT *vr)
{
    SetRectEmpty(vr);
    DWORD v = view(lv);
    if (v == LVS_ICON || v == LVS_SMALLICON) {
        for (int i = 0; i < lv->n; i++) {
            IRECTS r;
            item_rects(lv, i, &r);
            OffsetRect(&r.bounds, lv->origin.x, lv->origin.y);
            UnionRect(vr, vr, &r.bounds);
        }
    }
}

/* ------------------------------------------------------------------ scrolling */
static void set_bar(HWND h, int bar, int max, int page, int pos)
{
    SCROLLINFO si;
    si.cbSize = sizeof si;
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL * 0;
    si.nMin = 0;
    si.nMax = max;
    si.nPage = page;
    si.nPos = pos;
    SetScrollInfo(h, bar, &si, TRUE);
}

static void layout_header(LV *lv)
{
    if (!lv->header)
        return;
    BOOL show = view(lv) == LVS_REPORT && !(style(lv) & LVS_NOCOLUMNHEADER);
    if (!show) {
        ShowWindow(lv->header, SW_HIDE);
        return;
    }
    RECT rc;
    GetClientRect(lv->self, &rc);
    rc.left -= lv->scrollx;
    WINDOWPOS wp;
    HDLAYOUT hl = { &rc, &wp };
    SendMessageA(lv->header, HDM_LAYOUT, 0, (LPARAM)&hl);
    SetWindowPos(lv->header, wp.hwndInsertAfter, wp.x, wp.y, wp.cx, wp.cy, wp.flags | SWP_SHOWWINDOW);
}

static void update_scroll(LV *lv)
{
    if (lv->in_update)
        return;
    lv->in_update = TRUE;
    HWND h = lv->self;
    DWORD v = view(lv);
    BOOL noscroll = (style(lv) & LVS_NOSCROLL) != 0;
    for (int pass = 0; pass < 3; pass++) {
        layout_header(lv);
        RECT rc;
        client(lv, &rc);
        int w = rc.right - rc.left, ht = rc.bottom - rc.top;
        int n = count(lv);
        if (noscroll) {
            ShowScrollBar(h, SB_BOTH, FALSE);
            break;
        }
        if (v == LVS_REPORT) {
            int pp = per_page(lv);
            if (lv->top > n - pp)
                lv->top = CC_MAX(0, n - pp);
            set_bar(h, SB_VERT, n > pp ? n - 1 : 0, n > pp ? pp : 0, lv->top);
            int tw = total_col_width(lv);
            if (lv->scrollx > tw - w)
                lv->scrollx = CC_MAX(0, tw - w);
            set_bar(h, SB_HORZ, tw > w ? tw - 1 : 0, tw > w ? w : 0, lv->scrollx);
        } else if (v == LVS_LIST) {
            int pp = per_page(lv), cw = list_col_width(lv);
            int ncol = (n + pp - 1) / pp, vis = CC_MAX(1, w / cw);
            if (lv->scrollx > ncol - vis)
                lv->scrollx = CC_MAX(0, ncol - vis);
            set_bar(h, SB_HORZ, ncol > vis ? ncol - 1 : 0, ncol > vis ? vis : 0, lv->scrollx);
            set_bar(h, SB_VERT, 0, 0, 0);
        } else {
            arrange(lv);
            RECT vr;
            view_rect(lv, &vr);
            vr.right += 2;
            vr.bottom += 2;
            if (lv->origin.y > vr.bottom - ht)
                lv->origin.y = CC_MAX(0, vr.bottom - ht);
            if (lv->origin.x > vr.right - w)
                lv->origin.x = CC_MAX(0, vr.right - w);
            set_bar(h, SB_VERT, vr.bottom > ht ? vr.bottom - 1 : 0, vr.bottom > ht ? ht : 0, lv->origin.y);
            set_bar(h, SB_HORZ, vr.right > w ? vr.right - 1 : 0, vr.right > w ? w : 0, lv->origin.x);
        }
        RECT again;
        client(lv, &again);
        if (again.right == rc.right && again.bottom == rc.bottom)
            break;
    }
    lv->in_update = FALSE;
}

static void scroll_to(LV *lv, int bar, int pos)
{
    DWORD v = view(lv);
    if (v == LVS_REPORT) {
        if (bar == SB_VERT)
            lv->top = CC_MAX(0, pos);
        else
            lv->scrollx = CC_MAX(0, pos);
    } else if (v == LVS_LIST) {
        if (bar == SB_HORZ)
            lv->scrollx = CC_MAX(0, pos);
    } else {
        if (bar == SB_VERT)
            lv->origin.y = CC_MAX(0, pos);
        else
            lv->origin.x = CC_MAX(0, pos);
    }
    update_scroll(lv);
    InvalidateRect(lv->self, NULL, TRUE);
}

static void on_scroll(LV *lv, int bar, int code)
{
    SCROLLINFO si;
    si.cbSize = sizeof si;
    si.fMask = SIF_ALL;
    GetScrollInfo(lv->self, bar, &si);
    DWORD v = view(lv);
    int line = (v == LVS_REPORT && bar == SB_VERT) || (v == LVS_LIST && bar == SB_HORZ) ? 1 : (v == LVS_REPORT ? 16 : row_height(lv));
    int page = si.nPage > 0 ? (int)si.nPage : 1;
    int pos = si.nPos;
    switch (code) {
    case SB_LINEUP: pos -= line; break;
    case SB_LINEDOWN: pos += line; break;
    case SB_PAGEUP: pos -= page; break;
    case SB_PAGEDOWN: pos += page; break;
    case SB_THUMBTRACK:
    case SB_THUMBPOSITION: pos = si.nTrackPos; break;
    case SB_TOP: pos = si.nMin; break;
    case SB_BOTTOM: pos = si.nMax; break;
    default: return;
    }
    int maxpos = si.nMax - CC_MAX((int)si.nPage - 1, 0);
    if (pos > maxpos)
        pos = maxpos;
    if (pos < 0)
        pos = 0;
    if (pos != si.nPos)
        scroll_to(lv, bar, pos);
}

static BOOL ensure_visible(LV *lv, int i, BOOL partial)
{
    if (i < 0 || i >= count(lv))
        return FALSE;
    DWORD v = view(lv);
    RECT rc;
    client(lv, &rc);
    if (v == LVS_REPORT) {
        int pp = per_page(lv);
        if (i < lv->top)
            scroll_to(lv, SB_VERT, i);
        else if (i >= lv->top + pp)
            scroll_to(lv, SB_VERT, i - pp + 1);
        return TRUE;
    }
    if (v == LVS_LIST) {
        int pp = per_page(lv), cw = list_col_width(lv), col = i / pp;
        int vis = CC_MAX(1, (rc.right - rc.left) / cw);
        if (col < lv->scrollx)
            scroll_to(lv, SB_HORZ, col);
        else if (col >= lv->scrollx + vis)
            scroll_to(lv, SB_HORZ, col - vis + 1);
        return TRUE;
    }
    IRECTS r;
    item_rects(lv, i, &r);
    if (r.bounds.top < rc.top)
        scroll_to(lv, SB_VERT, lv->origin.y + r.bounds.top - rc.top);
    else if (r.bounds.bottom > rc.bottom && !(partial && r.bounds.top < rc.bottom))
        scroll_to(lv, SB_VERT, lv->origin.y + r.bounds.bottom - rc.bottom);
    item_rects(lv, i, &r);
    if (r.bounds.left < rc.left)
        scroll_to(lv, SB_HORZ, lv->origin.x + r.bounds.left - rc.left);
    else if (r.bounds.right > rc.right && !(partial && r.bounds.left < rc.right))
        scroll_to(lv, SB_HORZ, lv->origin.x + r.bounds.right - rc.right);
    return TRUE;
}

static void redraw_item(LV *lv, int i)
{
    if (i < 0 || i >= count(lv))
        return;
    IRECTS r;
    item_rects(lv, i, &r);
    RECT b = r.bounds;
    if (view(lv) == LVS_REPORT) {
        RECT rc;
        GetClientRect(lv->self, &rc);
        b.left = rc.left;
        b.right = rc.right;
    }
    InflateRect(&b, 1, 1);
    InvalidateRect(lv->self, &b, TRUE);
}

/* ------------------------------------------------------------------ state changes */
static BOOL set_state(LV *lv, int i, UINT st, UINT mask)
{
    if (i < 0 || i >= count(lv))
        return FALSE;
    UINT old = item_state(lv, i);
    UINT nw = (old & ~mask) | (st & mask);
    if (nw == old)
        return TRUE;
    POINT pt = { 0, 0 };
    if (!ownerdata(lv) && notify_lv(lv, LVN_ITEMCHANGING, i, 0, nw, old, LVIF_STATE, pt))
        return FALSE;
    if ((nw & LVIS_FOCUSED) && lv->focus != i) {
        int of = lv->focus;
        lv->focus = -1;
        if (of >= 0 && of < count(lv)) {
            redraw_item(lv, of);
            if (!ownerdata(lv))
                notify_lv(lv, LVN_ITEMCHANGED, of, 0, item_state(lv, of), item_state(lv, of) | LVIS_FOCUSED, LVIF_STATE, pt);
        }
        lv->focus = i;
    } else if (!(nw & LVIS_FOCUSED) && lv->focus == i)
        lv->focus = -1;
    if (ownerdata(lv)) {
        if (lv->odstate)
            lv->odstate[i] = (BYTE)(nw & (LVIS_SELECTED | LVIS_CUT | LVIS_DROPHILITED));
    } else
        lv->items[i]->state = nw & ~LVIS_FOCUSED;
    redraw_item(lv, i);
    notify_lv(lv, LVN_ITEMCHANGED, i, 0, nw, old, LVIF_STATE, pt);
    if ((nw ^ old) & LVIS_SELECTED && view(lv) == LVS_ICON)
        InvalidateRect(lv->self, NULL, TRUE);
    return TRUE;
}

static void select_only(LV *lv, int keep)
{
    int n = count(lv);
    for (int i = 0; i < n; i++)
        if (i != keep && (item_state(lv, i) & LVIS_SELECTED))
            set_state(lv, i, 0, LVIS_SELECTED);
}

static void select_range(LV *lv, int a, int b)
{
    int lo = CC_MIN(a, b), hi = CC_MAX(a, b), n = count(lv);
    for (int i = 0; i < n; i++) {
        BOOL in = i >= lo && i <= hi;
        if (in != ((item_state(lv, i) & LVIS_SELECTED) != 0))
            set_state(lv, i, in ? LVIS_SELECTED : 0, LVIS_SELECTED);
    }
}

static int selected_count(LV *lv)
{
    int k = 0, n = count(lv);
    for (int i = 0; i < n; i++)
        if (item_state(lv, i) & LVIS_SELECTED)
            k++;
    return k;
}

/* ------------------------------------------------------------------ items */
static void free_item(LVI *it)
{
    if (!it)
        return;
    if (!CC_ISCALLBACK(it->text))
        CC_FREE(it->text);
    for (int s = 0; s < it->nsub; s++)
        if (!CC_ISCALLBACK(it->sub[s].text))
            CC_FREE(it->sub[s].text);
    CC_FREE(it->sub);
    CC_FREE(it);
}

static BOOL ensure_sub(LVI *it, int sub)
{
    if (sub < it->nsub)
        return TRUE;
    LVSUB *n = CC_REALLOC(it->sub, (sub + 1) * sizeof(LVSUB));
    if (!n)
        return FALSE;
    for (int s = it->nsub; s <= sub; s++) {
        n[s].text = NULL;
        n[s].image = -1;
    }
    it->sub = n;
    it->nsub = sub + 1;
    return TRUE;
}

static void set_text_field(char **dst, const char *src, BOOL wide)
{
    if (wide)
        cc_setstr_w(dst, (const WCHAR *)src);
    else
        cc_setstr(dst, src);
}

static BOOL set_item(LV *lv, const LVITEMA *li, BOOL wide)
{
    if (!li)
        return FALSE;
    int i = li->iItem, sub = li->iSubItem;
    if (i < 0 || i >= count(lv))
        return FALSE;
    if (ownerdata(lv)) {
        if (li->mask & LVIF_STATE)
            set_state(lv, i, li->state, li->stateMask);
        return TRUE;
    }
    LVI *it = lv->items[i];
    if (sub > 0) {
        if (!ensure_sub(it, sub))
            return FALSE;
        if (li->mask & LVIF_TEXT)
            set_text_field(&it->sub[sub].text, li->pszText, wide);
        if (li->mask & LVIF_IMAGE)
            it->sub[sub].image = li->iImage;
        redraw_item(lv, i);
        return TRUE;
    }
    UINT changed = li->mask & (LVIF_TEXT | LVIF_IMAGE | LVIF_PARAM | LVIF_INDENT);
    if (changed) {
        POINT pt = { 0, 0 };
        if (notify_lv(lv, LVN_ITEMCHANGING, i, 0, 0, 0, changed, pt))
            return FALSE;
        if (li->mask & LVIF_TEXT)
            set_text_field(&it->text, li->pszText, wide);
        if (li->mask & LVIF_IMAGE)
            it->image = li->iImage;
        if (li->mask & LVIF_PARAM)
            it->lparam = li->lParam;
        if (li->mask & LVIF_INDENT)
            it->indent = li->iIndent;
        notify_lv(lv, LVN_ITEMCHANGED, i, 0, 0, 0, changed, pt);
    }
    if (li->mask & LVIF_STATE)
        set_state(lv, i, li->state, li->stateMask);
    redraw_item(lv, i);
    if (changed && (view(lv) == LVS_LIST || view(lv) == LVS_SMALLICON))
        update_scroll(lv);
    return TRUE;
}

static BOOL get_item(LV *lv, LVITEMA *li, BOOL wide)
{
    if (!li)
        return FALSE;
    int i = li->iItem, sub = li->iSubItem;
    if (i < 0 || i >= count(lv))
        return FALSE;
    LVI *it = ownerdata(lv) ? NULL : lv->items[i];
    if (sub > 0 && it && !(li->mask & (LVIF_TEXT | LVIF_IMAGE)))
        ;
    if (li->mask & LVIF_TEXT) {
        const char *stored = it ? (sub == 0 ? it->text : (sub < it->nsub ? it->sub[sub].text : NULL)) : CC_CALLBACK;
        if (CC_ISCALLBACK(stored) && (li->mask & LVIF_NORECOMPUTE))
            li->pszText = wide ? (LPSTR)LPSTR_TEXTCALLBACKW : LPSTR_TEXTCALLBACKA;
        else if (li->pszText && li->cchTextMax > 0) {
            char buf[1024];
            item_text(lv, i, sub, buf, sizeof buf);
            if (wide)
                cc_a2w(buf, (WCHAR *)li->pszText, li->cchTextMax);
            else
                lstrcpynA(li->pszText, buf, li->cchTextMax);
        }
    }
    if (li->mask & LVIF_IMAGE)
        li->iImage = item_image(lv, i, sub);
    if (sub == 0 || (li->mask & (LVIF_PARAM | LVIF_STATE | LVIF_INDENT))) {
        if (li->mask & LVIF_PARAM)
            li->lParam = it ? it->lparam : 0;
        if (li->mask & LVIF_STATE)
            li->state = item_state(lv, i) & li->stateMask;
        if (li->mask & LVIF_INDENT)
            li->iIndent = item_indent(lv, i);
    }
    return TRUE;
}

static int compare_text(const char *a, const char *b) { return lstrcmpiA(a ? a : "", b ? b : ""); }

static int insert_item(LV *lv, const LVITEMA *li, BOOL wide)
{
    if (!li || ownerdata(lv) || li->iSubItem != 0)
        return -1;
    LVI *it = CC_ALLOC(sizeof *it);
    if (!it)
        return -1;
    it->image = (li->mask & LVIF_IMAGE) ? li->iImage : 0;
    if (li->mask & LVIF_TEXT)
        set_text_field(&it->text, li->pszText, wide);
    if (li->mask & LVIF_PARAM)
        it->lparam = li->lParam;
    if (li->mask & LVIF_INDENT)
        it->indent = li->iIndent;
    if (li->mask & LVIF_STATE)
        it->state = li->state & li->stateMask & ~LVIS_FOCUSED;
    int at = li->iItem;
    if (at < 0 || at > lv->n)
        at = lv->n;
    DWORD s = style(lv);
    if ((s & (LVS_SORTASCENDING | LVS_SORTDESCENDING)) && !CC_ISCALLBACK(it->text)) {
        at = 0;
        while (at < lv->n) {
            int c = compare_text(it->text, CC_ISCALLBACK(lv->items[at]->text) ? "" : lv->items[at]->text);
            if ((s & LVS_SORTASCENDING) ? c < 0 : c > 0)
                break;
            at++;
        }
    }
    if (lv->n == lv->alloc) {
        int na = lv->alloc ? lv->alloc * 2 : 64;
        LVI **ni = CC_REALLOC(lv->items, na * sizeof(LVI *));
        if (!ni) {
            free_item(it);
            return -1;
        }
        lv->items = ni;
        lv->alloc = na;
    }
    memmove(&lv->items[at + 1], &lv->items[at], (lv->n - at) * sizeof(LVI *));
    lv->items[at] = it;
    lv->n++;
    if (lv->focus >= at)
        lv->focus++;
    if (lv->mark >= at)
        lv->mark++;
    if ((li->mask & LVIF_STATE) && (li->stateMask & li->state & LVIS_FOCUSED))
        lv->focus = at;
    POINT pt = { 0, 0 };
    notify_lv(lv, LVN_INSERTITEM, at, 0, 0, 0, 0, pt);
    update_scroll(lv);
    InvalidateRect(lv->self, NULL, TRUE);
    return at;
}

static BOOL delete_item(LV *lv, int i)
{
    if (i < 0 || i >= count(lv))
        return FALSE;
    POINT pt = { 0, 0 };
    if (ownerdata(lv)) {
        notify_lv(lv, LVN_DELETEITEM, i, 0, 0, 0, 0, pt);
        if (lv->odstate)
            memmove(&lv->odstate[i], &lv->odstate[i + 1], lv->odcount - i - 1);
        lv->odcount--;
    } else {
        notify_lv(lv, LVN_DELETEITEM, i, 0, 0, 0, 0, pt);
        if (i >= lv->n)
            return FALSE;
        free_item(lv->items[i]);
        memmove(&lv->items[i], &lv->items[i + 1], (lv->n - i - 1) * sizeof(LVI *));
        lv->n--;
    }
    if (lv->focus == i)
        lv->focus = -1;
    else if (lv->focus > i)
        lv->focus--;
    if (lv->mark == i)
        lv->mark = -1;
    else if (lv->mark > i)
        lv->mark--;
    update_scroll(lv);
    InvalidateRect(lv->self, NULL, TRUE);
    return TRUE;
}

static BOOL delete_all(LV *lv)
{
    POINT pt = { 0, 0 };
    BOOL suppress = notify_lv(lv, LVN_DELETEALLITEMS, -1, 0, 0, 0, 0, pt) != 0;
    int n = count(lv);
    for (int i = n - 1; i >= 0; i--) {
        if (!suppress)
            notify_lv(lv, LVN_DELETEITEM, i, 0, 0, 0, 0, pt);
        if (!ownerdata(lv) && i < lv->n)
            free_item(lv->items[i]);
    }
    lv->n = 0;
    lv->odcount = 0;
    lv->focus = lv->mark = -1;
    lv->top = lv->scrollx = 0;
    lv->origin.x = lv->origin.y = 0;
    if (!lv->destroying) {
        update_scroll(lv);
        InvalidateRect(lv->self, NULL, TRUE);
    }
    return TRUE;
}

/* ------------------------------------------------------------------ columns */
static void sync_header_item(LV *lv, int c, BOOL insert)
{
    if (!lv->header)
        return;
    HDITEMA hi;
    memset(&hi, 0, sizeof hi);
    hi.mask = HDI_WIDTH | HDI_TEXT | HDI_FORMAT | HDI_LPARAM;
    hi.cxy = lv->cols[c].cx;
    hi.pszText = CC_ISCALLBACK(lv->cols[c].text) ? "" : (lv->cols[c].text ? lv->cols[c].text : "");
    int fmt = lv->cols[c].fmt & LVCFMT_JUSTIFYMASK;
    hi.fmt = HDF_STRING | (fmt == LVCFMT_RIGHT ? HDF_RIGHT : fmt == LVCFMT_CENTER ? HDF_CENTER : HDF_LEFT);
    if ((lv->cols[c].fmt & LVCFMT_IMAGE) && lv->cols[c].image >= 0) {
        hi.mask |= HDI_IMAGE;
        hi.fmt |= HDF_IMAGE;
        hi.iImage = lv->cols[c].image;
    }
    SendMessageA(lv->header, insert ? HDM_INSERTITEMA : HDM_SETITEMA, c, (LPARAM)&hi);
}

static int insert_column(LV *lv, int at, const LVCOLUMNA *lc, BOOL wide)
{
    if (!lc)
        return -1;
    if (at < 0)
        return -1;
    if (at > lv->ncols)
        at = lv->ncols;
    LVCOL *n = CC_REALLOC(lv->cols, (lv->ncols + 1) * sizeof(LVCOL));
    if (!n)
        return -1;
    lv->cols = n;
    memmove(&lv->cols[at + 1], &lv->cols[at], (lv->ncols - at) * sizeof(LVCOL));
    LVCOL *c = &lv->cols[at];
    memset(c, 0, sizeof *c);
    c->image = -1;
    c->fmt = (lc->mask & LVCF_FMT) ? lc->fmt : LVCFMT_LEFT;
    if (at == 0)
        c->fmt = (c->fmt & ~LVCFMT_JUSTIFYMASK) | LVCFMT_LEFT;    /* the first column is always left-aligned */
    c->cx = (lc->mask & LVCF_WIDTH) ? CC_MAX(0, lc->cx) : 50;
    if (lc->mask & LVCF_TEXT)
        set_text_field(&c->text, lc->pszText, wide);
    c->sub = (lc->mask & LVCF_SUBITEM) ? lc->iSubItem : at;
    if (lc->mask & LVCF_IMAGE)
        c->image = lc->iImage;
    lv->ncols++;
    sync_header_item(lv, at, TRUE);
    if ((lc->mask & LVCF_ORDER) && lv->header) {
        int *ord = CC_ALLOC(lv->ncols * sizeof(int));
        if (ord && SendMessageA(lv->header, HDM_GETORDERARRAY, lv->ncols, (LPARAM)ord)) {
            int from = -1;
            for (int k = 0; k < lv->ncols; k++)
                if (ord[k] == at)
                    from = k;
            int to = CC_MIN(CC_MAX(lc->iOrder, 0), lv->ncols - 1);
            if (from >= 0 && from != to) {
                memmove(&ord[from], &ord[from + 1], (lv->ncols - from - 1) * sizeof(int));
                memmove(&ord[to + 1], &ord[to], (lv->ncols - 1 - to) * sizeof(int));
                ord[to] = at;
                SendMessageA(lv->header, HDM_SETORDERARRAY, lv->ncols, (LPARAM)ord);
            }
        }
        CC_FREE(ord);
    }
    update_scroll(lv);
    InvalidateRect(lv->self, NULL, TRUE);
    return at;
}

static BOOL get_column(LV *lv, int c, LVCOLUMNA *lc, BOOL wide)
{
    if (!lc || c < 0 || c >= lv->ncols)
        return FALSE;
    LVCOL *col = &lv->cols[c];
    if (lc->mask & LVCF_FMT)
        lc->fmt = col->fmt;
    if (lc->mask & LVCF_WIDTH)
        lc->cx = col->cx;
    if (lc->mask & LVCF_SUBITEM)
        lc->iSubItem = col->sub;
    if (lc->mask & LVCF_IMAGE)
        lc->iImage = col->image;
    if ((lc->mask & LVCF_ORDER) && lv->header) {
        int *ord = CC_ALLOC(lv->ncols * sizeof(int));
        lc->iOrder = c;
        if (ord && SendMessageA(lv->header, HDM_GETORDERARRAY, lv->ncols, (LPARAM)ord))
            for (int k = 0; k < lv->ncols; k++)
                if (ord[k] == c)
                    lc->iOrder = k;
        CC_FREE(ord);
    }
    if ((lc->mask & LVCF_TEXT) && lc->pszText && lc->cchTextMax > 0) {
        const char *s = CC_ISCALLBACK(col->text) || !col->text ? "" : col->text;
        if (wide)
            cc_a2w(s, (WCHAR *)lc->pszText, lc->cchTextMax);
        else
            lstrcpynA(lc->pszText, s, lc->cchTextMax);
    }
    return TRUE;
}

static BOOL set_column(LV *lv, int c, const LVCOLUMNA *lc, BOOL wide)
{
    if (!lc || c < 0 || c >= lv->ncols)
        return FALSE;
    LVCOL *col = &lv->cols[c];
    if (lc->mask & LVCF_FMT)
        col->fmt = c == 0 ? (lc->fmt & ~LVCFMT_JUSTIFYMASK) : lc->fmt;
    if (lc->mask & LVCF_WIDTH)
        col->cx = CC_MAX(0, lc->cx);
    if (lc->mask & LVCF_SUBITEM)
        col->sub = lc->iSubItem;
    if (lc->mask & LVCF_IMAGE)
        col->image = lc->iImage;
    if (lc->mask & LVCF_TEXT)
        set_text_field(&col->text, lc->pszText, wide);
    sync_header_item(lv, c, FALSE);
    update_scroll(lv);
    InvalidateRect(lv->self, NULL, TRUE);
    return TRUE;
}

static BOOL delete_column(LV *lv, int c)
{
    if (c < 0 || c >= lv->ncols)
        return FALSE;
    if (!CC_ISCALLBACK(lv->cols[c].text))
        CC_FREE(lv->cols[c].text);
    memmove(&lv->cols[c], &lv->cols[c + 1], (lv->ncols - c - 1) * sizeof(LVCOL));
    lv->ncols--;
    if (lv->header)
        SendMessageA(lv->header, HDM_DELETEITEM, c, 0);
    update_scroll(lv);
    InvalidateRect(lv->self, NULL, TRUE);
    return TRUE;
}

static int column_sub(LV *lv, int c) { return c == 0 ? 0 : lv->cols[c].sub; }

static BOOL set_column_width(LV *lv, int c, int cx)
{
    if (view(lv) == LVS_LIST) {
        if (c != 0)
            return FALSE;
        lv->list_colw = cx > 0 ? cx : 0;
        update_scroll(lv);
        InvalidateRect(lv->self, NULL, TRUE);
        return TRUE;
    }
    if (c < 0 || c >= lv->ncols)
        return FALSE;
    if (cx == LVSCW_AUTOSIZE || cx == LVSCW_AUTOSIZE_USEHEADER) {
        int w = 0, sub = column_sub(lv, c);
        char buf[260];
        int n = CC_MIN(count(lv), 1000);
        for (int i = 0; i < n; i++)
            w = CC_MAX(w, text_width(lv, item_text(lv, i, sub, buf, sizeof buf)));
        w += 12;
        if (c == 0)
            w += small_cx(lv) + state_cx(lv);
        if (cx == LVSCW_AUTOSIZE_USEHEADER) {
            w = CC_MAX(w, text_width(lv, lv->cols[c].text && !CC_ISCALLBACK(lv->cols[c].text) ? lv->cols[c].text : "") + 12);
            if (c == lv->ncols - 1) {
                /* the last column fills the remaining width */
                RECT rc;
                GetClientRect(lv->self, &rc);
                int others = total_col_width(lv) - lv->cols[c].cx;
                w = CC_MAX(w, rc.right - others);
            }
        }
        cx = w;
    }
    lv->cols[c].cx = CC_MAX(0, cx);
    sync_header_item(lv, c, FALSE);
    update_scroll(lv);
    InvalidateRect(lv->self, NULL, TRUE);
    return TRUE;
}

/* ------------------------------------------------------------------ hit testing */
static int hittest(LV *lv, POINT pt, UINT *flags, int *psub)
{
    RECT rc;
    client(lv, &rc);
    *flags = 0;
    if (psub)
        *psub = 0;
    if (pt.y < rc.top)
        *flags |= LVHT_ABOVE;
    if (pt.y >= rc.bottom)
        *flags |= LVHT_BELOW;
    if (pt.x < rc.left)
        *flags |= LVHT_TOLEFT;
    if (pt.x >= rc.right)
        *flags |= LVHT_TORIGHT;
    if (*flags)
        return -1;
    DWORD v = view(lv);
    int n = count(lv), first = 0, last = n - 1;
    if (v == LVS_REPORT) {
        int rh = row_height(lv);
        int i = lv->top + (pt.y - rc.top) / rh;
        if (i >= n) {
            *flags = LVHT_NOWHERE;
            return -1;
        }
        first = last = i;
    } else if (v == LVS_LIST) {
        int pp = per_page(lv), cw = list_col_width(lv);
        int i = (pt.x / cw + lv->scrollx) * pp + pt.y / row_height(lv);
        if (i >= n || pt.y / row_height(lv) >= pp) {
            *flags = LVHT_NOWHERE;
            return -1;
        }
        first = last = i;
    }
    for (int i = last; i >= first && i >= 0; i--) {
        IRECTS r;
        item_rects(lv, i, &r);
        if (lv->il_state && PtInRect(&r.state, pt) && (item_state(lv, i) & LVIS_STATEIMAGEMASK)) {
            *flags = LVHT_ONITEMSTATEICON;
            return i;
        }
        if (PtInRect(&r.icon, pt)) {
            *flags = LVHT_ONITEMICON;
            return i;
        }
        if (PtInRect(&r.label, pt)) {
            *flags = LVHT_ONITEMLABEL;
            return i;
        }
        if (v == LVS_REPORT && PtInRect(&r.bounds, pt)) {
            int col = 0;
            for (int c = 0; c < lv->ncols; c++) {
                RECT cr;
                column_rect(lv, c, &cr);
                if (pt.x >= cr.left && pt.x < cr.right)
                    col = c;
            }
            if (psub)
                *psub = col;
            /* outside the label only a full-row list or a sub-item hit test counts it */
            if ((lv->exstyle & LVS_EX_FULLROWSELECT) || psub) {
                *flags = LVHT_ONITEMLABEL;
                return i;
            }
        }
    }
    *flags = LVHT_NOWHERE;
    return -1;
}

/* ------------------------------------------------------------------ painting */
static void draw_label_text(HDC dc, const char *s, RECT *r, UINT fmt)
{
    RECT t = *r;
    InflateRect(&t, -2, 0);
    DrawTextA(dc, s, -1, &t, fmt);
}

static void paint_item(LV *lv, HDC dc, int i, const RECT *clip)
{
    IRECTS r;
    item_rects(lv, i, &r);
    RECT x;
    RECT full = r.bounds;
    if (view(lv) == LVS_REPORT) {
        RECT rc;
        GetClientRect(lv->self, &rc);
        full.right = CC_MAX(full.right, rc.right);
    }
    if (clip && !IntersectRect(&x, clip, &full))
        return;
    UINT st = item_state(lv, i);
    DWORD s = style(lv);
    DWORD v = view(lv);
    BOOL sel = (st & LVIS_SELECTED) && (lv->has_focus || (s & LVS_SHOWSELALWAYS));
    BOOL sel_active = sel && lv->has_focus;
    COLORREF bk = lv->bk == CLR_NONE ? GetSysColor(COLOR_WINDOW) : lv->bk;
    COLORREF tbk = lv->textbk == CLR_DEFAULT ? bk : lv->textbk;
    COLORREF tc = lv->text;
    /* custom draw per item */
    NMLVCUSTOMDRAW cd;
    memset(&cd, 0, sizeof cd);
    cd.nmcd.dwDrawStage = CDDS_ITEMPREPAINT;
    cd.nmcd.hdc = dc;
    cd.nmcd.rc = r.bounds;
    cd.nmcd.dwItemSpec = i;
    cd.nmcd.uItemState = (sel ? CDIS_SELECTED : 0) | ((st & LVIS_FOCUSED) && lv->has_focus ? CDIS_FOCUS : 0);
    cd.nmcd.lItemlParam = item_param(lv, i);
    cd.clrText = tc;
    cd.clrTextBk = tbk;
    LRESULT cdr = notify_hdr(lv, NM_CUSTOMDRAW, &cd.nmcd.hdr);
    if (cdr & CDRF_SKIPDEFAULT)
        return;
    if (cdr & CDRF_NEWFONT)
        ;
    tc = cd.clrText;
    tbk = cd.clrTextBk;
    if ((s & LVS_OWNERDRAWFIXED) && v == LVS_REPORT) {
        DRAWITEMSTRUCT di;
        memset(&di, 0, sizeof di);
        di.CtlType = ODT_LISTVIEW;
        di.CtlID = GetWindowLongA(lv->self, GWL_ID);
        di.itemID = i;
        di.itemAction = ODA_DRAWENTIRE;
        di.itemState = (sel ? ODS_SELECTED : 0) | ((st & LVIS_FOCUSED) && lv->has_focus ? ODS_FOCUS : 0);
        di.hwndItem = lv->self;
        di.hDC = dc;
        di.rcItem = r.bounds;
        di.itemData = item_param(lv, i);
        SendMessageA(lv->notify, WM_DRAWITEM, di.CtlID, (LPARAM)&di);
        return;
    }
    char buf[1024];
    /* state image */
    int sti = (st & LVIS_STATEIMAGEMASK) >> 12;
    if (lv->il_state && sti > 0)
    {
        int cx, cy;
        ImageList_GetIconSize(lv->il_state, &cx, &cy);
        ImageList_Draw(lv->il_state, sti - 1, dc, r.state.left, r.state.top + (r.state.bottom - r.state.top - cy) / 2,
                       ILD_TRANSPARENT);
    }
    /* icon */
    HIMAGELIST il = v == LVS_ICON ? lv->il_normal : lv->il_small;
    int img = item_image(lv, i, 0);
    if (il && img >= 0) {
        int cx, cy;
        ImageList_GetIconSize(il, &cx, &cy);
        UINT f = ILD_TRANSPARENT | (st & LVIS_OVERLAYMASK);
        if (sel_active || (sel && v != LVS_REPORT && (s & LVS_SHOWSELALWAYS) && 0))
            f |= ILD_SELECTED;
        if (st & LVIS_CUT)
            f |= ILD_BLEND25;
        int iy = r.icon.top + (r.icon.bottom - r.icon.top - cy) / 2;
        if (v == LVS_ICON)
            iy = r.icon.top;
        ImageList_Draw(il, img, dc, r.icon.left, iy, f);
    }
    /* label */
    item_text(lv, i, 0, buf, sizeof buf);
    RECT lab = r.label;
    BOOL fullrow = v == LVS_REPORT && (lv->exstyle & LVS_EX_FULLROWSELECT);
    if (fullrow)
        lab.right = r.bounds.right;
    if (sel) {
        cc_fill(dc, &lab, sel_active ? GetSysColor(COLOR_HIGHLIGHT) : GetSysColor(COLOR_3DFACE));
        SetTextColor(dc, sel_active ? GetSysColor(COLOR_HIGHLIGHTTEXT) : GetSysColor(COLOR_BTNTEXT));
    } else {
        if (tbk != bk && tbk != CLR_NONE)
            cc_fill(dc, &r.label, tbk);
        SetTextColor(dc, st & LVIS_DROPHILITED ? GetSysColor(COLOR_HIGHLIGHT) : tc);
    }
    if (st & LVIS_DROPHILITED && !sel) {
        cc_fill(dc, &lab, GetSysColor(COLOR_HIGHLIGHT));
        SetTextColor(dc, GetSysColor(COLOR_HIGHLIGHTTEXT));
    }
    SetBkMode(dc, TRANSPARENT);
    if (v == LVS_ICON) {
        UINT fmt = DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL;
        if (s & LVS_NOLABELWRAP)
            fmt = DT_CENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS;
        RECT t = lab;
        InflateRect(&t, -2, 0);
        t.top += 1;
        HRGN save = CreateRectRgn(0, 0, 0, 0);
        int had = GetClipRgn(dc, save);
        IntersectClipRect(dc, lab.left, lab.top, lab.right, lab.bottom);
        DrawTextA(dc, buf, -1, &t, fmt);
        SelectClipRgn(dc, had > 0 ? save : NULL);
        DeleteObject(save);
    } else if (v == LVS_REPORT) {
        UINT fmt = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | DT_LEFT;
        RECT t = r.label;
        if (!fullrow) {
            RECT c0;
            column_rect(lv, 0, &c0);
            t.right = CC_MIN(t.right, c0.right);
        } else {
            RECT c0;
            column_rect(lv, 0, &c0);
            t.right = c0.right;
        }
        draw_label_text(dc, buf, &t, fmt);
    } else
        draw_label_text(dc, buf, &lab, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | DT_LEFT);
    /* sub-items */
    if (v == LVS_REPORT) {
        for (int c = 1; c < lv->ncols; c++) {
            RECT cr;
            column_rect(lv, c, &cr);
            cr.top = r.bounds.top;
            cr.bottom = r.bounds.bottom;
            if (cr.right <= cr.left)
                continue;
            if (clip && !IntersectRect(&x, clip, &cr))
                continue;
            int sub = column_sub(lv, c);
            item_text(lv, i, sub, buf, sizeof buf);
            RECT t = cr;
            t.left += 4;
            t.right -= 4;
            if ((lv->exstyle & LVS_EX_SUBITEMIMAGES) && lv->il_small) {
                int si = item_image(lv, i, sub);
                if (si >= 0) {
                    int cx, cy;
                    ImageList_GetIconSize(lv->il_small, &cx, &cy);
                    ImageList_Draw(lv->il_small, si, dc, t.left, t.top + (t.bottom - t.top - cy) / 2, ILD_TRANSPARENT);
                    t.left += cx + 2;
                }
            }
            if (!(sel && fullrow))
                SetTextColor(dc, tc);
            int fmtc = lv->cols[c].fmt & LVCFMT_JUSTIFYMASK;
            UINT fmt = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS |
                       (fmtc == LVCFMT_RIGHT ? DT_RIGHT : fmtc == LVCFMT_CENTER ? DT_CENTER : DT_LEFT);
            DrawTextA(dc, buf, -1, &t, fmt);
        }
    }
    /* focus */
    if ((st & LVIS_FOCUSED) && lv->has_focus) {
        SetTextColor(dc, RGB(0, 0, 0));
        SetBkColor(dc, RGB(255, 255, 255));
        DrawFocusRect(dc, &lab);
    }
    if (cdr & CDRF_NOTIFYPOSTPAINT) {
        cd.nmcd.dwDrawStage = CDDS_ITEMPOSTPAINT;
        notify_hdr(lv, NM_CUSTOMDRAW, &cd.nmcd.hdr);
    }
}

static void lv_paint(LV *lv, HDC dc, const RECT *clip)
{
    RECT rc;
    GetClientRect(lv->self, &rc);
    COLORREF bk = lv->bk == CLR_NONE ? GetSysColor(COLOR_WINDOW) : lv->bk;
    NMLVCUSTOMDRAW cd;
    memset(&cd, 0, sizeof cd);
    cd.nmcd.dwDrawStage = CDDS_PREPAINT;
    cd.nmcd.hdc = dc;
    cd.nmcd.rc = rc;
    LRESULT cdr = notify_hdr(lv, NM_CUSTOMDRAW, &cd.nmcd.hdr);
    if (cdr & CDRF_SKIPDEFAULT)
        return;
    if (lv->bk != CLR_NONE)
        cc_fill(dc, clip ? clip : &rc, bk);
    HGDIOBJ of = SelectObject(dc, lv->font ? lv->font : cc_gui_font());
    int n = count(lv);
    DWORD v = view(lv);
    int first = 0, last = n - 1;
    if (v == LVS_REPORT) {
        first = lv->top;
        last = CC_MIN(n - 1, lv->top + per_page(lv));
    } else if (v == LVS_LIST) {
        int pp = per_page(lv), cw = list_col_width(lv);
        first = lv->scrollx * pp;
        last = CC_MIN(n - 1, first + ((rc.right / cw) + 1) * pp);
    }
    for (int i = first; i <= last; i++)
        if (!(v == LVS_ICON && lv->focus == i))
            paint_item(lv, dc, i, clip);
    /* the focused large icon is drawn last: its label may overlap others */
    if (v == LVS_ICON && lv->focus >= 0 && lv->focus < n)
        paint_item(lv, dc, lv->focus, clip);
    if (v == LVS_REPORT && (lv->exstyle & LVS_EX_GRIDLINES)) {
        HPEN p = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_3DFACE));
        HGDIOBJ op = SelectObject(dc, p);
        int rh = row_height(lv), y = header_height(lv) + rh - 1;
        int right = total_col_width(lv) - lv->scrollx;
        for (; y < rc.bottom; y += rh) {
            MoveToEx(dc, 0, y, NULL);
            LineTo(dc, right, y);
        }
        for (int c = 0; c < lv->ncols; c++) {
            RECT cr;
            column_rect(lv, c, &cr);
            MoveToEx(dc, cr.right - 1, header_height(lv), NULL);
            LineTo(dc, cr.right - 1, rc.bottom);
        }
        SelectObject(dc, op);
        DeleteObject(p);
    }
    SelectObject(dc, of);
    if (cdr & CDRF_NOTIFYPOSTPAINT) {
        cd.nmcd.dwDrawStage = CDDS_POSTPAINT;
        notify_hdr(lv, NM_CUSTOMDRAW, &cd.nmcd.hdr);
    }
}

/* ------------------------------------------------------------------ label editing */
static void end_edit(LV *lv, BOOL cancel);

static LRESULT CALLBACK edit_subclass(HWND e, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND owner = GetParent(e);
    LV *lv = owner ? lv_of(owner) : NULL;
    WNDPROC orig = lv ? lv->edit_orig : NULL;
    if (!lv || !orig)
        return DefWindowProcA(e, msg, wp, lp);
    switch (msg) {
    case WM_GETDLGCODE:
        return DLGC_WANTALLKEYS | CallWindowProcA(orig, e, msg, wp, lp);
    case WM_KEYDOWN:
        if (wp == VK_RETURN) {
            end_edit(lv, FALSE);
            return 0;
        }
        if (wp == VK_ESCAPE) {
            end_edit(lv, TRUE);
            return 0;
        }
        break;
    case WM_CHAR:
        if (wp == '\r' || wp == 27)
            return 0;
        break;
    case WM_KILLFOCUS:
        CallWindowProcA(orig, e, msg, wp, lp);
        if (lv->edit == e)
            end_edit(lv, FALSE);
        return 0;
    }
    return CallWindowProcA(orig, e, msg, wp, lp);
}

static HWND edit_label(LV *lv, int i)
{
    if (lv->edit)
        end_edit(lv, FALSE);
    if (i < 0 || i >= count(lv))
        return NULL;
    ensure_visible(lv, i, FALSE);
    char buf[1024];
    item_text(lv, i, 0, buf, sizeof buf);
    /* LVN_BEGINLABELEDIT: nonzero cancels */
    LRESULT r;
    if (lv->unicode_parent) {
        NMLVDISPINFOW di;
        memset(&di, 0, sizeof di);
        WCHAR w[260];
        cc_a2w(buf, w, 260);
        di.item.mask = LVIF_TEXT | LVIF_PARAM | LVIF_STATE;
        di.item.iItem = i;
        di.item.pszText = w;
        di.item.lParam = item_param(lv, i);
        di.item.state = item_state(lv, i);
        r = notify_hdr(lv, LVN_BEGINLABELEDITW, &di.hdr);
    } else {
        NMLVDISPINFOA di;
        memset(&di, 0, sizeof di);
        di.item.mask = LVIF_TEXT | LVIF_PARAM | LVIF_STATE;
        di.item.iItem = i;
        di.item.pszText = buf;
        di.item.lParam = item_param(lv, i);
        di.item.state = item_state(lv, i);
        r = notify_hdr(lv, LVN_BEGINLABELEDITA, &di.hdr);
    }
    if (r)
        return NULL;
    IRECTS ir;
    item_rects(lv, i, &ir);
    RECT er = ir.label;
    DWORD es = WS_CHILD | WS_BORDER | ES_AUTOHSCROLL;
    if (view(lv) == LVS_ICON) {
        es = WS_CHILD | WS_BORDER | ES_MULTILINE | ES_CENTER | ES_AUTOVSCROLL;
        er.bottom = CC_MAX(er.bottom, er.top + 2 * lv->font_h + 4);
    } else {
        RECT rc;
        GetClientRect(lv->self, &rc);
        er.right = CC_MIN(CC_MAX(er.right + 40, er.left + 80), rc.right);
        er.top -= 1;
        er.bottom += 1;
    }
    lv->edit_item = i;
    lv->edit_cancel = FALSE;
    lv->edit = CreateWindowExA(0, "Edit", buf, es, er.left, er.top, er.right - er.left, er.bottom - er.top, lv->self,
                               (HMENU)1, (HINSTANCE)GetWindowLongA(lv->self, GWL_HINSTANCE), NULL);
    if (!lv->edit)
        return NULL;
    SendMessageA(lv->edit, WM_SETFONT, (WPARAM)(lv->font ? lv->font : cc_gui_font()), 0);
    lv->edit_orig = (WNDPROC)SetWindowLongA(lv->edit, GWL_WNDPROC, (LONG)edit_subclass);
    SendMessageA(lv->edit, EM_SETSEL, 0, -1);
    ShowWindow(lv->edit, SW_SHOW);
    SetFocus(lv->edit);
    return lv->edit;
}

static void end_edit(LV *lv, BOOL cancel)
{
    HWND e = lv->edit;
    if (!e)
        return;
    lv->edit = NULL;
    int i = lv->edit_item;
    char buf[1024];
    buf[0] = 0;
    GetWindowTextA(e, buf, sizeof buf);
    LRESULT r;
    if (lv->unicode_parent) {
        NMLVDISPINFOW di;
        WCHAR w[1024];
        memset(&di, 0, sizeof di);
        cc_a2w(buf, w, 1024);
        di.item.mask = LVIF_TEXT | LVIF_PARAM;
        di.item.iItem = i;
        di.item.pszText = cancel ? NULL : w;
        di.item.cchTextMax = 1024;
        di.item.lParam = item_param(lv, i);
        r = notify_hdr(lv, LVN_ENDLABELEDITW, &di.hdr);
    } else {
        NMLVDISPINFOA di;
        memset(&di, 0, sizeof di);
        di.item.mask = LVIF_TEXT | LVIF_PARAM;
        di.item.iItem = i;
        di.item.pszText = cancel ? NULL : buf;
        di.item.cchTextMax = sizeof buf;
        di.item.lParam = item_param(lv, i);
        r = notify_hdr(lv, LVN_ENDLABELEDITA, &di.hdr);
    }
    if (!cancel && r && !ownerdata(lv) && i >= 0 && i < lv->n && !CC_ISCALLBACK(lv->items[i]->text)) {
        cc_setstr(&lv->items[i]->text, buf);
        update_scroll(lv);
    }
    SetWindowLongA(e, GWL_WNDPROC, (LONG)lv->edit_orig);
    DestroyWindow(e);
    InvalidateRect(lv->self, NULL, TRUE);
    if (GetFocus() == NULL || GetFocus() == e)
        SetFocus(lv->self);
}

/* ------------------------------------------------------------------ find, next, sort */
static int find_item(LV *lv, int start, const LVFINDINFOA *fi, BOOL wide)
{
    if (!fi)
        return -1;
    int n = count(lv);
    if (n <= 0)
        return -1;
    char want[260] = "";
    if (fi->flags & (LVFI_STRING | LVFI_PARTIAL)) {
        if (wide)
            cc_w2a((const WCHAR *)fi->psz, want, sizeof want);
        else if (fi->psz)
            lstrcpynA(want, fi->psz, sizeof want);
    }
    if (ownerdata(lv)) {
        NMLVFINDITEMA nf;
        memset(&nf, 0, sizeof nf);
        nf.iStart = start + 1;
        nf.lvfi = *fi;
        nf.lvfi.psz = want;
        LRESULT r = notify_hdr(lv, LVN_ODFINDITEMA, &nf.hdr);
        return (int)r;
    }
    int wl = lstrlenA(want);
    char buf[260];
    for (int k = 0; k < n; k++) {
        int i = start + 1 + k;
        if (i >= n) {
            if (!(fi->flags & LVFI_WRAP))
                return -1;
            i -= n;
        }
        if (fi->flags & LVFI_PARAM) {
            if (lv->items[i]->lparam == fi->lParam)
                return i;
            continue;
        }
        if (fi->flags & (LVFI_STRING | LVFI_PARTIAL)) {
            item_text(lv, i, 0, buf, sizeof buf);
            if (fi->flags & LVFI_PARTIAL) {
                if (CompareStringA(LOCALE_USER_DEFAULT, NORM_IGNORECASE, buf, CC_MIN(wl, lstrlenA(buf)), want, wl) == CSTR_EQUAL &&
                    lstrlenA(buf) >= wl)
                    return i;
            } else if (!lstrcmpiA(buf, want))
                return i;
        }
    }
    return -1;
}

static int next_item(LV *lv, int start, UINT flags)
{
    int n = count(lv);
    UINT want = 0;
    if (flags & LVNI_SELECTED)
        want |= LVIS_SELECTED;
    if (flags & LVNI_FOCUSED)
        want |= LVIS_FOCUSED;
    if (flags & LVNI_CUT)
        want |= LVIS_CUT;
    if (flags & LVNI_DROPHILITED)
        want |= LVIS_DROPHILITED;
    UINT dir = flags & (LVNI_ABOVE | LVNI_BELOW | LVNI_TOLEFT | LVNI_TORIGHT);
    if (!dir) {
        for (int i = start + 1; i < n; i++)
            if ((item_state(lv, i) & want) == want)
                return i;
        return -1;
    }
    if (start < 0 || start >= n)
        return -1;
    DWORD v = view(lv);
    if (v == LVS_REPORT) {
        int step = dir & LVNI_ABOVE ? -1 : dir & LVNI_BELOW ? 1 : 0;
        if (!step)
            return -1;
        for (int i = start + step; i >= 0 && i < n; i += step)
            if ((item_state(lv, i) & want) == want)
                return i;
        return -1;
    }
    if (v == LVS_LIST) {
        int pp = per_page(lv);
        int step = dir & LVNI_ABOVE ? -1 : dir & LVNI_BELOW ? 1 : dir & LVNI_TOLEFT ? -pp : pp;
        for (int i = start + step; i >= 0 && i < n; i += step)
            if ((item_state(lv, i) & want) == want)
                return i;
        return -1;
    }
    /* icon views: the nearest item in that direction */
    IRECTS a;
    item_rects(lv, start, &a);
    int ax = (a.bounds.left + a.bounds.right) / 2, ay = (a.bounds.top + a.bounds.bottom) / 2;
    int best = -1, bestd = 0x7FFFFFFF;
    for (int i = 0; i < n; i++) {
        if (i == start || (item_state(lv, i) & want) != want)
            continue;
        IRECTS b;
        item_rects(lv, i, &b);
        int bx = (b.bounds.left + b.bounds.right) / 2, by = (b.bounds.top + b.bounds.bottom) / 2;
        int dx = bx - ax, dy = by - ay;
        BOOL ok = (dir & LVNI_ABOVE) ? dy < 0 && CC_ABS(dx) <= CC_ABS(dy) * 2 + 8 :
                  (dir & LVNI_BELOW) ? dy > 0 && CC_ABS(dx) <= CC_ABS(dy) * 2 + 8 :
                  (dir & LVNI_TOLEFT) ? dx < 0 && CC_ABS(dy) <= CC_ABS(dx) :
                                        dx > 0 && CC_ABS(dy) <= CC_ABS(dx);
        int d = dx * dx + dy * dy;
        if (ok && d < bestd) {
            bestd = d;
            best = i;
        }
    }
    return best;
}

typedef struct {
    PFNLVCOMPARE fn;
    LPARAM lp;
} SORTCTX;

static void sort_items(LV *lv, PFNLVCOMPARE fn, LPARAM lp)
{
    if (!fn || ownerdata(lv) || lv->n < 2)
        return;
    LVI **tmp = CC_ALLOC(lv->n * sizeof(LVI *));
    if (!tmp)
        return;
    LVI *focus = lv->focus >= 0 ? lv->items[lv->focus] : NULL;
    LVI *mark = lv->mark >= 0 && lv->mark < lv->n ? lv->items[lv->mark] : NULL;
    LVI **a = lv->items;
    int n = lv->n;
    for (int width = 1; width < n; width *= 2) {
        for (int lo = 0; lo < n; lo += 2 * width) {
            int mid = CC_MIN(lo + width, n), hi = CC_MIN(lo + 2 * width, n);
            int i = lo, j = mid, k = lo;
            while (i < mid && j < hi)
                tmp[k++] = fn(a[i]->lparam, a[j]->lparam, lp) <= 0 ? a[i++] : a[j++];
            while (i < mid)
                tmp[k++] = a[i++];
            while (j < hi)
                tmp[k++] = a[j++];
        }
        memcpy(a, tmp, n * sizeof(LVI *));
    }
    CC_FREE(tmp);
    lv->focus = lv->mark = -1;
    for (int i = 0; i < n; i++) {
        if (a[i] == focus)
            lv->focus = i;
        if (a[i] == mark)
            lv->mark = i;
        a[i]->placed = FALSE;
    }
    update_scroll(lv);
    InvalidateRect(lv->self, NULL, TRUE);
}

/* ------------------------------------------------------------------ mouse and keyboard */
static void click_select(LV *lv, int i, BOOL ctrl, BOOL shift)
{
    BOOL single = (style(lv) & LVS_SINGLESEL) != 0;
    if (i < 0) {
        if (!ctrl && !shift)
            select_only(lv, -1);
        return;
    }
    if (shift && !single && lv->mark >= 0) {
        select_range(lv, lv->mark, i);
    } else if (ctrl && !single) {
        set_state(lv, i, item_state(lv, i) ^ LVIS_SELECTED, LVIS_SELECTED);
        lv->mark = i;
    } else {
        select_only(lv, i);
        set_state(lv, i, LVIS_SELECTED, LVIS_SELECTED);
        lv->mark = i;
    }
    set_state(lv, i, LVIS_FOCUSED, LVIS_FOCUSED);
}

static void key_move(LV *lv, int to)
{
    int n = count(lv);
    if (to < 0 || to >= n)
        return;
    BOOL ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    if (ctrl && !shift) {
        set_state(lv, to, LVIS_FOCUSED, LVIS_FOCUSED);
    } else if (shift && !(style(lv) & LVS_SINGLESEL)) {
        if (lv->mark < 0)
            lv->mark = lv->focus >= 0 ? lv->focus : to;
        select_range(lv, lv->mark, to);
        set_state(lv, to, LVIS_FOCUSED, LVIS_FOCUSED);
    } else {
        select_only(lv, to);
        set_state(lv, to, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        lv->mark = to;
    }
    ensure_visible(lv, to, FALSE);
}

static void on_key(LV *lv, UINT vk)
{
    int n = count(lv);
    NMLVKEYDOWN kd;
    kd.wVKey = (WORD)vk;
    kd.flags = 0;
    notify_hdr(lv, LVN_KEYDOWN, &kd.hdr);
    if (!n)
        return;
    int cur = lv->focus >= 0 ? lv->focus : 0;
    DWORD v = view(lv);
    int to = -1;
    switch (vk) {
    case VK_UP:
        to = v == LVS_REPORT || v == LVS_LIST ? cur - 1 : next_item(lv, cur, LVNI_ABOVE);
        if (lv->focus < 0)
            to = 0;
        break;
    case VK_DOWN:
        to = v == LVS_REPORT || v == LVS_LIST ? cur + 1 : next_item(lv, cur, LVNI_BELOW);
        if (lv->focus < 0)
            to = 0;
        break;
    case VK_LEFT:
        if (v == LVS_REPORT) {
            scroll_to(lv, SB_HORZ, lv->scrollx - 16);
            return;
        }
        to = v == LVS_LIST ? cur - per_page(lv) : next_item(lv, cur, LVNI_TOLEFT);
        break;
    case VK_RIGHT:
        if (v == LVS_REPORT) {
            scroll_to(lv, SB_HORZ, lv->scrollx + 16);
            return;
        }
        to = v == LVS_LIST ? cur + per_page(lv) : next_item(lv, cur, LVNI_TORIGHT);
        break;
    case VK_HOME:
        to = 0;
        break;
    case VK_END:
        to = n - 1;
        break;
    case VK_PRIOR:
        to = v == LVS_REPORT ? (cur == lv->top ? cur - per_page(lv) + 1 : lv->top) : cur - per_page(lv);
        if (to < 0)
            to = 0;
        break;
    case VK_NEXT: {
        int pp = per_page(lv);
        to = v == LVS_REPORT ? (cur == lv->top + pp - 1 ? cur + pp - 1 : lv->top + pp - 1) : cur + pp;
        if (to >= n)
            to = n - 1;
        break;
    }
    case VK_SPACE:
        if (GetKeyState(VK_CONTROL) < 0 && lv->focus >= 0 && !(style(lv) & LVS_SINGLESEL))
            set_state(lv, lv->focus, item_state(lv, lv->focus) ^ LVIS_SELECTED, LVIS_SELECTED);
        else if (lv->focus >= 0)
            set_state(lv, lv->focus, LVIS_SELECTED, LVIS_SELECTED);
        return;
    case VK_RETURN:
        notify_code(lv, NM_RETURN);
        {
            NMITEMACTIVATE ia;
            memset(&ia, 0, sizeof ia);
            ia.iItem = lv->focus;
            notify_hdr(lv, LVN_ITEMACTIVATE, &ia.hdr);
        }
        return;
    case VK_F2:
        if ((style(lv) & LVS_EDITLABELS) && lv->focus >= 0)
            edit_label(lv, lv->focus);
        return;
    default:
        return;
    }
    if (to >= 0 && to < n)
        key_move(lv, to);
}

static void on_char(LV *lv, char c)
{
    if ((BYTE)c < ' ')
        return;
    DWORD now = GetTickCount();
    int len = lstrlenA(lv->isearch);
    if (now - lv->isearch_time > 1000)
        len = 0;
    lv->isearch_time = now;
    if (len < (int)sizeof lv->isearch - 1) {
        lv->isearch[len] = c;
        lv->isearch[len + 1] = 0;
    }
    LVFINDINFOA fi;
    memset(&fi, 0, sizeof fi);
    fi.flags = LVFI_PARTIAL | LVFI_WRAP;
    fi.psz = lv->isearch;
    /* a repeated first letter steps through the matches */
    int start = lv->focus;
    if (len == 0 || (len == 1 && lv->isearch[0] == c))
        ;
    else
        start = lv->focus - 1;
    if (len == 1 && lv->isearch[0] == c) {
        lv->isearch[1] = 0;
    }
    int i = find_item(lv, start, &fi, FALSE);
    if (i >= 0)
        key_move(lv, i);
}

static void on_button_down(LV *lv, POINT pt, BOOL right, BOOL dbl)
{
    if (lv->edit)
        end_edit(lv, FALSE);
    if (GetFocus() != lv->self)
        SetFocus(lv->self);
    UINT flags;
    int i = hittest(lv, pt, &flags, NULL);
    BOOL ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    if (dbl) {
        NMITEMACTIVATE ia;
        memset(&ia, 0, sizeof ia);
        ia.iItem = i;
        ia.ptAction = pt;
        notify_hdr(lv, right ? NM_RDBLCLK : NM_DBLCLK, &ia.hdr);
        if (!right && i >= 0) {
            notify_hdr(lv, LVN_ITEMACTIVATE, &ia.hdr);
        }
        lv->edit_pending = FALSE;
        KillTimer(lv->self, LVTIMER_EDIT);
        return;
    }
    BOOL was_sel = i >= 0 && (item_state(lv, i) & LVIS_SELECTED) && (item_state(lv, i) & LVIS_FOCUSED);
    if (right) {
        if (i >= 0 && !(item_state(lv, i) & LVIS_SELECTED))
            click_select(lv, i, FALSE, FALSE);
        else if (i >= 0)
            set_state(lv, i, LVIS_FOCUSED, LVIS_FOCUSED);
    } else if (!(i >= 0 && (item_state(lv, i) & LVIS_SELECTED) && !ctrl && !shift))
        click_select(lv, i, ctrl, shift);
    else
        set_state(lv, i, LVIS_FOCUSED, LVIS_FOCUSED);
    /* wait for a drag or a release */
    lv->lbutton_down = !right;
    lv->down_pt = pt;
    lv->down_item = i;
    SetCapture(lv->self);
    MSG m;
    BOOL dragged = FALSE;
    int dx = GetSystemMetrics(SM_CXDRAG), dy = GetSystemMetrics(SM_CYDRAG);
    for (;;) {
        if (!GetMessageA(&m, NULL, 0, 0)) {
            PostQuitMessage((int)m.wParam);
            break;
        }
        if (m.message == WM_MOUSEMOVE && m.hwnd == lv->self) {
            POINT p = { (short)LOWORD(m.lParam), (short)HIWORD(m.lParam) };
            if (CC_ABS(p.x - pt.x) > dx || CC_ABS(p.y - pt.y) > dy) {
                dragged = TRUE;
                break;
            }
            continue;
        }
        if ((m.message == (right ? WM_RBUTTONUP : WM_LBUTTONUP)) || m.message == WM_CAPTURECHANGED ||
            (m.message == WM_KEYDOWN && m.wParam == VK_ESCAPE))
            break;
        if (m.message == (right ? WM_LBUTTONDOWN : WM_RBUTTONDOWN))
            break;
        TranslateMessage(&m);
        DispatchMessageA(&m);
        if (GetCapture() != lv->self)
            break;
    }
    if (GetCapture() == lv->self)
        ReleaseCapture();
    lv->lbutton_down = FALSE;
    if (!IsWindow(lv->self))
        return;
    if (dragged && i >= 0) {
        notify_lv(lv, right ? LVN_BEGINRDRAG : LVN_BEGINDRAG, i, 0, 0, 0, 0, pt);
        return;
    }
    if (!right && i >= 0 && !ctrl && !shift && (item_state(lv, i) & LVIS_SELECTED))
        click_select(lv, i, FALSE, FALSE);
    NMITEMACTIVATE ia;
    memset(&ia, 0, sizeof ia);
    ia.iItem = i;
    ia.ptAction = pt;
    notify_hdr(lv, right ? NM_RCLICK : NM_CLICK, &ia.hdr);
    if (right) {
        POINT sp = pt;
        ClientToScreen(lv->self, &sp);
        SendMessageA(lv->self, WM_CONTEXTMENU, (WPARAM)lv->self, MAKELPARAM(sp.x, sp.y));
    }
    if (!right && was_sel && (style(lv) & LVS_EDITLABELS) && (flags & LVHT_ONITEMLABEL) && !ctrl && !shift) {
        lv->edit_pending = TRUE;
        lv->edit_item = i;
        SetTimer(lv->self, LVTIMER_EDIT, GetDoubleClickTime(), NULL);
    }
}

/* ------------------------------------------------------------------ the window procedure */
static void set_font(LV *lv, HFONT f)
{
    lv->font = f;
    lv->font_h = cc_font_height(lv->self, f);
    if (lv->header)
        SendMessageA(lv->header, WM_SETFONT, (WPARAM)f, TRUE);
}

static void create_header(LV *lv)
{
    if (lv->header)
        return;
    DWORD hs = WS_CHILD | HDS_HORZ;
    if (!(style(lv) & LVS_NOSORTHEADER))
        hs |= HDS_BUTTONS;
    if (lv->exstyle & LVS_EX_HEADERDRAGDROP)
        hs |= HDS_DRAGDROP;
    lv->header = CreateWindowExA(0, WC_HEADERA, NULL, hs, 0, 0, 0, 0, lv->self, NULL,
                                 (HINSTANCE)GetWindowLongA(lv->self, GWL_HINSTANCE), NULL);
    if (lv->header) {
        SendMessageA(lv->header, WM_SETFONT, (WPARAM)(lv->font ? lv->font : cc_gui_font()), FALSE);
        for (int c = 0; c < lv->ncols; c++)
            sync_header_item(lv, c, TRUE);
    }
}

static void update_all(LV *lv)
{
    update_scroll(lv);
    InvalidateRect(lv->self, NULL, TRUE);
}

static LRESULT on_header_notify(LV *lv, NMHEADERA *nm)
{
    switch (nm->hdr.code) {
    case HDN_ITEMCLICKA:
    case HDN_ITEMCLICKW: {
        POINT pt = { 0, 0 };
        notify_lv(lv, LVN_COLUMNCLICK, -1, nm->iItem, 0, 0, 0, pt);
        return 0;
    }
    case HDN_TRACKA:
    case HDN_TRACKW:
    case HDN_ITEMCHANGEDA:
    case HDN_ITEMCHANGEDW:
        if (nm->pitem && (nm->pitem->mask & HDI_WIDTH) && nm->iItem >= 0 && nm->iItem < lv->ncols) {
            lv->cols[nm->iItem].cx = nm->pitem->cxy;
            update_scroll(lv);
            InvalidateRect(lv->self, NULL, TRUE);
        }
        /* let the application see header changes too */
        return SendMessageA(lv->notify, WM_NOTIFY, nm->hdr.idFrom, (LPARAM)nm);
    case HDN_DIVIDERDBLCLICKA:
    case HDN_DIVIDERDBLCLICKW:
        set_column_width(lv, nm->iItem, LVSCW_AUTOSIZE);
        return 0;
    case HDN_ENDDRAG:
        InvalidateRect(lv->self, NULL, TRUE);
        return SendMessageA(lv->notify, WM_NOTIFY, nm->hdr.idFrom, (LPARAM)nm);
    default:
        /* pass the rest (begin/end track, ...) on to the application */
        return SendMessageA(lv->notify, WM_NOTIFY, nm->hdr.idFrom, (LPARAM)nm);
    }
}

static LRESULT CALLBACK lv_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    LV *lv = lv_of(h);
    if (!lv && msg != WM_NCCREATE)
        return DefWindowProcA(h, msg, wp, lp);
    switch (msg) {
    case WM_NCCREATE:
        lv = CC_ALLOC(sizeof *lv);
        if (!lv)
            return FALSE;
        lv->self = h;
        lv->notify = ((CREATESTRUCTA *)lp)->hwndParent;
        lv->bk = GetSysColor(COLOR_WINDOW);
        lv->text = GetSysColor(COLOR_WINDOWTEXT);
        lv->textbk = CLR_DEFAULT;
        lv->focus = lv->mark = lv->hot = -1;
        lv->icon_sx = GetSystemMetrics(SM_CXICONSPACING);
        lv->icon_sy = GetSystemMetrics(SM_CYICONSPACING);
        if (lv->icon_sx < 43)
            lv->icon_sx = 75;
        if (lv->icon_sy < 43)
            lv->icon_sy = 75;
        CC_SETSTATE(h, lv);
        break;
    case WM_CREATE:
        lv->unicode_parent = cc_parent_unicode(h, lv->notify);
        set_font(lv, NULL);
        if (view(lv) == LVS_REPORT)
            create_header(lv);
        if (style(lv) & LVS_OWNERDRAWFIXED) {
            MEASUREITEMSTRUCT mi;
            memset(&mi, 0, sizeof mi);
            mi.CtlType = ODT_LISTVIEW;
            mi.CtlID = GetWindowLongA(h, GWL_ID);
            mi.itemHeight = row_height(lv);
            SendMessageA(lv->notify, WM_MEASUREITEM, mi.CtlID, (LPARAM)&mi);
        }
        update_scroll(lv);
        return 0;
    case WM_DESTROY:
        lv->destroying = TRUE;
        if (lv->edit)
            end_edit(lv, TRUE);
        delete_all(lv);
        break;
    case WM_NCDESTROY:
        for (int c = 0; c < lv->ncols; c++)
            if (!CC_ISCALLBACK(lv->cols[c].text))
                CC_FREE(lv->cols[c].text);
        CC_FREE(lv->cols);
        CC_FREE(lv->items);
        CC_FREE(lv->odstate);
        if (!(style(lv) & LVS_SHAREIMAGELISTS)) {
            if (lv->il_normal)
                ImageList_Destroy(lv->il_normal);
            if (lv->il_small)
                ImageList_Destroy(lv->il_small);
            if (lv->il_state)
                ImageList_Destroy(lv->il_state);
        }
        CC_FREE(lv);
        CC_SETSTATE(h, 0);
        break;
    case WM_NOTIFYFORMAT:
        if ((HWND)wp == lv->header)
            return NFR_ANSI;
        if (lp == NF_REQUERY)
            lv->unicode_parent = cc_parent_unicode(h, lv->notify);
        return lv->unicode_parent ? NFR_UNICODE : NFR_ANSI;
    case WM_NOTIFY: {
        NMHDR *nm = (NMHDR *)lp;
        if (nm && nm->hwndFrom == lv->header)
            return on_header_notify(lv, (NMHEADERA *)lp);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
    case WM_PRINTCLIENT: {
        PAINTSTRUCT ps;
        HDC dc = wp ? (HDC)wp : BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        lv_paint(lv, dc, wp ? &rc : &ps.rcPaint);
        if (!wp)
            EndPaint(h, &ps);
        return 0;
    }
    case WM_SIZE:
        update_scroll(lv);
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_STYLECHANGED:
        if (wp == GWL_STYLE) {
            const STYLESTRUCT *ss = (const STYLESTRUCT *)lp;
            if ((ss->styleOld ^ ss->styleNew) & (LVS_TYPEMASK | LVS_NOCOLUMNHEADER | LVS_ALIGNMASK)) {
                if ((ss->styleNew & LVS_TYPEMASK) == LVS_REPORT)
                    create_header(lv);
                lv->top = lv->scrollx = 0;
                lv->origin.x = lv->origin.y = 0;
                for (int i = 0; i < lv->n; i++)
                    lv->items[i]->placed = FALSE;
            }
            update_all(lv);
        }
        return 0;
    case WM_SETFONT:
        set_font(lv, (HFONT)wp);
        update_scroll(lv);
        if (LOWORD(lp))
            InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_GETFONT:
        return (LRESULT)lv->font;
    case WM_SETFOCUS:
        lv->has_focus = TRUE;
        if (lv->focus < 0 && count(lv) > 0)
            lv->focus = 0;
        notify_code(lv, NM_SETFOCUS);
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_KILLFOCUS:
        lv->has_focus = FALSE;
        notify_code(lv, NM_KILLFOCUS);
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTARROWS | DLGC_WANTCHARS;
    case WM_VSCROLL:
        if (lv->edit)
            end_edit(lv, FALSE);
        on_scroll(lv, SB_VERT, LOWORD(wp));
        return 0;
    case WM_HSCROLL:
        if (lv->edit)
            end_edit(lv, FALSE);
        on_scroll(lv, SB_HORZ, LOWORD(wp));
        return 0;
    case WM_MOUSEWHEEL: {
        int d = (short)HIWORD(wp) / WHEEL_DELTA;
        for (int k = 0; k < CC_ABS(d) * 3; k++)
            on_scroll(lv, view(lv) == LVS_LIST ? SB_HORZ : SB_VERT, d > 0 ? SB_LINEUP : SB_LINEDOWN);
        return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDBLCLK: {
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        on_button_down(lv, pt, msg == WM_RBUTTONDOWN || msg == WM_RBUTTONDBLCLK,
                       msg == WM_LBUTTONDBLCLK || msg == WM_RBUTTONDBLCLK);
        return 0;
    }
    case WM_TIMER:
        if (wp == LVTIMER_EDIT) {
            KillTimer(h, LVTIMER_EDIT);
            if (lv->edit_pending) {
                lv->edit_pending = FALSE;
                edit_label(lv, lv->edit_item);
            }
        }
        return 0;
    case WM_KEYDOWN:
        on_key(lv, (UINT)wp);
        return 0;
    case WM_CHAR:
        on_char(lv, (char)wp);
        return 0;
    case WM_COMMAND:
        if ((HWND)lp == lv->edit && lv->edit)
            return 0;
        break;
    case WM_CTLCOLOREDIT:
        return DefWindowProcA(h, msg, wp, lp);
    case WM_SYSCOLORCHANGE:
        InvalidateRect(h, NULL, TRUE);
        return 0;
    }
    switch (msg) {
    case LVM_GETBKCOLOR:
        return lv->bk;
    case LVM_SETBKCOLOR:
        lv->bk = (COLORREF)lp;
        InvalidateRect(h, NULL, TRUE);
        return TRUE;
    case LVM_GETTEXTCOLOR:
        return lv->text;
    case LVM_SETTEXTCOLOR:
        lv->text = (COLORREF)lp;
        InvalidateRect(h, NULL, TRUE);
        return TRUE;
    case LVM_GETTEXTBKCOLOR:
        return lv->textbk;
    case LVM_SETTEXTBKCOLOR:
        lv->textbk = (COLORREF)lp;
        InvalidateRect(h, NULL, TRUE);
        return TRUE;
    case LVM_GETIMAGELIST:
        return (LRESULT)(wp == LVSIL_NORMAL ? lv->il_normal : wp == LVSIL_SMALL ? lv->il_small : wp == LVSIL_STATE ? lv->il_state : NULL);
    case LVM_SETIMAGELIST: {
        HIMAGELIST o = NULL, n = (HIMAGELIST)lp;
        if (wp == LVSIL_NORMAL) {
            o = lv->il_normal;
            lv->il_normal = n;
        } else if (wp == LVSIL_SMALL) {
            o = lv->il_small;
            lv->il_small = n;
        } else if (wp == LVSIL_STATE) {
            o = lv->il_state;
            lv->il_state = n;
        }
        update_all(lv);
        return (LRESULT)o;
    }
    case LVM_GETITEMCOUNT:
        return count(lv);
    case LVM_GETITEMA:
        return get_item(lv, (LVITEMA *)lp, FALSE);
    case LVM_GETITEMW:
        return get_item(lv, (LVITEMA *)lp, TRUE);
    case LVM_SETITEMA:
        return set_item(lv, (const LVITEMA *)lp, FALSE);
    case LVM_SETITEMW:
        return set_item(lv, (const LVITEMA *)lp, TRUE);
    case LVM_INSERTITEMA:
        return insert_item(lv, (const LVITEMA *)lp, FALSE);
    case LVM_INSERTITEMW:
        return insert_item(lv, (const LVITEMA *)lp, TRUE);
    case LVM_DELETEITEM:
        return delete_item(lv, (int)wp);
    case LVM_DELETEALLITEMS:
        return delete_all(lv);
    case LVM_GETCALLBACKMASK:
        return lv->cbmask;
    case LVM_SETCALLBACKMASK:
        lv->cbmask = (UINT)wp;
        return TRUE;
    case LVM_GETNEXTITEM:
        return next_item(lv, (int)wp, LOWORD(lp));
    case LVM_FINDITEMA:
        return find_item(lv, (int)wp, (const LVFINDINFOA *)lp, FALSE);
    case LVM_FINDITEMW:
        return find_item(lv, (int)wp, (const LVFINDINFOA *)lp, TRUE);
    case LVM_GETITEMRECT: {
        RECT *r = (RECT *)lp;
        if (!r || (int)wp < 0 || (int)wp >= count(lv))
            return FALSE;
        IRECTS ir;
        item_rects(lv, (int)wp, &ir);
        switch (r->left) {
        case LVIR_ICON: *r = ir.icon; break;
        case LVIR_LABEL: *r = ir.label; break;
        case LVIR_SELECTBOUNDS: UnionRect(r, &ir.icon, &ir.label); break;
        default: *r = ir.bounds; break;
        }
        return TRUE;
    }
    case LVM_GETSUBITEMRECT: {
        RECT *r = (RECT *)lp;
        if (!r || (int)wp < 0 || (int)wp >= count(lv) || view(lv) != LVS_REPORT)
            return FALSE;
        int sub = r->top, code = r->left;
        IRECTS ir;
        item_rects(lv, (int)wp, &ir);
        if (sub == 0) {
            *r = code == LVIR_ICON ? ir.icon : code == LVIR_LABEL ? ir.label : ir.bounds;
            return TRUE;
        }
        for (int c = 0; c < lv->ncols; c++)
            if (column_sub(lv, c) == sub) {
                RECT cr;
                column_rect(lv, c, &cr);
                cr.top = ir.bounds.top;
                cr.bottom = ir.bounds.bottom;
                if (code == LVIR_ICON)
                    cr.right = cr.left + small_cx(lv);
                *r = cr;
                return TRUE;
            }
        return FALSE;
    }
    case LVM_SETITEMPOSITION:
    case LVM_SETITEMPOSITION32: {
        int i = (int)wp;
        if (ownerdata(lv) || i < 0 || i >= lv->n)
            return FALSE;
        POINT p;
        if (msg == LVM_SETITEMPOSITION) {
            p.x = (short)LOWORD(lp);
            p.y = (short)HIWORD(lp);
        } else
            p = *(POINT *)lp;
        lv->items[i]->pos.x = p.x + lv->origin.x;
        lv->items[i]->pos.y = p.y + lv->origin.y;
        lv->items[i]->placed = TRUE;
        update_all(lv);
        return TRUE;
    }
    case LVM_GETITEMPOSITION: {
        POINT *p = (POINT *)lp;
        if (!p || (int)wp < 0 || (int)wp >= count(lv))
            return FALSE;
        IRECTS ir;
        item_rects(lv, (int)wp, &ir);
        if (view(lv) == LVS_ICON || view(lv) == LVS_SMALLICON) {
            p->x = lv->items[wp]->pos.x - lv->origin.x;
            p->y = lv->items[wp]->pos.y - lv->origin.y;
        } else {
            p->x = ir.bounds.left;
            p->y = ir.bounds.top;
        }
        return TRUE;
    }
    case LVM_GETSTRINGWIDTHA:
        return text_width(lv, (const char *)lp);
    case LVM_GETSTRINGWIDTHW: {
        char *a = cc_strdup_w((const WCHAR *)lp);
        int w = text_width(lv, a ? a : "");
        CC_FREE(a);
        return w;
    }
    case LVM_HITTEST:
    case LVM_SUBITEMHITTEST: {
        LVHITTESTINFO *hi = (LVHITTESTINFO *)lp;
        if (!hi)
            return -1;
        UINT f;
        int sub = 0;
        hi->iItem = hittest(lv, hi->pt, &f, msg == LVM_SUBITEMHITTEST ? &sub : NULL);
        hi->flags = f;
        if (msg == LVM_SUBITEMHITTEST) {
            hi->iSubItem = hi->iItem >= 0 ? column_sub(lv, sub) : 0;
        }
        return hi->iItem;
    }
    case LVM_ENSUREVISIBLE:
        return ensure_visible(lv, (int)wp, lp != 0);
    case LVM_SCROLL: {
        int dx = (int)wp, dy = (int)lp;
        DWORD v = view(lv);
        if (v == LVS_REPORT) {
            if (dy)
                scroll_to(lv, SB_VERT, lv->top + dy / row_height(lv));
            if (dx)
                scroll_to(lv, SB_HORZ, lv->scrollx + dx);
        } else if (v == LVS_LIST) {
            if (dx)
                scroll_to(lv, SB_HORZ, lv->scrollx + dx / list_col_width(lv));
        } else {
            if (dy)
                scroll_to(lv, SB_VERT, lv->origin.y + dy);
            if (dx)
                scroll_to(lv, SB_HORZ, lv->origin.x + dx);
        }
        return TRUE;
    }
    case LVM_REDRAWITEMS:
        for (int i = (int)wp; i <= (int)lp && i < count(lv); i++)
            redraw_item(lv, i);
        return TRUE;
    case LVM_ARRANGE:
        for (int i = 0; i < lv->n; i++)
            lv->items[i]->placed = FALSE;
        update_all(lv);
        return TRUE;
    case LVM_EDITLABELA:
    case LVM_EDITLABELW:
        return (LRESULT)edit_label(lv, (int)wp);
    case LVM_GETEDITCONTROL:
        return (LRESULT)lv->edit;
    case LVM_GETCOLUMNA:
        return get_column(lv, (int)wp, (LVCOLUMNA *)lp, FALSE);
    case LVM_GETCOLUMNW:
        return get_column(lv, (int)wp, (LVCOLUMNA *)lp, TRUE);
    case LVM_SETCOLUMNA:
        return set_column(lv, (int)wp, (const LVCOLUMNA *)lp, FALSE);
    case LVM_SETCOLUMNW:
        return set_column(lv, (int)wp, (const LVCOLUMNA *)lp, TRUE);
    case LVM_INSERTCOLUMNA:
        create_header(lv);
        return insert_column(lv, (int)wp, (const LVCOLUMNA *)lp, FALSE);
    case LVM_INSERTCOLUMNW:
        create_header(lv);
        return insert_column(lv, (int)wp, (const LVCOLUMNA *)lp, TRUE);
    case LVM_DELETECOLUMN:
        return delete_column(lv, (int)wp);
    case LVM_GETCOLUMNWIDTH:
        if (view(lv) == LVS_LIST)
            return list_col_width(lv);
        return (int)wp >= 0 && (int)wp < lv->ncols ? lv->cols[wp].cx : 0;
    case LVM_SETCOLUMNWIDTH:
        return set_column_width(lv, (int)wp, (short)LOWORD(lp));
    case LVM_GETHEADER:
        return (LRESULT)lv->header;
    case LVM_CREATEDRAGIMAGE: {
        int i = (int)wp;
        HIMAGELIST src = view(lv) == LVS_ICON ? lv->il_normal : lv->il_small;
        int img = item_image(lv, i, 0);
        if (!src || img < 0)
            return 0;
        int cx, cy;
        ImageList_GetIconSize(src, &cx, &cy);
        HIMAGELIST d = ImageList_Create(cx, cy, ILC_MASK | ILC_COLOR32, 1, 1);
        HICON ic = ImageList_GetIcon(src, img, ILD_NORMAL);
        if (d && ic)
            ImageList_ReplaceIcon(d, -1, ic);
        if (ic)
            DestroyIcon(ic);
        if (lp) {
            IRECTS ir;
            item_rects(lv, i, &ir);
            ((POINT *)lp)->x = ir.icon.left;
            ((POINT *)lp)->y = ir.icon.top;
        }
        return (LRESULT)d;
    }
    case LVM_GETVIEWRECT: {
        RECT *r = (RECT *)lp;
        if (!r)
            return FALSE;
        DWORD v = view(lv);
        if (v == LVS_ICON || v == LVS_SMALLICON) {
            view_rect(lv, r);
            OffsetRect(r, -lv->origin.x, -lv->origin.y);
        } else {
            GetClientRect(h, r);
            if (v == LVS_REPORT)
                r->bottom = header_height(lv) + count(lv) * row_height(lv) - lv->top * row_height(lv);
        }
        return TRUE;
    }
    case LVM_GETTOPINDEX: {
        DWORD v = view(lv);
        if (v == LVS_REPORT)
            return lv->top;
        if (v == LVS_LIST)
            return lv->scrollx * per_page(lv);
        return 0;
    }
    case LVM_GETCOUNTPERPAGE: {
        DWORD v = view(lv);
        if (v == LVS_REPORT)
            return per_page(lv);
        if (v == LVS_LIST) {
            RECT rc;
            GetClientRect(h, &rc);
            return per_page(lv) * CC_MAX(1, rc.right / list_col_width(lv));
        }
        return count(lv);
    }
    case LVM_GETORIGIN: {
        POINT *p = (POINT *)lp;
        DWORD v = view(lv);
        if (!p || (v != LVS_ICON && v != LVS_SMALLICON))
            return FALSE;
        *p = lv->origin;
        return TRUE;
    }
    case LVM_UPDATE:
        if (style(lv) & LVS_AUTOARRANGE)
            arrange(lv);
        redraw_item(lv, (int)wp);
        return TRUE;
    case LVM_SETITEMSTATE: {
        const LVITEMA *li = (const LVITEMA *)lp;
        if (!li)
            return FALSE;
        if ((int)wp == -1) {
            int n = count(lv);
            for (int i = 0; i < n; i++)
                set_state(lv, i, li->state, li->stateMask & ~LVIS_FOCUSED);
            return TRUE;
        }
        if ((li->state & li->stateMask & LVIS_SELECTED) && (style(lv) & LVS_SINGLESEL))
            select_only(lv, (int)wp);
        return set_state(lv, (int)wp, li->state, li->stateMask);
    }
    case LVM_GETITEMSTATE:
        return item_state(lv, (int)wp) & (UINT)lp;
    case LVM_GETITEMTEXTA:
    case LVM_GETITEMTEXTW: {
        LVITEMA *li = (LVITEMA *)lp;
        if (!li || !li->pszText || li->cchTextMax <= 0)
            return 0;
        char buf[1024];
        item_text(lv, (int)wp, li->iSubItem, buf, sizeof buf);
        if (msg == LVM_GETITEMTEXTW) {
            cc_a2w(buf, (WCHAR *)li->pszText, li->cchTextMax);
            return lstrlenW((WCHAR *)li->pszText);
        }
        lstrcpynA(li->pszText, buf, li->cchTextMax);
        return lstrlenA(li->pszText);
    }
    case LVM_SETITEMTEXTA:
    case LVM_SETITEMTEXTW: {
        LVITEMA li = *(const LVITEMA *)lp;
        li.mask = LVIF_TEXT;
        li.iItem = (int)wp;
        return set_item(lv, &li, msg == LVM_SETITEMTEXTW);
    }
    case LVM_SETITEMCOUNT:
        if (ownerdata(lv)) {
            int n = (int)wp;
            BYTE *st = CC_REALLOC(lv->odstate, n + 1);
            if (!st)
                return FALSE;
            if (n > lv->odcount)
                memset(st + lv->odcount, 0, n - lv->odcount);
            lv->odstate = st;
            lv->odcount = n;
            if (lv->focus >= n)
                lv->focus = -1;
            if (lv->mark >= n)
                lv->mark = -1;
            update_all(lv);
        } else if ((int)wp > lv->alloc) {
            LVI **ni = CC_REALLOC(lv->items, wp * sizeof(LVI *));
            if (ni) {
                lv->items = ni;
                lv->alloc = (int)wp;
            }
        }
        return TRUE;
    case LVM_SORTITEMS:
        sort_items(lv, (PFNLVCOMPARE)lp, (LPARAM)wp);
        return TRUE;
    case LVM_GETSELECTEDCOUNT:
        return selected_count(lv);
    case LVM_GETITEMSPACING:
        if (wp) {
            int cw, ch;
            small_cell(lv, &cw, &ch);
            return MAKELONG(cw, ch);
        }
        return MAKELONG(lv->icon_sx, lv->icon_sy);
    case LVM_SETICONSPACING: {
        LRESULT o = MAKELONG(lv->icon_sx, lv->icon_sy);
        int cx = (short)LOWORD(lp), cy = (short)HIWORD(lp);
        lv->icon_sx = cx > 0 ? cx : 75;
        lv->icon_sy = cy > 0 ? cy : 75;
        update_all(lv);
        return o;
    }
    case LVM_GETISEARCHSTRINGA:
        if (lp)
            lstrcpyA((char *)lp, lv->isearch);
        return lstrlenA(lv->isearch);
    case LVM_GETISEARCHSTRINGW:
        if (lp)
            cc_a2w(lv->isearch, (WCHAR *)lp, 64);
        return lstrlenA(lv->isearch);
    case LVM_SETEXTENDEDLISTVIEWSTYLE: {
        DWORD o = lv->exstyle, mask = wp ? (DWORD)wp : 0xFFFFFFFF;
        lv->exstyle = (lv->exstyle & ~mask) | ((DWORD)lp & mask);
        if (lv->header) {
            DWORD hs = GetWindowLongA(lv->header, GWL_STYLE);
            hs = (lv->exstyle & LVS_EX_HEADERDRAGDROP) ? hs | HDS_DRAGDROP : hs & ~HDS_DRAGDROP;
            SetWindowLongA(lv->header, GWL_STYLE, hs);
        }
        update_all(lv);
        return o;
    }
    case LVM_GETEXTENDEDLISTVIEWSTYLE:
        return lv->exstyle;
    case LVM_SETCOLUMNORDERARRAY:
        if (!lv->header)
            return FALSE;
        SendMessageA(lv->header, HDM_SETORDERARRAY, wp, lp);
        InvalidateRect(h, NULL, TRUE);
        return TRUE;
    case LVM_GETCOLUMNORDERARRAY:
        if (!lv->header)
            return FALSE;
        return SendMessageA(lv->header, HDM_GETORDERARRAY, wp, lp);
    case LVM_SETHOTITEM: {
        int o = lv->hot;
        lv->hot = (int)wp;
        return o;
    }
    case LVM_GETHOTITEM:
        return lv->hot;
    case LVM_GETSELECTIONMARK:
        return lv->mark;
    case LVM_SETSELECTIONMARK: {
        int o = lv->mark;
        lv->mark = (int)lp;
        return o;
    }
    case LVM_APPROXIMATEVIEWRECT: {
        int n = (int)wp == -1 ? count(lv) : (int)wp;
        DWORD v = view(lv);
        int cx = (short)LOWORD(lp), cy = (short)HIWORD(lp);
        RECT rc;
        GetClientRect(h, &rc);
        if (cx == -1)
            cx = rc.right;
        if (cy == -1)
            cy = rc.bottom;
        if (v == LVS_REPORT)
            return MAKELONG(total_col_width(lv), header_height(lv) + n * row_height(lv));
        if (v == LVS_LIST) {
            int pp = CC_MAX(1, cy / row_height(lv));
            return MAKELONG(((n + pp - 1) / pp) * list_col_width(lv), pp * row_height(lv));
        }
        int cw = lv->icon_sx, ch = lv->icon_sy;
        if (v == LVS_SMALLICON)
            small_cell(lv, &cw, &ch);
        int per = CC_MAX(1, cx / cw);
        return MAKELONG(CC_MIN(n, per) * cw, ((n + per - 1) / per) * ch);
    }
    case CCM_SETUNICODEFORMAT: {
        BOOL o = lv->unicode_parent;
        lv->unicode_parent = wp != 0;
        return o;
    }
    case CCM_GETUNICODEFORMAT:
        return lv->unicode_parent;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

void listview_register(void) { cc_register(WC_LISTVIEWA, lv_proc, CS_DBLCLKS, NULL, NULL, 0); }
