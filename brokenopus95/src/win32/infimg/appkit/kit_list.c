/* Application kit: KitList, a list view drawn with GDI. Large icons,
 * list and details views; column headers that resize and report clicks;
 * click / Ctrl / Shift selection and a rubber band; keyboard navigation
 * and type-ahead; scroll bars and the mouse wheel; in-place label editing;
 * drag detection. Events reach the parent as WM_NOTIFY (kl_notify). */
#include "kit.h"


typedef struct {
    char *title;
    int width;
    BOOL right;
} kcol;

typedef struct {
    kl_item *items;
    int n, cap;
    int view;
    kcol cols[KL_MAXCOL];
    int ncol;
    int focus, anchor, drop;
    int sx, sy;                 /* scroll offsets in pixels */
    kl_drawicon drawicon;
    BOOL has_focus;
    int listcolw;
    /* mouse state */
    BOOL down, rubber, dragsent, hdrsize;
    POINT downpt;
    int downitem, hdrcol, hdrw0;
    RECT rub;
    BYTE *rubsel0;
    HWND edit;
    int edititem;
    char *empty;
    char typebuf[32];
    DWORD typetime;
} klist;

#define ROWH 17
#define HDRH 19
#define CELLW 76
#define CELLH 72

static klist *kl(HWND h) { return (klist *)GetWindowLongA(h, 0); }

static void notify(HWND h, int code, int item, int col, UINT key, const char *text)
{
    kl_notify nm;
    memset(&nm, 0, sizeof nm);
    nm.hdr.hwndFrom = h;
    nm.hdr.idFrom = GetWindowLongA(h, GWL_ID);
    nm.hdr.code = code;
    nm.item = item;
    nm.col = col;
    nm.key = key;
    nm.text = text;
    GetCursorPos(&nm.pt);
    SendMessageA(GetParent(h), WM_NOTIFY, nm.hdr.idFrom, (LPARAM)&nm);
}

static int text_width(HWND h, const char *t)
{
    HDC dc = GetDC(h);
    HGDIOBJ of = SelectObject(dc, kit_font);
    SIZE sz = { 0, 0 };
    GetTextExtentPoint32A(dc, t, lstrlenA(t), &sz);
    SelectObject(dc, of);
    ReleaseDC(h, dc);
    return sz.cx;
}

static void client(HWND h, RECT *r) { GetClientRect(h, r); }

static int rows_per_col(HWND h, klist *l)
{
    RECT r;
    client(h, &r);
    int n = r.bottom / ROWH;
    return n < 1 ? 1 : n;
}

static int cols_per_row(HWND h, klist *l)
{
    RECT r;
    client(h, &r);
    int n = r.right / CELLW;
    return n < 1 ? 1 : n;
}

static void compute_listcolw(HWND h, klist *l)
{
    int w = 60;
    HDC dc = GetDC(h);
    HGDIOBJ of = SelectObject(dc, kit_font);
    for (int i = 0; i < l->n; i++) {
        SIZE sz;
        GetTextExtentPoint32A(dc, l->items[i].text[0], lstrlenA(l->items[i].text[0]), &sz);
        if (sz.cx > w)
            w = sz.cx;
    }
    SelectObject(dc, of);
    ReleaseDC(h, dc);
    w += 16 + 12;
    l->listcolw = w > 260 ? 260 : w;
}

static int total_col_width(klist *l)
{
    int w = 0;
    for (int i = 0; i < l->ncol; i++)
        w += l->cols[i].width;
    return w;
}

/* item rectangle in client coordinates */
static void item_rect(HWND h, klist *l, int i, RECT *r)
{
    switch (l->view) {
    case KL_DETAILS:
        r->left = -l->sx;
        r->right = r->left + (total_col_width(l) > 0 ? total_col_width(l) : 200);
        r->top = HDRH + i * ROWH - l->sy;
        r->bottom = r->top + ROWH;
        break;
    case KL_ICON: {
        int cpr = cols_per_row(h, l);
        r->left = (i % cpr) * CELLW - l->sx;
        r->top = (i / cpr) * CELLH - l->sy + 2;
        r->right = r->left + CELLW;
        r->bottom = r->top + CELLH;
        break;
    }
    default: {
        int rpc = rows_per_col(h, l);
        r->left = (i / rpc) * l->listcolw - l->sx;
        r->top = (i % rpc) * ROWH - l->sy;
        r->right = r->left + l->listcolw;
        r->bottom = r->top + ROWH;
        break;
    }
    }
}

/* the part that counts as "on the item" (icon + label, not the empty row) */
static void item_hot_rect(HWND h, klist *l, int i, RECT *r)
{
    item_rect(h, l, i, r);
    if (l->view == KL_LIST || l->view == KL_SMALLICON) {
        int tw = text_width(h, l->items[i].text[0]);
        int w = 20 + tw + 6;
        int maxw = l->view == KL_DETAILS ? (l->ncol ? l->cols[0].width : 200) : l->listcolw;
        if (w > maxw)
            w = maxw;
        r->right = r->left + w;
    } else {
        r->left += 4;
        r->right -= 4;
    }
}

static void content_size(HWND h, klist *l, int *w, int *hh)
{
    RECT r;
    client(h, &r);
    switch (l->view) {
    case KL_DETAILS:
        *w = total_col_width(l);
        *hh = HDRH + l->n * ROWH;
        break;
    case KL_ICON: {
        int cpr = cols_per_row(h, l);
        *w = cpr * CELLW;
        *hh = ((l->n + cpr - 1) / cpr) * CELLH + 4;
        break;
    }
    default: {
        int rpc = rows_per_col(h, l);
        *w = ((l->n + rpc - 1) / rpc) * l->listcolw;
        *hh = r.bottom;
        break;
    }
    }
}

static void update_scroll(HWND h, klist *l)
{
    RECT r;
    client(h, &r);
    int cw, ch;
    content_size(h, l, &cw, &ch);
    int maxx = cw - r.right, maxy = ch - r.bottom;
    if (maxx < 0) maxx = 0;
    if (maxy < 0) maxy = 0;
    if (l->sx > maxx) l->sx = maxx;
    if (l->sy > maxy) l->sy = maxy;
    if (l->sx < 0) l->sx = 0;
    if (l->sy < 0) l->sy = 0;
    SCROLLINFO si;
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SIF_ALL | SIF_DISABLENOSCROLL;
    si.nMin = 0;
    si.nMax = ch > 0 ? ch - 1 : 0;
    si.nPage = r.bottom;
    si.nPos = l->sy;
    BOOL needv = l->view != KL_LIST && l->view != KL_SMALLICON && ch > r.bottom;
    BOOL needh = cw > r.right;
    ShowScrollBar(h, SB_VERT, needv);
    ShowScrollBar(h, SB_HORZ, needh);
    if (needv)
        SetScrollInfo(h, SB_VERT, &si, TRUE);
    si.nMax = cw > 0 ? cw - 1 : 0;
    si.nPage = r.right;
    si.nPos = l->sx;
    if (needh)
        SetScrollInfo(h, SB_HORZ, &si, TRUE);
}

static void relayout(HWND h, klist *l)
{
    if (l->view == KL_LIST || l->view == KL_SMALLICON)
        compute_listcolw(h, l);
    update_scroll(h, l);
    InvalidateRect(h, NULL, FALSE);
}

void kitlist_ensure_visible(HWND h, int i)
{
    klist *l = kl(h);
    if (!l || i < 0 || i >= l->n)
        return;
    RECT r, c;
    client(h, &c);
    item_rect(h, l, i, &r);
    int top = l->view == KL_DETAILS ? HDRH : 0;
    if (r.top < top)
        l->sy -= top - r.top;
    else if (r.bottom > c.bottom)
        l->sy += r.bottom - c.bottom;
    if (l->view != KL_DETAILS) {
        if (r.left < 0)
            l->sx += r.left;
        else if (r.right > c.right)
            l->sx += r.right - c.right;
    }
    update_scroll(h, l);
    InvalidateRect(h, NULL, FALSE);
}

int kitlist_hit(HWND h, int x, int y)
{
    klist *l = kl(h);
    if (!l)
        return -1;
    if (l->view == KL_DETAILS && y < HDRH)
        return -1;
    /* the grid tells which cell; then check the item's own hot area */
    int i;
    if (l->view == KL_DETAILS)
        i = (y + l->sy - HDRH) >= 0 ? (y + l->sy - HDRH) / ROWH : -1;
    else if (l->view == KL_ICON) {
        int cpr = cols_per_row(h, l), cx = (x + l->sx) / CELLW, cy = (y + l->sy - 2) / CELLH;
        i = (x + l->sx < 0 || y + l->sy < 2 || cx >= cpr) ? -1 : cy * cpr + cx;
    } else {
        int rpc = rows_per_col(h, l);
        int cx = (x + l->sx) / (l->listcolw ? l->listcolw : 1), cy = (y + l->sy) / ROWH;
        i = (x + l->sx < 0 || y + l->sy < 0 || cy >= rpc) ? -1 : cx * rpc + cy;
    }
    if (i < 0 || i >= l->n)
        return -1;
    RECT r;
    item_hot_rect(h, l, i, &r);
    if (x >= r.left && x < r.right && y >= r.top && y < r.bottom)
        return i;
    return -1;
}

/* ------------------------------------------------------------------ painting */
static void draw_item(HWND h, klist *l, HDC dc, int i, const RECT *cr)
{
    kl_item *it = &l->items[i];
    RECT r;
    item_rect(h, l, i, &r);
    if (r.bottom < cr->top || r.top > cr->bottom || r.right < cr->left || r.left > cr->right)
        return;
    BOOL sel = it->sel || i == l->drop;
    BOOL active = l->has_focus || i == l->drop;
    COLORREF selbg = active ? GetSysColor(COLOR_HIGHLIGHT) : GetSysColor(COLOR_BTNFACE);
    COLORREF seltx = active ? GetSysColor(COLOR_HIGHLIGHTTEXT) : GetSysColor(COLOR_WINDOWTEXT);
    SetBkMode(dc, TRANSPARENT);
    if (l->view == KL_ICON) {
        int ix = r.left + (CELLW - 32) / 2, iy = r.top + 2;
        if (l->drawicon)
            l->drawicon(h, dc, ix, iy, 32, it);
        else
            kit_draw_icon(dc, ix, iy, 32, it->icon);
        if (it->cut || (sel && active)) {
            /* dim the icon of a cut or selected item with a checker of the highlight colour */
            HBRUSH br = CreateSolidBrush(it->cut ? GetSysColor(COLOR_WINDOW) : selbg);
            for (int yy = iy; yy < iy + 32; yy++)
                for (int xx = ix + ((yy - iy) & 1); xx < ix + 32; xx += 2) {
                    COLORREF c = GetPixel(dc, xx, yy);
                    if (c != GetSysColor(COLOR_WINDOW))
                        SetPixel(dc, xx, yy, it->cut ? GetSysColor(COLOR_WINDOW) : selbg);
                }
            DeleteObject(br);
        }
        RECT tr = { r.left + 2, r.top + 38, r.right - 2, r.top + 38 + 30 };
        RECT calc = tr;
        DrawTextA(dc, it->text[0], -1, &calc, DT_CALCRECT | DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
        int tw = calc.right - calc.left;
        if (tw > tr.right - tr.left)
            tw = tr.right - tr.left;
        int th = calc.bottom - calc.top > 28 ? 28 : calc.bottom - calc.top;
        RECT box = { r.left + (CELLW - tw) / 2 - 2, tr.top, r.left + (CELLW + tw) / 2 + 2, tr.top + th };
        if (sel) {
            kit_fill(dc, &box, selbg);
            SetTextColor(dc, seltx);
        } else
            SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
        RECT tr2 = { box.left + 2, box.top, box.right - 2, box.bottom };
        DrawTextA(dc, it->text[0], -1, &tr2, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_END_ELLIPSIS | DT_EDITCONTROL);
        if (i == l->focus && l->has_focus)
            DrawFocusRect(dc, &box);
        return;
    }
    /* small-icon rows */
    int iconx = r.left + 2, icony = r.top + (ROWH - 16) / 2;
    if (l->drawicon)
        l->drawicon(h, dc, iconx, icony, 16, it);
    else
        kit_draw_icon(dc, iconx, icony, 16, it->icon);
    int c0w = l->view == KL_DETAILS ? (l->ncol ? l->cols[0].width : 200) : l->listcolw;
    RECT tr = { r.left + 20, r.top, r.left + c0w - 4, r.bottom };
    int tw = text_width(h, it->text[0]) + 4;
    if (tw > tr.right - tr.left)
        tw = tr.right - tr.left;
    RECT box = { tr.left - 1, r.top + 1, tr.left + tw, r.bottom - 1 };
    if (sel) {
        kit_fill(dc, &box, selbg);
        SetTextColor(dc, seltx);
    } else
        SetTextColor(dc, it->cut ? GetSysColor(COLOR_GRAYTEXT) : GetSysColor(COLOR_WINDOWTEXT));
    RECT t0 = { tr.left + 1, tr.top, tr.right, tr.bottom };
    DrawTextA(dc, it->text[0], -1, &t0, DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    if (i == l->focus && l->has_focus)
        DrawFocusRect(dc, &box);
    if (l->view == KL_DETAILS) {
        int x = r.left + c0w;
        SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
        for (int c = 1; c < l->ncol; c++) {
            RECT cr2 = { x + 6, r.top, x + l->cols[c].width - 6, r.bottom };
            if (it->text[c])
                DrawTextA(dc, it->text[c], -1, &cr2,
                          DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS |
                              (l->cols[c].right ? DT_RIGHT : DT_LEFT));
            x += l->cols[c].width;
        }
    }
}

static void paint(HWND h, klist *l)
{
    PAINTSTRUCT ps;
    HDC wdc = BeginPaint(h, &ps);
    RECT cr;
    client(h, &cr);
    HDC dc = CreateCompatibleDC(wdc);
    HBITMAP bm = CreateCompatibleBitmap(wdc, cr.right > 0 ? cr.right : 1, cr.bottom > 0 ? cr.bottom : 1);
    HGDIOBJ ob = SelectObject(dc, bm);
    FillRect(dc, &cr, GetSysColorBrush(COLOR_WINDOW));
    HGDIOBJ of = SelectObject(dc, kit_font);
    for (int i = 0; i < l->n; i++)
        draw_item(h, l, dc, i, &cr);
    if (!l->n && l->empty) {
        RECT er = { 0, (l->view == KL_DETAILS ? HDRH : 0) + 12, cr.right, cr.bottom };
        SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
        SetBkMode(dc, TRANSPARENT);
        DrawTextA(dc, l->empty, -1, &er, DT_CENTER | DT_NOPREFIX | DT_WORDBREAK);
    }
    if (l->view == KL_DETAILS) {
        int x = -l->sx;
        for (int c = 0; c < l->ncol; c++) {
            RECT hr = { x, 0, x + l->cols[c].width, HDRH };
            FillRect(dc, &hr, GetSysColorBrush(COLOR_BTNFACE));
            DrawEdge(dc, &hr, EDGE_RAISED, BF_RECT);
            RECT tr = { hr.left + 6, 0, hr.right - 6, HDRH };
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
            DrawTextA(dc, l->cols[c].title, -1, &tr,
                      DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | (l->cols[c].right ? DT_RIGHT : DT_LEFT));
            x += l->cols[c].width;
        }
        if (x < cr.right) {
            RECT hr = { x, 0, cr.right, HDRH };
            FillRect(dc, &hr, GetSysColorBrush(COLOR_BTNFACE));
            DrawEdge(dc, &hr, EDGE_RAISED, BF_RECT);
        }
    }
    if (l->rubber) {
        RECT rr = l->rub;
        if (rr.left > rr.right) { int t = rr.left; rr.left = rr.right; rr.right = t; }
        if (rr.top > rr.bottom) { int t = rr.top; rr.top = rr.bottom; rr.bottom = t; }
        OffsetRect(&rr, -l->sx, -l->sy);
        DrawFocusRect(dc, &rr);
    }
    SelectObject(dc, of);
    BitBlt(wdc, 0, 0, cr.right, cr.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, ob);
    DeleteObject(bm);
    DeleteDC(dc);
    EndPaint(h, &ps);
}

/* ------------------------------------------------------------------ selection */
static void select_only(HWND h, klist *l, int i)
{
    for (int k = 0; k < l->n; k++)
        l->items[k].sel = k == i;
}

static void set_focus_item(HWND h, klist *l, int i, BOOL shift, BOOL ctrl)
{
    if (i < 0 || i >= l->n)
        return;
    if (shift) {
        int a = l->anchor < 0 ? 0 : l->anchor;
        int lo = a < i ? a : i, hi = a < i ? i : a;
        for (int k = 0; k < l->n; k++)
            if (!ctrl)
                l->items[k].sel = k >= lo && k <= hi;
            else if (k >= lo && k <= hi)
                l->items[k].sel = 1;
    } else if (!ctrl) {
        select_only(h, l, i);
        l->anchor = i;
    }
    l->focus = i;
    kitlist_ensure_visible(h, i);
    InvalidateRect(h, NULL, FALSE);
    notify(h, KLN_SELCHANGE, i, 0, 0, NULL);
}

/* ------------------------------------------------------------------ label editing */
static void end_edit(HWND h, klist *l, BOOL commit)
{
    if (!l->edit)
        return;
    HWND e = l->edit;
    l->edit = NULL;
    char t[MAX_PATH];
    t[0] = 0;
    GetWindowTextA(e, t, sizeof t);
    DestroyWindow(e);
    notify(h, KLN_ENDEDIT, l->edititem, 0, 0, commit ? t : NULL);
    SetFocus(h);
}

void kitlist_edit_label(HWND h, int i)
{
    klist *l = kl(h);
    if (!l || i < 0 || i >= l->n)
        return;
    end_edit(h, l, FALSE);
    kitlist_ensure_visible(h, i);
    RECT r;
    item_rect(h, l, i, &r);
    if (l->view == KL_ICON) {
        r.left += 2;
        r.right -= 2;
        r.top += 36;
        r.bottom = r.top + 20;
    } else {
        r.left += 18;
        int c0w = l->view == KL_DETAILS ? (l->ncol ? l->cols[0].width : 200) : l->listcolw;
        r.right = r.left + c0w - 20;
        if (r.right - r.left < 120)
            r.right = r.left + 120;
        r.bottom = r.top + ROWH + 3;
    }
    l->edititem = i;
    l->edit = CreateWindowExA(0, kit_edit_class(), l->items[i].text[0], WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL,
                              r.left, r.top, r.right - r.left, r.bottom - r.top, h, (HMENU)0x7777, kit_inst, NULL);
    SendMessageA(l->edit, WM_SETFONT, (WPARAM)kit_font, 0);
    kit_edit_keys(l->edit);
    SetFocus(l->edit);
    /* select the name without its extension */
    const char *t = l->items[i].text[0];
    int len = lstrlenA(t), dot = len;
    for (int k = len - 1; k > 0; k--)
        if (t[k] == '.') {
            dot = k;
            break;
        }
    SendMessageA(l->edit, EM_SETSEL, 0, dot);
}

/* ------------------------------------------------------------------ window procedure */
static void scroll_to(HWND h, klist *l, int bar, int pos)
{
    if (bar == SB_VERT)
        l->sy = pos;
    else
        l->sx = pos;
    update_scroll(h, l);
    InvalidateRect(h, NULL, FALSE);
}

static void on_scroll(HWND h, klist *l, int bar, WPARAM w)
{
    SCROLLINFO si;
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SIF_ALL;
    GetScrollInfo(h, bar, &si);
    int pos = bar == SB_VERT ? l->sy : l->sx;
    int line = bar == SB_VERT ? (l->view == KL_ICON ? CELLH / 2 : ROWH) : (l->view == KL_DETAILS ? 20 : l->listcolw);
    switch (LOWORD(w)) {
    case SB_LINEUP: pos -= line; break;
    case SB_LINEDOWN: pos += line; break;
    case SB_PAGEUP: pos -= (int)si.nPage; break;
    case SB_PAGEDOWN: pos += (int)si.nPage; break;
    case SB_THUMBTRACK:
    case SB_THUMBPOSITION: pos = si.nTrackPos ? si.nTrackPos : (short)HIWORD(w); break;
    case SB_TOP: pos = 0; break;
    case SB_BOTTOM: pos = si.nMax; break;
    default: return;
    }
    scroll_to(h, l, bar, pos);
}

static void rubber_update(HWND h, klist *l, BOOL ctrl)
{
    RECT rr = l->rub;
    if (rr.left > rr.right) { int t = rr.left; rr.left = rr.right; rr.right = t; }
    if (rr.top > rr.bottom) { int t = rr.top; rr.top = rr.bottom; rr.bottom = t; }
    OffsetRect(&rr, -l->sx, -l->sy);
    for (int i = 0; i < l->n; i++) {
        RECT ir, x;
        item_hot_rect(h, l, i, &ir);
        BOOL in = IntersectRect(&x, &ir, &rr);
        BYTE base = (ctrl && l->rubsel0) ? l->rubsel0[i] : 0;
        l->items[i].sel = in ? (BYTE)(ctrl ? !base : 1) : base;
    }
    InvalidateRect(h, NULL, FALSE);
}

static LRESULT CALLBACK kitlist_proc(HWND h, UINT m, WPARAM w, LPARAM lp)
{
    klist *l = kl(h);
    switch (m) {
    case WM_NCCREATE:
        l = kit_alloc(sizeof *l);
        l->focus = -1;
        l->anchor = -1;
        l->drop = -1;
        l->view = KL_DETAILS;
        l->listcolw = 120;
        SetWindowLongA(h, 0, (LONG)l);
        break;
    case WM_NCDESTROY:
        if (l) {
            kitlist_clear(h);
            for (int c = 0; c < l->ncol; c++)
                kit_free(l->cols[c].title);
            kit_free(l->items);
            kit_free(l->empty);
            kit_free(l);
            SetWindowLongA(h, 0, 0);
        }
        break;
    case WM_SIZE:
        relayout(h, l);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        paint(h, l);
        return 0;
    case WM_SETFOCUS:
        l->has_focus = TRUE;
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_KILLFOCUS:
        l->has_focus = FALSE;
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTARROWS | DLGC_WANTCHARS;
    case WM_VSCROLL:
        on_scroll(h, l, SB_VERT, w);
        return 0;
    case WM_HSCROLL:
        on_scroll(h, l, SB_HORZ, w);
        return 0;
    case WM_MOUSEWHEEL: {
        int d = -(short)HIWORD(w) / WHEEL_DELTA;
        if (l->view == KL_LIST || l->view == KL_SMALLICON)
            scroll_to(h, l, SB_HORZ, l->sx + d * l->listcolw);
        else
            scroll_to(h, l, SB_VERT, l->sy + d * 3 * ROWH);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(w) == 0x7777) {
            if (HIWORD(w) == KITEN_RETURN)
                end_edit(h, l, TRUE);
            else if (HIWORD(w) == KITEN_ESCAPE)
                end_edit(h, l, FALSE);
            else if (HIWORD(w) == EN_KILLFOCUS && l->edit)
                end_edit(h, l, TRUE);
        }
        return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN: {
        end_edit(h, l, TRUE);
        SetFocus(h);
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        BOOL ctrl = (w & MK_CONTROL) != 0, shift = (w & MK_SHIFT) != 0;
        if (l->view == KL_DETAILS && y < HDRH) {
            if (m == WM_RBUTTONDOWN)
                return 0;
            int cx = -l->sx;
            for (int c = 0; c < l->ncol; c++) {
                cx += l->cols[c].width;
                if (x >= cx - 4 && x <= cx + 4) {
                    l->hdrsize = TRUE;
                    l->hdrcol = c;
                    l->hdrw0 = l->cols[c].width;
                    l->downpt.x = x;
                    SetCapture(h);
                    return 0;
                }
            }
            cx = -l->sx;
            for (int c = 0; c < l->ncol; c++) {
                if (x >= cx && x < cx + l->cols[c].width) {
                    notify(h, KLN_COLUMNCLICK, -1, c, 0, NULL);
                    break;
                }
                cx += l->cols[c].width;
            }
            return 0;
        }
        int i = kitlist_hit(h, x, y);
        if (m == WM_RBUTTONDOWN) {
            if (i >= 0 && !l->items[i].sel)
                set_focus_item(h, l, i, FALSE, FALSE);
            else if (i >= 0)
                l->focus = i;
            return 0;
        }
        if (i >= 0) {
            if (ctrl && !shift) {
                l->items[i].sel = !l->items[i].sel;
                l->anchor = i;
                l->focus = i;
                InvalidateRect(h, NULL, FALSE);
                notify(h, KLN_SELCHANGE, i, 0, 0, NULL);
            } else if (shift)
                set_focus_item(h, l, i, TRUE, ctrl);
            else if (!l->items[i].sel)
                set_focus_item(h, l, i, FALSE, FALSE);
            else
                l->focus = i;
            l->down = TRUE;
            l->dragsent = FALSE;
            l->downitem = i;
            l->downpt.x = x;
            l->downpt.y = y;
            SetCapture(h);
        } else {
            if (!ctrl) {
                BOOL any = FALSE;
                for (int k = 0; k < l->n; k++) {
                    any |= l->items[k].sel;
                    l->items[k].sel = 0;
                }
                if (any)
                    notify(h, KLN_SELCHANGE, -1, 0, 0, NULL);
            }
            l->rubber = TRUE;
            kit_free(l->rubsel0);
            l->rubsel0 = kit_alloc(l->n + 1);
            for (int k = 0; k < l->n; k++)
                l->rubsel0[k] = l->items[k].sel;
            l->rub.left = l->rub.right = x + l->sx;
            l->rub.top = l->rub.bottom = y + l->sy;
            SetCapture(h);
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        if (l->hdrsize) {
            int nw = l->hdrw0 + x - l->downpt.x;
            l->cols[l->hdrcol].width = nw < 20 ? 20 : nw;
            update_scroll(h, l);
            InvalidateRect(h, NULL, FALSE);
            return 0;
        }
        if (l->rubber) {
            l->rub.right = x + l->sx;
            l->rub.bottom = y + l->sy;
            RECT c;
            client(h, &c);
            if (y > c.bottom)
                scroll_to(h, l, SB_VERT, l->sy + ROWH);
            else if (y < 0)
                scroll_to(h, l, SB_VERT, l->sy - ROWH);
            rubber_update(h, l, (w & MK_CONTROL) != 0);
            return 0;
        }
        if (l->down && !l->dragsent) {
            int dx = x - l->downpt.x, dy = y - l->downpt.y;
            if (dx * dx + dy * dy > 16) {
                l->dragsent = TRUE;
                l->down = FALSE;
                ReleaseCapture();
                notify(h, KLN_BEGINDRAG, l->downitem, 0, 0, NULL);
            }
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (l->hdrsize) {
            l->hdrsize = FALSE;
            ReleaseCapture();
            return 0;
        }
        if (l->rubber) {
            l->rubber = FALSE;
            ReleaseCapture();
            InvalidateRect(h, NULL, FALSE);
            notify(h, KLN_SELCHANGE, -1, 0, 0, NULL);
            return 0;
        }
        if (l->down) {
            l->down = FALSE;
            ReleaseCapture();
            int i = kitlist_hit(h, (short)LOWORD(lp), (short)HIWORD(lp));
            if (i >= 0 && i == l->downitem && !(w & (MK_CONTROL | MK_SHIFT))) {
                int prev = 0;
                for (int k = 0; k < l->n; k++)
                    prev += l->items[k].sel;
                if (prev > 1)
                    set_focus_item(h, l, i, FALSE, FALSE);
            }
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        int i = kitlist_hit(h, (short)LOWORD(lp), (short)HIWORD(lp));
        notify(h, i >= 0 ? KLN_RCLICK : KLN_BGRCLICK, i, 0, 0, NULL);
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        int i = kitlist_hit(h, (short)LOWORD(lp), (short)HIWORD(lp));
        if (i >= 0)
            notify(h, KLN_ACTIVATE, i, 0, 0, NULL);
        else if (l->view == KL_DETAILS && (short)HIWORD(lp) < HDRH) {
            /* double click on a header divider: fit the column */
        }
        return 0;
    }
    case WM_KEYDOWN: {
        BOOL shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0;
        int f = l->focus < 0 ? 0 : l->focus, t = f;
        RECT c;
        client(h, &c);
        int page = l->view == KL_ICON ? cols_per_row(h, l) * ((c.bottom / CELLH) > 1 ? c.bottom / CELLH : 1)
                                      : ((c.bottom - HDRH) / ROWH > 1 ? (c.bottom - HDRH) / ROWH : 1);
        int step_v = l->view == KL_ICON ? cols_per_row(h, l) : 1;
        int step_h = l->view == KL_ICON ? 1 : (l->view == KL_DETAILS ? 0 : rows_per_col(h, l));
        switch (w) {
        case VK_UP: t = f - step_v; break;
        case VK_DOWN: t = l->focus < 0 ? 0 : f + step_v; break;
        case VK_LEFT:
            if (step_h)
                t = f - step_h;
            else {
                scroll_to(h, l, SB_HORZ, l->sx - 20);
                return 0;
            }
            break;
        case VK_RIGHT:
            if (step_h)
                t = f + step_h;
            else {
                scroll_to(h, l, SB_HORZ, l->sx + 20);
                return 0;
            }
            break;
        case VK_PRIOR: t = f - page; break;
        case VK_NEXT: t = f + page; break;
        case VK_HOME: t = 0; break;
        case VK_END: t = l->n - 1; break;
        case VK_SPACE:
            if (ctrl && l->focus >= 0) {
                l->items[l->focus].sel = !l->items[l->focus].sel;
                InvalidateRect(h, NULL, FALSE);
                notify(h, KLN_SELCHANGE, l->focus, 0, 0, NULL);
            }
            return 0;
        case VK_RETURN:
            if (l->focus >= 0)
                notify(h, KLN_ACTIVATE, l->focus, 0, 0, NULL);
            return 0;
        default:
            notify(h, KLN_KEYDOWN, l->focus, 0, (UINT)w, NULL);
            return 0;
        }
        if (!l->n)
            return 0;
        if (t < 0) t = 0;
        if (t >= l->n) t = l->n - 1;
        if (ctrl && !shift) {
            l->focus = t;
            kitlist_ensure_visible(h, t);
        } else
            set_focus_item(h, l, t, shift, FALSE);
        return 0;
    }
    case WM_CHAR: {
        if (w < 32 || !l->n)
            return 0;
        DWORD now = GetTickCount();
        if (now - l->typetime > 900)
            l->typebuf[0] = 0;
        l->typetime = now;
        int bl = lstrlenA(l->typebuf);
        if (bl < (int)sizeof l->typebuf - 1) {
            l->typebuf[bl] = (char)w;
            l->typebuf[bl + 1] = 0;
            bl++;
        }
        int start = l->focus < 0 ? 0 : (bl == 1 ? l->focus + 1 : l->focus);
        for (int k = 0; k < l->n; k++) {
            int i = (start + k) % l->n;
            if (!kit_strnicmp(l->items[i].text[0], l->typebuf, bl)) {
                set_focus_item(h, l, i, FALSE, FALSE);
                break;
            }
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
        l->down = FALSE;
        if (l->rubber) {
            l->rubber = FALSE;
            InvalidateRect(h, NULL, FALSE);
        }
        l->hdrsize = FALSE;
        return 0;
    }
    return DefWindowProcA(h, m, w, lp);
}

void kitlist_register(void)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = kitlist_proc;
    wc.hInstance = kit_inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.lpszClassName = "KitList";
    wc.cbWndExtra = 4;
    RegisterClassA(&wc);
}

HWND kitlist_create(HWND parent, int id, DWORD style)
{
    return CreateWindowExA(WS_EX_CLIENTEDGE, "KitList", "", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_HSCROLL | WS_VSCROLL | style,
                           0, 0, 10, 10, parent, (HMENU)(INT_PTR)id, kit_inst, NULL);
}

void kitlist_set_view(HWND h, int view)
{
    klist *l = kl(h);
    if (!l)
        return;
    l->view = view;
    l->sx = l->sy = 0;
    relayout(h, l);
    if (l->focus >= 0)
        kitlist_ensure_visible(h, l->focus);
}

int kitlist_get_view(HWND h)
{
    klist *l = kl(h);
    return l ? l->view : 0;
}

void kitlist_add_column(HWND h, const char *title, int width, BOOL right)
{
    klist *l = kl(h);
    if (!l || l->ncol >= KL_MAXCOL)
        return;
    l->cols[l->ncol].title = kit_strdup(title);
    l->cols[l->ncol].width = width;
    l->cols[l->ncol].right = right;
    l->ncol++;
}

int kitlist_add(HWND h, const char *text, int icon, LPARAM data)
{
    klist *l = kl(h);
    if (!l)
        return -1;
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 64;
        kl_item *ni = kit_realloc(l->items, nc * sizeof(kl_item));
        if (!ni)
            return -1;
        l->items = ni;
        l->cap = nc;
    }
    kl_item *it = &l->items[l->n];
    memset(it, 0, sizeof *it);
    it->text[0] = kit_strdup(text);
    it->icon = icon;
    it->data = data;
    return l->n++;
}

void kitlist_set_text(HWND h, int i, int col, const char *text)
{
    klist *l = kl(h);
    if (!l || i < 0 || i >= l->n || col < 0 || col >= KL_MAXCOL)
        return;
    kit_free(l->items[i].text[col]);
    l->items[i].text[col] = kit_strdup(text);
}

void kitlist_clear(HWND h)
{
    klist *l = kl(h);
    if (!l)
        return;
    if (l->edit) {
        DestroyWindow(l->edit);
        l->edit = NULL;
    }
    for (int i = 0; i < l->n; i++)
        for (int c = 0; c < KL_MAXCOL; c++)
            kit_free(l->items[i].text[c]);
    l->n = 0;
    l->focus = l->anchor = l->drop = -1;
    l->sx = l->sy = 0;
}

int kitlist_count(HWND h)
{
    klist *l = kl(h);
    return l ? l->n : 0;
}

kl_item *kitlist_item(HWND h, int i)
{
    klist *l = kl(h);
    return (l && i >= 0 && i < l->n) ? &l->items[i] : NULL;
}

int kitlist_next_sel(HWND h, int after)
{
    klist *l = kl(h);
    if (!l)
        return -1;
    for (int i = after + 1; i < l->n; i++)
        if (l->items[i].sel)
            return i;
    return -1;
}

int kitlist_sel_count(HWND h)
{
    klist *l = kl(h);
    int n = 0;
    if (l)
        for (int i = 0; i < l->n; i++)
            n += l->items[i].sel;
    return n;
}

void kitlist_select(HWND h, int i, BOOL on)
{
    klist *l = kl(h);
    if (l && i >= 0 && i < l->n) {
        l->items[i].sel = (BYTE)on;
        InvalidateRect(h, NULL, FALSE);
    }
}

void kitlist_select_all(HWND h, BOOL on)
{
    klist *l = kl(h);
    if (!l)
        return;
    for (int i = 0; i < l->n; i++)
        l->items[i].sel = (BYTE)on;
    InvalidateRect(h, NULL, FALSE);
    notify(h, KLN_SELCHANGE, -1, 0, 0, NULL);
}

int kitlist_focus(HWND h)
{
    klist *l = kl(h);
    return l ? l->focus : -1;
}

void kitlist_set_focus(HWND h, int i)
{
    klist *l = kl(h);
    if (l)
        set_focus_item(h, l, i, FALSE, FALSE);
}

static int (*sort_cmp)(const kl_item *, const kl_item *, void *);
static void *sort_ctx;

void kitlist_sort(HWND h, int (*cmp)(const kl_item *, const kl_item *, void *), void *ctx)
{
    klist *l = kl(h);
    if (!l || l->n < 2)
        return;
    LPARAM fdata = l->focus >= 0 ? l->items[l->focus].data : 0;
    /* merge sort (stable) */
    kl_item *tmp = kit_alloc(l->n * sizeof(kl_item));
    if (!tmp)
        return;
    for (int width = 1; width < l->n; width *= 2) {
        for (int i = 0; i < l->n; i += 2 * width) {
            int a = i, am = i + width < l->n ? i + width : l->n, b = am, bm = i + 2 * width < l->n ? i + 2 * width : l->n;
            int o = i;
            while (a < am && b < bm)
                tmp[o++] = cmp(&l->items[b], &l->items[a], ctx) < 0 ? l->items[b++] : l->items[a++];
            while (a < am)
                tmp[o++] = l->items[a++];
            while (b < bm)
                tmp[o++] = l->items[b++];
        }
        memcpy(l->items, tmp, l->n * sizeof(kl_item));
    }
    kit_free(tmp);
    if (l->focus >= 0)
        for (int i = 0; i < l->n; i++)
            if (l->items[i].data == fdata)
                l->focus = i;
    (void)sort_cmp;
    (void)sort_ctx;
    InvalidateRect(h, NULL, FALSE);
}

void kitlist_set_drawicon(HWND h, kl_drawicon fn)
{
    klist *l = kl(h);
    if (l)
        l->drawicon = fn;
}

void kitlist_set_drophilite(HWND h, int i)
{
    klist *l = kl(h);
    if (l && l->drop != i) {
        l->drop = i;
        InvalidateRect(h, NULL, FALSE);
        UpdateWindow(h);
    }
}

void kitlist_redraw(HWND h)
{
    klist *l = kl(h);
    if (l)
        relayout(h, l);
}

void kitlist_set_empty_text(HWND h, const char *s)
{
    klist *l = kl(h);
    if (!l)
        return;
    kit_free(l->empty);
    l->empty = s ? kit_strdup(s) : NULL;
    InvalidateRect(h, NULL, FALSE);
}
