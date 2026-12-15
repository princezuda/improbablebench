/* SysTabControl32: folder tabs above a raised page (or a row of buttons with
 * TCS_BUTTONS). Single-line controls scroll with a small up-down control
 * when the tabs do not fit; multi-line ones wrap and keep the selected row
 * next to the page, as Windows 95 does. */
#include "cc.h"

typedef struct {
    DWORD state;
    char *text;
    int image;
    BYTE *extra;            /* application data: TCM_SETITEMEXTRA bytes (4 = an LPARAM) */
    RECT rc;                /* layout rectangle, before scrolling */
    int row;
} TABITEM;

typedef struct {
    TABITEM *items;
    int n;
    int sel, focus;
    int cbextra;
    HFONT font;
    HIMAGELIST il;
    HWND notify, updown, tooltips;
    int fixed_w, fixed_h;
    int padx, pady;
    int rows;
    int first;              /* first visible item, single-line scrolling */
    BOOL has_focus;
    BOOL unicode_parent;
    int tab_h;
} TAB;

static BOOL is_buttons(HWND h) { return (GetWindowLongA(h, GWL_STYLE) & TCS_BUTTONS) != 0; }
static BOOL is_bottom(HWND h) { return (GetWindowLongA(h, GWL_STYLE) & TCS_BOTTOM) && !is_buttons(h); }

static int item_width(HWND h, TAB *t, HDC dc, TABITEM *it)
{
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    if ((style & TCS_FIXEDWIDTH) && t->fixed_w)
        return t->fixed_w;
    int w = 2 * t->padx;
    if (it->text && !CC_ISCALLBACK(it->text))
        w += cc_text_width(dc, it->text);
    if (t->il && it->image >= 0) {
        int cx, cy;
        ImageList_GetIconSize(t->il, &cx, &cy);
        w += cx + 3;
    }
    return CC_MAX(w, 40);
}

static void layout(HWND h, TAB *t)
{
    RECT rc;
    GetClientRect(h, &rc);
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    HDC dc = GetDC(h);
    HGDIOBJ of = SelectObject(dc, t->font ? t->font : cc_gui_font());
    TEXTMETRICA tm;
    GetTextMetricsA(dc, &tm);
    int imgh = 0;
    if (t->il) {
        int cx;
        ImageList_GetIconSize(t->il, &cx, &imgh);
    }
    t->tab_h = t->fixed_h ? t->fixed_h : CC_MAX(tm.tmHeight, imgh) + 2 * t->pady + (is_buttons(h) ? 2 : 0);
    int avail = rc.right - 4;
    BOOL multi = (style & TCS_MULTILINE) != 0;
    int x = 0, row = 0;
    int gap = is_buttons(h) ? 3 : 0;
    for (int i = 0; i < t->n; i++) {
        int w = item_width(h, t, dc, &t->items[i]);
        if (multi && x > 0 && x + w > avail) {
            row++;
            x = 0;
        }
        SetRect(&t->items[i].rc, x, 0, x + w, t->tab_h);
        t->items[i].row = row;
        x += w + gap;
    }
    t->rows = t->n ? row + 1 : 1;
    /* multi-line rows are stretched to the full width unless ragged */
    if (multi && t->rows > 1 && !(style & TCS_RAGGEDRIGHT)) {
        for (int r = 0; r < t->rows; r++) {
            int first = -1, last = -1;
            for (int i = 0; i < t->n; i++)
                if (t->items[i].row == r) {
                    if (first < 0)
                        first = i;
                    last = i;
                }
            if (first < 0)
                continue;
            int used = t->items[last].rc.right, extra = avail - used, cnt = last - first + 1;
            if (extra <= 0)
                continue;
            int shift = 0;
            for (int i = first; i <= last; i++) {
                int add = extra / cnt + (i - first < extra % cnt ? 1 : 0);
                t->items[i].rc.left += shift;
                shift += add;
                t->items[i].rc.right += shift;
            }
        }
    }
    SelectObject(dc, of);
    ReleaseDC(h, dc);
    /* single line: scroll arrows when the tabs do not fit */
    if (!multi) {
        int total = t->n ? t->items[t->n - 1].rc.right : 0;
        BOOL need = total > avail;
        if (need && !t->updown) {
            t->updown = CreateWindowExA(0, UPDOWN_CLASSA, NULL, WS_CHILD | UDS_HORZ, 0, 0, 32, 16, h, (HMENU)1,
                                        cc_inst, NULL);
        }
        if (t->updown) {
            if (need) {
                SendMessageA(t->updown, UDM_SETRANGE32, 0, t->n - 1);
                SendMessageA(t->updown, UDM_SETPOS, 0, MAKELONG(t->first, 0));
                int uh = CC_MIN(t->tab_h, 16);
                SetWindowPos(t->updown, NULL, rc.right - 2 * uh, is_bottom(h) ? rc.bottom - t->tab_h : t->tab_h - uh,
                             2 * uh, uh, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            } else {
                ShowWindow(t->updown, SW_HIDE);
                t->first = 0;
            }
        }
    }
}

static int display_row(TAB *t, int row)
{
    int selrow = t->sel >= 0 && t->sel < t->n ? t->items[t->sel].row : t->rows - 1;
    return (row + (t->rows - 1 - selrow) + t->rows) % t->rows;
}

static int tabs_height(HWND h, TAB *t) { return t->rows * t->tab_h + (is_buttons(h) ? (t->rows - 1) * 3 : 0); }

/* on-screen rectangle of an item (not including the selection enlargement) */
static BOOL item_screen_rect(HWND h, TAB *t, int i, RECT *r)
{
    if (i < 0 || i >= t->n)
        return FALSE;
    RECT rc;
    GetClientRect(h, &rc);
    *r = t->items[i].rc;
    int dr = display_row(t, t->items[i].row);
    int y;
    if (is_buttons(h))
        y = dr * (t->tab_h + 3);
    else if (is_bottom(h))
        y = rc.bottom - tabs_height(h, t) + (t->rows - 1 - dr) * t->tab_h - 2;
    else
        y = 2 + dr * t->tab_h;
    OffsetRect(r, 2, y);
    if (!(GetWindowLongA(h, GWL_STYLE) & TCS_MULTILINE) && t->first > 0 && t->first < t->n)
        OffsetRect(r, -t->items[t->first].rc.left, 0);
    return TRUE;
}

static void page_rect(HWND h, TAB *t, RECT *r)
{
    GetClientRect(h, r);
    if (is_buttons(h))
        return;
    if (is_bottom(h))
        r->bottom -= tabs_height(h, t) + 2 - 2;
    else
        r->top += tabs_height(h, t) + 2;
}

static void get_text(HWND h, TAB *t, int i, char *buf, int n)
{
    TABITEM *it = &t->items[i];
    buf[0] = 0;
    if (!CC_ISCALLBACK(it->text)) {
        if (it->text)
            lstrcpynA(buf, it->text, n);
        return;
    }
    /* there is no dedicated notification: ask the parent through TCN_GETDISPINFO-less owners */
}

static void draw_tab(HWND h, TAB *t, HDC dc, int i)
{
    RECT r;
    if (!item_screen_rect(h, t, i, &r))
        return;
    RECT client;
    GetClientRect(h, &client);
    if (r.right <= 0 || r.left >= client.right)
        return;
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    TABITEM *it = &t->items[i];
    BOOL sel = i == t->sel;
    COLORREF hi = GetSysColor(COLOR_3DHILIGHT), sh = GetSysColor(COLOR_3DSHADOW), dk = GetSysColor(COLOR_3DDKSHADOW);
    if (is_buttons(h)) {
        BOOL down = sel || (it->state & TCIS_BUTTONPRESSED);
        cc_fill_sys(dc, &r, COLOR_3DFACE);
        if (down)
            cc_draw_dither(dc, &(RECT){ r.left + 2, r.top + 2, r.right - 2, r.bottom - 2 }, GetSysColor(COLOR_3DFACE), hi);
        DrawEdge(dc, &r, down ? EDGE_SUNKEN : EDGE_RAISED, BF_RECT);
        if (down)
            OffsetRect(&r, 1, 1);
    } else {
        BOOL bottom = is_bottom(h);
        if (sel) {
            InflateRect(&r, 2, 0);
            if (bottom)
                r.bottom += 2, r.top -= 1;
            else
                r.top -= 2, r.bottom += 1;
        }
        RECT f = r;
        cc_fill_sys(dc, &f, COLOR_3DFACE);
        HPEN ph = CreatePen(PS_SOLID, 1, hi), ps = CreatePen(PS_SOLID, 1, sh), pd = CreatePen(PS_SOLID, 1, dk);
        HGDIOBJ op = SelectObject(dc, ph);
        if (!bottom) {
            /* left edge and top with clipped corners */
            MoveToEx(dc, r.left, r.bottom - 1, NULL);
            LineTo(dc, r.left, r.top + 2);
            LineTo(dc, r.left + 2, r.top);
            LineTo(dc, r.right - 2, r.top);
            SelectObject(dc, pd);
            MoveToEx(dc, r.right - 2, r.top + 1, NULL);
            LineTo(dc, r.right - 1, r.top + 2);
            LineTo(dc, r.right - 1, r.bottom);
            SelectObject(dc, ps);
            MoveToEx(dc, r.right - 2, r.top + 2, NULL);
            LineTo(dc, r.right - 2, r.bottom);
        } else {
            MoveToEx(dc, r.left, r.top, NULL);
            LineTo(dc, r.left, r.bottom - 2);
            SelectObject(dc, pd);
            LineTo(dc, r.left + 2, r.bottom);
            LineTo(dc, r.right - 2, r.bottom);
            LineTo(dc, r.right, r.bottom - 2);
            LineTo(dc, r.right, r.top - 1);
            SelectObject(dc, ps);
            MoveToEx(dc, r.left + 2, r.bottom - 1, NULL);
            LineTo(dc, r.right - 2, r.bottom - 1);
            LineTo(dc, r.right - 1, r.bottom - 2);
            LineTo(dc, r.right - 1, r.top - 1);
        }
        SelectObject(dc, op);
        DeleteObject(ph);
        DeleteObject(ps);
        DeleteObject(pd);
        if (sel && !bottom)
            OffsetRect(&r, 0, -1);
    }
    if (style & TCS_OWNERDRAWFIXED) {
        DRAWITEMSTRUCT di;
        memset(&di, 0, sizeof di);
        di.CtlType = ODT_TAB;
        di.CtlID = GetWindowLongA(h, GWL_ID);
        di.itemID = i;
        di.itemAction = ODA_DRAWENTIRE;
        di.itemState = sel ? ODS_SELECTED : 0;
        di.hwndItem = h;
        di.hDC = dc;
        di.rcItem = r;
        di.itemData = it->extra ? *(ULONG_PTR *)it->extra : 0;
        SendMessageA(t->notify, WM_DRAWITEM, di.CtlID, (LPARAM)&di);
        return;
    }
    RECT in = r;
    InflateRect(&in, -t->padx + (sel ? 2 : 0), 0);
    in.left = r.left + t->padx - (sel ? 0 : 0);
    in.right = r.right - t->padx + (sel ? 0 : 0);
    if (t->il && it->image >= 0) {
        int cx, cy;
        ImageList_GetIconSize(t->il, &cx, &cy);
        ImageList_Draw(t->il, it->image, dc, in.left, r.top + (r.bottom - r.top - cy) / 2, ILD_TRANSPARENT);
        in.left += cx + 3;
    }
    char text[260];
    get_text(h, t, i, text, sizeof text);
    SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
    UINT fmt = DT_SINGLELINE | DT_VCENTER | DT_CENTER;
    if (t->il && it->image >= 0)
        fmt = DT_SINGLELINE | DT_VCENTER | DT_LEFT;
    cc_draw_text(dc, text, &in, fmt, (GetWindowLongA(h, GWL_STYLE) & WS_DISABLED) != 0);
    if (sel && t->has_focus && !(style & TCS_FOCUSNEVER)) {
        RECT fr = r;
        InflateRect(&fr, -3, -3);
        SetTextColor(dc, RGB(0, 0, 0));
        SetBkColor(dc, RGB(255, 255, 255));
        DrawFocusRect(dc, &fr);
    }
}

static void tab_paint(HWND h, HDC dc, TAB *t)
{
    RECT rc;
    GetClientRect(h, &rc);
    HBRUSH bg = (HBRUSH)SendMessageA(t->notify, WM_CTLCOLORDLG, (WPARAM)dc, (LPARAM)h);
    FillRect(dc, &rc, bg ? bg : GetSysColorBrush(COLOR_3DFACE));
    HGDIOBJ of = SelectObject(dc, t->font ? t->font : cc_gui_font());
    SetBkMode(dc, TRANSPARENT);
    if (!is_buttons(h)) {
        RECT p;
        page_rect(h, t, &p);
        DrawEdge(dc, &p, EDGE_RAISED, BF_RECT | BF_SOFT);
    }
    for (int i = 0; i < t->n; i++)
        if (i != t->sel)
            draw_tab(h, t, dc, i);
    if (t->sel >= 0 && t->sel < t->n)
        draw_tab(h, t, dc, t->sel);
    SelectObject(dc, of);
}

static int hit(HWND h, TAB *t, POINT pt)
{
    RECT r;
    if (t->sel >= 0 && item_screen_rect(h, t, t->sel, &r)) {
        if (!is_buttons(h)) {
            InflateRect(&r, 2, 0);
            r.top -= 2;
        }
        if (PtInRect(&r, pt))
            return t->sel;
    }
    for (int i = 0; i < t->n; i++)
        if (item_screen_rect(h, t, i, &r) && PtInRect(&r, pt))
            return i;
    return -1;
}

static void ensure_visible(HWND h, TAB *t, int i)
{
    if ((GetWindowLongA(h, GWL_STYLE) & TCS_MULTILINE) || !t->updown || !IsWindowVisible(t->updown) || i < 0)
        return;
    RECT rc, ur;
    GetClientRect(h, &rc);
    GetWindowRect(t->updown, &ur);
    int avail = rc.right - (ur.right - ur.left) - 4;
    if (i < t->first)
        t->first = i;
    else
        while (t->first < i && t->items[i].rc.right - t->items[t->first].rc.left > avail)
            t->first++;
    SendMessageA(t->updown, UDM_SETPOS, 0, MAKELONG(t->first, 0));
}

static BOOL select_item(HWND h, TAB *t, int i, BOOL notify)
{
    if (i < 0 || i >= t->n || i == t->sel)
        return FALSE;
    if (notify) {
        NMHDR nm;
        if (cc_notify(h, t->notify, TCN_SELCHANGING, &nm))
            return FALSE;
    }
    t->sel = t->focus = i;
    ensure_visible(h, t, i);
    InvalidateRect(h, NULL, TRUE);
    if (notify) {
        NMHDR nm;
        cc_notify(h, t->notify, TCN_SELCHANGE, &nm);
    }
    return TRUE;
}

static void set_item(TAB *t, int i, const TCITEMA *ti, BOOL wide)
{
    TABITEM *it = &t->items[i];
    if (ti->mask & TCIF_TEXT) {
        if (wide)
            cc_setstr_w(&it->text, (const WCHAR *)ti->pszText);
        else
            cc_setstr(&it->text, ti->pszText);
    }
    if (ti->mask & TCIF_IMAGE)
        it->image = ti->iImage;
    if (ti->mask & TCIF_STATE)
        it->state = (it->state & ~ti->dwStateMask) | (ti->dwState & ti->dwStateMask);
    if (ti->mask & TCIF_PARAM) {
        if (t->cbextra <= (int)sizeof(LPARAM))
            memcpy(it->extra, &ti->lParam, t->cbextra);
        else
            memcpy(it->extra, &ti->lParam, t->cbextra);   /* the extra bytes follow the header */
    }
}

static LRESULT insert_item(HWND h, TAB *t, int at, const TCITEMA *ti, BOOL wide)
{
    if (!ti || at < 0)
        return -1;
    if (at > t->n)
        at = t->n;
    TABITEM *n = CC_REALLOC(t->items, (t->n + 1) * sizeof(TABITEM));
    if (!n)
        return -1;
    t->items = n;
    memmove(&t->items[at + 1], &t->items[at], (t->n - at) * sizeof(TABITEM));
    memset(&t->items[at], 0, sizeof(TABITEM));
    t->items[at].image = -1;
    t->items[at].extra = CC_ALLOC(CC_MAX(t->cbextra, (int)sizeof(LPARAM)));
    t->n++;
    set_item(t, at, ti, wide);
    if (t->sel >= at && t->n > 1)
        t->sel++;
    if (t->focus >= at && t->n > 1)
        t->focus++;
    if (t->sel < 0 && t->n == 1)
        t->sel = t->focus = 0;
    layout(h, t);
    InvalidateRect(h, NULL, TRUE);
    return at;
}

static BOOL get_item(TAB *t, int i, TCITEMA *ti, BOOL wide)
{
    if (i < 0 || i >= t->n || !ti)
        return FALSE;
    TABITEM *it = &t->items[i];
    if (ti->mask & TCIF_TEXT) {
        if (CC_ISCALLBACK(it->text))
            ti->pszText = wide ? (LPSTR)LPSTR_TEXTCALLBACKW : LPSTR_TEXTCALLBACKA;
        else if (ti->pszText && ti->cchTextMax > 0) {
            if (wide)
                cc_a2w(it->text ? it->text : "", (WCHAR *)ti->pszText, ti->cchTextMax);
            else
                lstrcpynA(ti->pszText, it->text ? it->text : "", ti->cchTextMax);
        }
    }
    if (ti->mask & TCIF_IMAGE)
        ti->iImage = it->image;
    if (ti->mask & TCIF_STATE)
        ti->dwState = it->state & ti->dwStateMask;
    if (ti->mask & TCIF_PARAM)
        memcpy(&ti->lParam, it->extra, t->cbextra);
    return TRUE;
}

static void delete_item(HWND h, TAB *t, int i)
{
    if (!CC_ISCALLBACK(t->items[i].text))
        CC_FREE(t->items[i].text);
    CC_FREE(t->items[i].extra);
    memmove(&t->items[i], &t->items[i + 1], (t->n - i - 1) * sizeof(TABITEM));
    t->n--;
    if (t->sel == i)
        t->sel = -1;
    else if (t->sel > i)
        t->sel--;
    if (t->focus >= t->n)
        t->focus = t->n - 1;
    if (t->first >= t->n)
        t->first = 0;
    layout(h, t);
    InvalidateRect(h, NULL, TRUE);
}

static LRESULT CALLBACK tab_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    TAB *t = CC_GETSTATE(h);
    if (!t && msg != WM_NCCREATE)
        return DefWindowProcA(h, msg, wp, lp);
    switch (msg) {
    case WM_NCCREATE:
        t = CC_ALLOC(sizeof *t);
        if (!t)
            return FALSE;
        t->sel = t->focus = -1;
        t->cbextra = sizeof(LPARAM);
        t->padx = 6;
        t->pady = 3;
        t->notify = ((CREATESTRUCTA *)lp)->hwndParent;
        CC_SETSTATE(h, t);
        break;
    case WM_CREATE:
        t->unicode_parent = cc_parent_unicode(h, t->notify);
        if (GetWindowLongA(h, GWL_STYLE) & TCS_TOOLTIPS) {
            t->tooltips = CreateWindowExA(WS_EX_TOPMOST, TOOLTIPS_CLASSA, NULL, WS_POPUP, 0, 0, 0, 0, h, NULL,
                                          cc_inst, NULL);
        }
        layout(h, t);
        return 0;
    case WM_NCDESTROY:
        for (int i = 0; i < t->n; i++) {
            if (!CC_ISCALLBACK(t->items[i].text))
                CC_FREE(t->items[i].text);
            CC_FREE(t->items[i].extra);
        }
        CC_FREE(t->items);
        if (t->tooltips)
            DestroyWindow(t->tooltips);
        CC_FREE(t);
        CC_SETSTATE(h, 0);
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
    case WM_PRINTCLIENT: {
        PAINTSTRUCT ps;
        HDC dc = wp ? (HDC)wp : BeginPaint(h, &ps);
        tab_paint(h, dc, t);
        if (!wp)
            EndPaint(h, &ps);
        return 0;
    }
    case WM_SIZE:
        layout(h, t);
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_SETFONT:
        t->font = (HFONT)wp;
        layout(h, t);
        if (LOWORD(lp))
            InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_GETFONT:
        return (LRESULT)t->font;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        t->has_focus = msg == WM_SETFOCUS;
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_ENABLE:
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTARROWS | DLGC_WANTCHARS;
    case WM_HSCROLL:
        if ((HWND)lp == t->updown && LOWORD(wp) == SB_THUMBPOSITION) {
            t->first = HIWORD(wp);
            if (t->first < 0 || t->first >= t->n)
                t->first = 0;
            InvalidateRect(h, NULL, TRUE);
        }
        return 0;
    case WM_LBUTTONDOWN: {
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        int i = hit(h, t, pt);
        DWORD style = GetWindowLongA(h, GWL_STYLE);
        if ((style & TCS_FOCUSONBUTTONDOWN) || !is_buttons(h))
            if (!(style & TCS_FOCUSNEVER))
                SetFocus(h);
        if (i >= 0) {
            NMHDR nm;
            cc_notify(h, t->notify, NM_CLICK, &nm);
            select_item(h, t, i, TRUE);
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        NMHDR nm;
        cc_notify(h, t->notify, NM_RCLICK, &nm);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (t->tooltips) {
            MSG m = { h, msg, wp, lp };
            SendMessageA(t->tooltips, TTM_RELAYEVENT, 0, (LPARAM)&m);
        }
        return 0;
    case WM_KEYDOWN: {
        NMTCKEYDOWN kd;
        kd.wVKey = (WORD)wp;
        kd.flags = (UINT)lp;
        cc_notify(h, t->notify, TCN_KEYDOWN, &kd.hdr);
        int cur = t->sel >= 0 ? t->sel : 0;
        if (wp == VK_LEFT || wp == VK_UP)
            select_item(h, t, cur - 1, TRUE);
        else if (wp == VK_RIGHT || wp == VK_DOWN)
            select_item(h, t, cur + 1, TRUE);
        else if (wp == VK_HOME)
            select_item(h, t, 0, TRUE);
        else if (wp == VK_END)
            select_item(h, t, t->n - 1, TRUE);
        return 0;
    }
    case TCM_GETITEMCOUNT:
        return t->n;
    case TCM_INSERTITEMA:
        return insert_item(h, t, (int)wp, (const TCITEMA *)lp, FALSE);
    case TCM_INSERTITEMW:
        return insert_item(h, t, (int)wp, (const TCITEMA *)lp, TRUE);
    case TCM_GETITEMA:
        return get_item(t, (int)wp, (TCITEMA *)lp, FALSE);
    case TCM_GETITEMW:
        return get_item(t, (int)wp, (TCITEMA *)lp, TRUE);
    case TCM_SETITEMA:
    case TCM_SETITEMW:
        if ((int)wp < 0 || (int)wp >= t->n || !lp)
            return FALSE;
        set_item(t, (int)wp, (const TCITEMA *)lp, msg == TCM_SETITEMW);
        layout(h, t);
        InvalidateRect(h, NULL, TRUE);
        return TRUE;
    case TCM_DELETEITEM:
        if ((int)wp < 0 || (int)wp >= t->n)
            return FALSE;
        delete_item(h, t, (int)wp);
        return TRUE;
    case TCM_DELETEALLITEMS:
        while (t->n)
            delete_item(h, t, t->n - 1);
        t->sel = t->focus = -1;
        return TRUE;
    case TCM_GETCURSEL:
        return t->sel;
    case TCM_SETCURSEL: {
        int o = t->sel;
        if ((int)wp < 0 || (int)wp >= t->n)
            return -1;
        t->sel = t->focus = (int)wp;
        ensure_visible(h, t, t->sel);
        InvalidateRect(h, NULL, TRUE);
        return o;
    }
    case TCM_GETCURFOCUS:
        return t->focus;
    case TCM_SETCURFOCUS:
        if (is_buttons(h)) {
            t->focus = (int)wp;
            InvalidateRect(h, NULL, TRUE);
        } else
            select_item(h, t, (int)wp, TRUE);
        return 0;
    case TCM_GETITEMRECT: {
        RECT *r = (RECT *)lp;
        if (!r)
            return FALSE;
        return item_screen_rect(h, t, (int)wp, r);
    }
    case TCM_HITTEST: {
        TCHITTESTINFO *hi = (TCHITTESTINFO *)lp;
        if (!hi)
            return -1;
        int i = hit(h, t, hi->pt);
        hi->flags = i < 0 ? TCHT_NOWHERE : TCHT_ONITEM;
        return i;
    }
    case TCM_ADJUSTRECT: {
        RECT *r = (RECT *)lp;
        if (!r)
            return 0;
        int th = is_buttons(h) ? tabs_height(h, t) + 3 : tabs_height(h, t) + 2;
        if (wp) {
            /* display rectangle -> window rectangle */
            if (is_bottom(h))
                r->bottom += th;
            else
                r->top -= th;
            InflateRect(r, is_buttons(h) ? 0 : 4, is_buttons(h) ? 0 : 0);
            if (!is_buttons(h)) {
                r->bottom += 4;
                if (is_bottom(h))
                    r->top -= 4;
            }
        } else {
            if (is_bottom(h))
                r->bottom -= th;
            else
                r->top += th;
            if (!is_buttons(h)) {
                InflateRect(r, -4, 0);
                r->bottom -= 4;
                if (is_bottom(h))
                    r->top += 4;
                else
                    r->top += 2;
            }
        }
        return 0;
    }
    case TCM_SETIMAGELIST: {
        HIMAGELIST o = t->il;
        t->il = (HIMAGELIST)lp;
        layout(h, t);
        InvalidateRect(h, NULL, TRUE);
        return (LRESULT)o;
    }
    case TCM_GETIMAGELIST:
        return (LRESULT)t->il;
    case TCM_REMOVEIMAGE:
        if (t->il) {
            ImageList_Remove(t->il, (int)wp);
            for (int i = 0; i < t->n; i++)
                if (t->items[i].image == (int)wp)
                    t->items[i].image = -1;
                else if (t->items[i].image > (int)wp)
                    t->items[i].image--;
            InvalidateRect(h, NULL, TRUE);
        }
        return 0;
    case TCM_SETITEMSIZE: {
        LRESULT o = MAKELONG(t->fixed_w, t->tab_h);
        t->fixed_w = (short)LOWORD(lp);
        t->fixed_h = (short)HIWORD(lp);
        layout(h, t);
        InvalidateRect(h, NULL, TRUE);
        return o;
    }
    case TCM_SETPADDING:
        t->padx = (short)LOWORD(lp);
        t->pady = (short)HIWORD(lp);
        layout(h, t);
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case TCM_GETROWCOUNT:
        return t->rows;
    case TCM_SETITEMEXTRA:
        if (t->n || (int)wp < 0)
            return FALSE;
        t->cbextra = (int)wp;
        return TRUE;
    case TCM_GETTOOLTIPS:
        return (LRESULT)t->tooltips;
    case TCM_SETTOOLTIPS:
        t->tooltips = (HWND)wp;
        return 0;
    case TCM_DESELECTALL:
        for (int i = 0; i < t->n; i++)
            if (!wp || i != t->sel)
                t->items[i].state &= ~TCIS_BUTTONPRESSED;
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case CCM_SETUNICODEFORMAT: {
        BOOL o = t->unicode_parent;
        t->unicode_parent = wp != 0;
        return o;
    }
    case CCM_GETUNICODEFORMAT:
        return t->unicode_parent;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

void tab_register(void) { cc_register(WC_TABCONTROLA, tab_proc, CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW, NULL, NULL, 0); }
