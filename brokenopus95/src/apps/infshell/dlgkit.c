/* A small dialog kit: windows whose controls (labels, buttons, one-line
 * edit fields with an optional drop-down, lists, radio buttons, check
 * boxes, icons) are drawn and driven by the shell, with Tab / Enter / Esc
 * handling and a modal loop. Message boxes, the rename prompt and the file
 * picker are built on it. */
#include "shell.h"

#define DLG_CLASS "InfShellDialog"
#define SB_W 16

static DLG *dlg_from(HWND h) { return (DLG *)GetWindowLongA(h, GWL_USERDATA); }

BOOL dlg_is_dialog(HWND h)
{
    char cls[32];
    return h && GetClassNameA(h, cls, sizeof cls) && !lstrcmpA(cls, DLG_CLASS);
}

DLG *dlg_create(const char *title, int cw, int ch, HWND owner, int icon)
{
    DLG *d = xalloc(sizeof *d);
    if (!d)
        return NULL;
    d->owner = owner;
    d->focus = -1;
    d->pressed = -1;
    d->cw = cw;
    d->ch = ch;
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU, ex = WS_EX_DLGMODALFRAME;
    RECT r = { 0, 0, cw, ch };
    AdjustWindowRectEx(&r, style, FALSE, ex);
    int w = r.right - r.left, h = r.bottom - r.top;
    RECT wa;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0);
    int x = wa.left + (wa.right - wa.left - w) / 2, y = wa.top + (wa.bottom - wa.top - h) / 2;
    if (owner && IsWindow(owner) && IsWindowVisible(owner) && owner != g_desktop) {
        RECT o;
        GetWindowRect(owner, &o);
        x = o.left + (o.right - o.left - w) / 2;
        y = o.top + (o.bottom - o.top - h) / 2;
    }
    if (x < wa.left)
        x = wa.left;
    if (y < wa.top)
        y = wa.top;
    if (x + w > wa.right)
        x = wa.right - w;
    if (y + h > wa.bottom)
        y = wa.bottom - h;
    d->hwnd = CreateWindowExA(ex, DLG_CLASS, title, style, x, y, w, h, owner, NULL, g_inst, NULL);
    if (!d->hwnd) {
        xfree(d);
        return NULL;
    }
    SetWindowLongA(d->hwnd, GWL_USERDATA, (LONG)d);
    if (icon >= 0) {
        SendMessageA(d->hwnd, WM_SETICON, ICON_BIG, (LPARAM)icon_stock(icon, 32));
        SendMessageA(d->hwnd, WM_SETICON, ICON_SMALL, (LPARAM)icon_stock(icon, 16));
    }
    return d;
}

CTL *dlg_add(DLG *d, int type, int x, int y, int w, int h, const char *text, int id)
{
    if (d->nctl >= (int)(sizeof d->ctl / sizeof d->ctl[0]))
        return NULL;
    CTL *c = &d->ctl[d->nctl++];
    memset(c, 0, sizeof *c);
    c->type = type;
    SetRect(&c->r, x, y, x + w, y + h);
    scopy(c->text, text ? text : "", sizeof c->text);
    c->id = id;
    c->icon = -1;
    c->sel = -1;
    c->rowh = 18;
    if (type == C_EDIT) {
        c->caret = lstrlenA(c->text);
        c->anchor = 0;
    }
    if (d->focus < 0 && (type == C_BUTTON || type == C_EDIT || type == C_LIST || type == C_RADIO || type == C_CHECK))
        d->focus = d->nctl - 1;
    return c;
}

CTL *dlg_ctl(DLG *d, int id)
{
    for (int i = 0; i < d->nctl; i++)
        if (d->ctl[i].id == id)
            return &d->ctl[i];
    return NULL;
}

void dlg_invalidate(DLG *d)
{
    if (d && d->hwnd)
        InvalidateRect(d->hwnd, NULL, FALSE);
}

void dlg_set_text(DLG *d, int id, const char *text)
{
    CTL *c = dlg_ctl(d, id);
    if (!c)
        return;
    scopy(c->text, text, sizeof c->text);
    if (c->type == C_EDIT) {
        c->caret = lstrlenA(c->text);
        c->anchor = 0;
        c->scroll_x = 0;
    }
    dlg_invalidate(d);
}

void dlg_focus(DLG *d, int id)
{
    for (int i = 0; i < d->nctl; i++)
        if (d->ctl[i].id == id)
            d->focus = i;
    dlg_invalidate(d);
}

void list_clear(CTL *c)
{
    c->n = 0;
    c->sel = -1;
    c->top = 0;
}

LITEM *list_add(CTL *c, const char *text, const char *text2, int icon, LPARAM data)
{
    if (c->n >= c->cap) {
        int nc = c->cap ? c->cap * 2 : 32;
        LITEM *ni = xrealloc(c->items, nc * sizeof(LITEM));
        if (!ni)
            return NULL;
        c->items = ni;
        c->cap = nc;
    }
    LITEM *it = &c->items[c->n++];
    memset(it, 0, sizeof *it);
    scopy(it->text, text, sizeof it->text);
    scopy(it->text2, text2 ? text2 : "", sizeof it->text2);
    it->icon = icon;
    it->data = data;
    return it;
}

static int list_rows(CTL *c) { return (c->r.bottom - c->r.top - 4) / c->rowh; }
static BOOL list_scroll(CTL *c) { return c->n > list_rows(c); }

void list_ensure_visible(CTL *c)
{
    int rows = list_rows(c);
    if (c->sel < 0)
        return;
    if (c->sel < c->top)
        c->top = c->sel;
    if (c->sel >= c->top + rows)
        c->top = c->sel - rows + 1;
    if (c->top < 0)
        c->top = 0;
}

static void list_clamp(CTL *c)
{
    int rows = list_rows(c), maxtop = c->n - rows;
    if (maxtop < 0)
        maxtop = 0;
    if (c->top > maxtop)
        c->top = maxtop;
    if (c->top < 0)
        c->top = 0;
}

/* ------------------------------------------------------------------ painting */
static void paint_button(DLG *d, CTL *c, CANVAS *cv, BOOL focused)
{
    RECT r = c->r;
    BOOL down = d->pressed == (int)(c - d->ctl) && d->pressed_in;
    fill(cv->dc, &r, sysc(COLOR_3DFACE));
    if (c->is_default || focused) {
        RECT o = r;
        HBRUSH b = CreateSolidBrush(RGB(0, 0, 0));
        FrameRect(cv->dc, &o, b);
        DeleteObject(b);
        InflateRect(&r, -1, -1);
    }
    if (down) {
        HBRUSH b = CreateSolidBrush(sysc(COLOR_3DSHADOW));
        FrameRect(cv->dc, &r, b);
        DeleteObject(b);
    } else
        edge_raised(cv->dc, &r);
    RECT t = r;
    if (down)
        OffsetRect(&t, 1, 1);
    if (c->icon >= 0 && c->text[0] == 0)
        draw_icon(cv, icon_stock(c->icon, 16), t.left + (t.right - t.left - 16) / 2, t.top + (t.bottom - t.top - 16) / 2,
                  16);
    if (c->disabled) {
        RECT s = t;
        OffsetRect(&s, 1, 1);
        tx_rect(cv, &s, c->text, sysc(COLOR_3DHILIGHT), DT_CENTER);
        tx_rect(cv, &t, c->text, sysc(COLOR_GRAYTEXT), DT_CENTER);
    } else
        tx_rect(cv, &t, c->text, sysc(COLOR_BTNTEXT), DT_CENTER);
    if (focused && !c->disabled) {
        RECT f = r;
        InflateRect(&f, -4, -4);
        focus_rect(cv->dc, &f);
    }
}

static void paint_edit(DLG *d, CTL *c, CANVAS *cv, BOOL focused)
{
    RECT r = c->r;
    fill(cv->dc, &r, c->disabled ? sysc(COLOR_3DFACE) : sysc(COLOR_WINDOW));
    edge_sunken(cv->dc, &r);
    RECT in = { r.left + 2, r.top + 2, r.right - 2, r.bottom - 2 };
    if (c->drop) {
        RECT b = { in.right - SB_W, in.top, in.right, in.bottom };
        fill(cv->dc, &b, sysc(COLOR_3DFACE));
        edge_raised(cv->dc, &b);
        draw_arrow_down(cv->dc, b.left + (SB_W - 8) / 2 + 1, b.top + (b.bottom - b.top) / 2 - 1, sysc(COLOR_BTNTEXT));
        in.right = b.left;
    }
    HRGN clip = CreateRectRgn(in.left + 1, in.top, in.right - 1, in.bottom);
    SelectClipRgn(cv->dc, clip);
    int th = tx_height(cv->dc), y = in.top + (in.bottom - in.top - th) / 2;
    int n = lstrlenA(c->text);
    int cx = tx_width(cv->dc, c->text, c->caret);
    int avail = in.right - in.left - 6;
    if (cx - c->scroll_x > avail)
        c->scroll_x = cx - avail;
    if (cx < c->scroll_x)
        c->scroll_x = cx;
    int x0 = in.left + 2 - c->scroll_x;
    int s0 = c->caret < c->anchor ? c->caret : c->anchor, s1 = c->caret < c->anchor ? c->anchor : c->caret;
    if (!focused)
        s0 = s1 = 0;
    tx_out(cv, x0, y, c->text, s0, sysc(COLOR_WINDOWTEXT));
    if (s1 > s0) {
        int a = x0 + tx_width(cv->dc, c->text, s0), b = x0 + tx_width(cv->dc, c->text, s1);
        fillr(cv->dc, a, y, b - a, th, sysc(COLOR_HIGHLIGHT));
        tx_out(cv, a, y, c->text + s0, s1 - s0, sysc(COLOR_HIGHLIGHTTEXT));
    }
    tx_out(cv, x0 + tx_width(cv->dc, c->text, s1), y, c->text + s1, n - s1, sysc(COLOR_WINDOWTEXT));
    if (focused && d->caret_on && !c->disabled)
        vline(cv->dc, x0 + cx, y, y + th, sysc(COLOR_WINDOWTEXT));
    SelectClipRgn(cv->dc, NULL);
    DeleteObject(clip);
}

static void paint_scrollbar(CANVAS *cv, RECT *sb, int top, int rows, int n)
{
    fill(cv->dc, sb, mix(sysc(COLOR_3DFACE), sysc(COLOR_3DHILIGHT), 128));
    RECT up = { sb->left, sb->top, sb->right, sb->top + SB_W }, dn = { sb->left, sb->bottom - SB_W, sb->right, sb->bottom };
    fill(cv->dc, &up, sysc(COLOR_3DFACE));
    edge_raised(cv->dc, &up);
    fill(cv->dc, &dn, sysc(COLOR_3DFACE));
    edge_raised(cv->dc, &dn);
    draw_arrow_up(cv->dc, up.left + 4, up.top + 6, sysc(COLOR_BTNTEXT));
    draw_arrow_down(cv->dc, dn.left + 4, dn.top + 6, sysc(COLOR_BTNTEXT));
    int track = sb->bottom - sb->top - 2 * SB_W;
    int th = n ? track * rows / n : track;
    if (th < 10)
        th = 10;
    int ty = n > rows ? (track - th) * top / (n - rows) : 0;
    RECT t = { sb->left, sb->top + SB_W + ty, sb->right, sb->top + SB_W + ty + th };
    fill(cv->dc, &t, sysc(COLOR_3DFACE));
    edge_raised(cv->dc, &t);
}

static void paint_list(DLG *d, CTL *c, CANVAS *cv, BOOL focused)
{
    RECT r = c->r;
    fill(cv->dc, &r, sysc(COLOR_WINDOW));
    edge_sunken(cv->dc, &r);
    RECT in = { r.left + 2, r.top + 2, r.right - 2, r.bottom - 2 };
    list_clamp(c);
    if (list_scroll(c)) {
        RECT sb = { in.right - SB_W, in.top, in.right, in.bottom };
        paint_scrollbar(cv, &sb, c->top, list_rows(c), c->n);
        in.right = sb.left;
    }
    HRGN clip = CreateRectRgn(in.left, in.top, in.right, in.bottom);
    SelectClipRgn(cv->dc, clip);
    int rows = list_rows(c);
    for (int k = 0; k < rows && c->top + k < c->n; k++) {
        int i = c->top + k;
        LITEM *it = &c->items[i];
        RECT row = { in.left, in.top + k * c->rowh, in.right, in.top + (k + 1) * c->rowh };
        int tx = row.left + 3;
        HICON ic = it->hicon ? it->hicon : it->icon >= 0 ? icon_stock(it->icon, 16) : NULL;
        if (ic) {
            draw_icon(cv, ic, row.left + 2, row.top + (c->rowh - 16) / 2, 16);
            tx = row.left + 22;
        }
        RECT t = { tx, row.top, c->columns ? row.left + c->columns - 4 : row.right - 2, row.bottom };
        BOOL sel = i == c->sel;
        COLORREF col = sysc(COLOR_WINDOWTEXT);
        if (sel) {
            int tw = tx_width(cv->dc, it->text, -1) + 4;
            RECT h = { t.left - 2, row.top + 1, c->columns ? row.right : t.left + tw, row.bottom - 1 };
            if (h.right > row.right)
                h.right = row.right;
            fill(cv->dc, &h, focused ? sysc(COLOR_HIGHLIGHT) : sysc(COLOR_3DFACE));
            if (focused)
                col = sysc(COLOR_HIGHLIGHTTEXT);
            if (focused)
                focus_rect(cv->dc, &h);
        }
        tx_rect(cv, &t, it->text, col, DT_LEFT);
        if (c->columns && it->text2[0]) {
            RECT t2 = { row.left + c->columns, row.top, row.right - 2, row.bottom };
            tx_rect(cv, &t2, it->text2, sel && focused ? col : sysc(COLOR_GRAYTEXT), DT_LEFT);
        }
    }
    SelectClipRgn(cv->dc, NULL);
    DeleteObject(clip);
}

static void paint_radio(DLG *d, CTL *c, CANVAS *cv, BOOL focused, BOOL check)
{
    int th = tx_height(cv->dc);
    int y = c->r.top + (c->r.bottom - c->r.top - 12) / 2;
    int x = c->r.left;
    if (check) {
        RECT b = { x, y, x + 13, y + 13 };
        fill(cv->dc, &b, sysc(COLOR_WINDOW));
        edge_sunken(cv->dc, &b);
        if (c->checked)
            for (int k = 0; k < 3; k++) {
                vline(cv->dc, x + 3 + k, y + 5 + k, y + 8 + k, RGB(0, 0, 0));
                vline(cv->dc, x + 6 + k, y + 7 - k * 2, y + 10 - k * 2, RGB(0, 0, 0));
            }
    } else {
        HPEN p1 = CreatePen(PS_SOLID, 1, sysc(COLOR_3DSHADOW)), p2 = CreatePen(PS_SOLID, 1, sysc(COLOR_3DHILIGHT));
        HBRUSH wb = CreateSolidBrush(sysc(COLOR_WINDOW));
        HGDIOBJ op = SelectObject(cv->dc, p1), ob = SelectObject(cv->dc, wb);
        Ellipse(cv->dc, x, y, x + 12, y + 12);
        SelectObject(cv->dc, op);
        SelectObject(cv->dc, ob);
        DeleteObject(p1);
        DeleteObject(p2);
        DeleteObject(wb);
        if (c->checked)
            for (int k = 0; k < 4; k++)
                hline(cv->dc, x + 4 + (k == 0 || k == 3), x + 8 - (k == 0 || k == 3), y + 4 + k, RGB(0, 0, 0));
    }
    RECT t = { x + 18, c->r.top, c->r.right, c->r.bottom };
    tx_rect(cv, &t, c->text, c->disabled ? sysc(COLOR_GRAYTEXT) : sysc(COLOR_BTNTEXT), DT_LEFT);
    if (focused) {
        int tw = tx_width(cv->dc, c->text, -1);
        RECT f = { t.left - 2, t.top + (t.bottom - t.top - th) / 2 - 1, t.left + tw + 2,
                   t.top + (t.bottom - t.top - th) / 2 + th + 1 };
        focus_rect(cv->dc, &f);
    }
}

static void paint(DLG *d, HDC dc)
{
    RECT cr;
    GetClientRect(d->hwnd, &cr);
    if (!cv_ensure(&d->cv, cr.right, cr.bottom))
        return;
    CANVAS *cv = &d->cv;
    fill(cv->dc, &cr, sysc(COLOR_3DFACE));
    SelectObject(cv->dc, g_font);
    for (int i = 0; i < d->nctl; i++) {
        CTL *c = &d->ctl[i];
        if (c->hidden)
            continue;
        BOOL focused = i == d->focus && GetForegroundWindow() == d->hwnd;
        switch (c->type) {
        case C_LABEL:
            tx_paragraph(cv, &c->r, c->text, c->disabled ? sysc(COLOR_GRAYTEXT) : sysc(COLOR_BTNTEXT));
            break;
        case C_BUTTON:
            paint_button(d, c, cv, focused);
            break;
        case C_EDIT:
            paint_edit(d, c, cv, focused);
            break;
        case C_LIST:
            paint_list(d, c, cv, focused || i == d->focus);
            break;
        case C_ICON:
            draw_icon(cv, c->hicon ? c->hicon : icon_stock(c->icon, 32), c->r.left, c->r.top, 32);
            break;
        case C_RADIO:
            paint_radio(d, c, cv, focused, FALSE);
            break;
        case C_CHECK:
            paint_radio(d, c, cv, focused, TRUE);
            break;
        case C_GROUP: {
            RECT g = c->r;
            int th = tx_height(cv->dc);
            g.top += th / 2;
            RECT o = g;
            HBRUSH b1 = CreateSolidBrush(sysc(COLOR_3DSHADOW)), b2 = CreateSolidBrush(sysc(COLOR_3DHILIGHT));
            OffsetRect(&o, 1, 1);
            FrameRect(cv->dc, &o, b2);
            FrameRect(cv->dc, &g, b1);
            DeleteObject(b1);
            DeleteObject(b2);
            int tw = tx_width(cv->dc, c->text, -1);
            fillr(cv->dc, c->r.left + 6, c->r.top, tw + 4, th, sysc(COLOR_3DFACE));
            tx_out(cv, c->r.left + 8, c->r.top, c->text, -1, sysc(COLOR_BTNTEXT));
            break;
        }
        case C_HLINE:
            hline(cv->dc, c->r.left, c->r.right, c->r.top, sysc(COLOR_3DSHADOW));
            hline(cv->dc, c->r.left, c->r.right, c->r.top + 1, sysc(COLOR_3DHILIGHT));
            break;
        case C_CUSTOM:
            if (c->paint)
                c->paint(d, c, cv);
            break;
        }
    }
    BitBlt(dc, 0, 0, cr.right, cr.bottom, cv->dc, 0, 0, SRCCOPY);
}

/* ------------------------------------------------------------------ behaviour */
static void notify(DLG *d, int id, int code)
{
    if (d->on_cmd)
        d->on_cmd(d, id, code);
    else if (code == BN_CLICK && (id == IDOK || id == IDCANCEL || id == IDYES || id == IDNO))
        dlg_end(d, id);
}

static BOOL focusable(CTL *c)
{
    if (c->hidden || c->disabled)
        return FALSE;
    return c->type == C_BUTTON || c->type == C_EDIT || c->type == C_LIST || c->type == C_CHECK ||
           (c->type == C_RADIO && c->checked);
}

static void cycle_focus(DLG *d, int dir)
{
    int i = d->focus;
    for (int k = 0; k < d->nctl; k++) {
        i = (i + dir + d->nctl) % d->nctl;
        if (focusable(&d->ctl[i])) {
            d->focus = i;
            if (d->ctl[i].type == C_EDIT) {
                d->ctl[i].anchor = 0;
                d->ctl[i].caret = lstrlenA(d->ctl[i].text);
            }
            break;
        }
    }
    dlg_invalidate(d);
}

static int hit(DLG *d, int x, int y)
{
    POINT p = { x, y };
    for (int i = d->nctl - 1; i >= 0; i--) {
        CTL *c = &d->ctl[i];
        if (c->hidden || c->type == C_LABEL || c->type == C_ICON || c->type == C_GROUP || c->type == C_HLINE)
            continue;
        if (PtInRect(&c->r, p))
            return i;
    }
    return -1;
}

static int edit_pos_from_x(DLG *d, CTL *c, int x)
{
    HDC dc = d->cv.dc;
    int x0 = c->r.left + 4 - c->scroll_x;
    int n = lstrlenA(c->text);
    for (int i = 0; i <= n; i++) {
        int w = tx_width(dc, c->text, i);
        int next = i < n ? tx_width(dc, c->text, i + 1) : w;
        if (x < x0 + (w + next) / 2)
            return i;
    }
    return n;
}

static void edit_delete_sel(CTL *c)
{
    int s0 = c->caret < c->anchor ? c->caret : c->anchor, s1 = c->caret < c->anchor ? c->anchor : c->caret;
    if (s1 > s0) {
        memmove(c->text + s0, c->text + s1, lstrlenA(c->text) - s1 + 1);
        c->caret = c->anchor = s0;
    }
}

static void edit_insert(CTL *c, const char *s)
{
    edit_delete_sel(c);
    int n = lstrlenA(c->text), k = lstrlenA(s);
    if (n + k >= (int)sizeof c->text - 1)
        k = sizeof c->text - 1 - n;
    if (k <= 0)
        return;
    memmove(c->text + c->caret + k, c->text + c->caret, n - c->caret + 1);
    memcpy(c->text + c->caret, s, k);
    c->caret += k;
    c->anchor = c->caret;
}

static void edit_copy(DLG *d, CTL *c, BOOL cut)
{
    int s0 = c->caret < c->anchor ? c->caret : c->anchor, s1 = c->caret < c->anchor ? c->anchor : c->caret;
    if (s1 <= s0 || !OpenClipboard(d->hwnd))
        return;
    EmptyClipboard();
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, s1 - s0 + 1);
    if (g) {
        char *p = GlobalLock(g);
        memcpy(p, c->text + s0, s1 - s0);
        p[s1 - s0] = 0;
        GlobalUnlock(g);
        SetClipboardData(CF_TEXT, g);
    }
    CloseClipboard();
    if (cut)
        edit_delete_sel(c);
}

static void edit_paste(DLG *d, CTL *c)
{
    if (!OpenClipboard(d->hwnd))
        return;
    HANDLE h = GetClipboardData(CF_TEXT);
    const char *s = h ? GlobalLock(h) : NULL;
    if (s) {
        char buf[512];
        int k = 0;
        for (; *s && k < 510; s++)
            if ((u8)*s >= 32)
                buf[k++] = *s;
        buf[k] = 0;
        edit_insert(c, buf);
        GlobalUnlock(h);
    }
    CloseClipboard();
}

static BOOL edit_key(DLG *d, CTL *c, UINT msg, WPARAM wp)
{
    BOOL shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    int n = lstrlenA(c->text);
    if (msg == WM_KEYDOWN) {
        switch (wp) {
        case VK_LEFT:
            if (c->caret > 0)
                c->caret--;
            break;
        case VK_RIGHT:
            if (c->caret < n)
                c->caret++;
            break;
        case VK_HOME:
            c->caret = 0;
            break;
        case VK_END:
            c->caret = n;
            break;
        case VK_DELETE:
            if (c->caret == c->anchor && c->caret < n)
                c->anchor = c->caret + 1;
            edit_delete_sel(c);
            notify(d, c->id, EN_CHANGE_);
            dlg_invalidate(d);
            return TRUE;
        case VK_DOWN:
        case VK_F4:
            if (c->drop) {
                notify(d, c->id, EN_DROP);
                return TRUE;
            }
            return FALSE;
        default:
            return FALSE;
        }
        if (!shift)
            c->anchor = c->caret;
        d->caret_on = TRUE;
        dlg_invalidate(d);
        return TRUE;
    }
    if (msg == WM_CHAR) {
        if (wp == 1) {
            c->anchor = 0;
            c->caret = n;
        } else if (wp == 3)
            edit_copy(d, c, FALSE);
        else if (wp == 24) {
            edit_copy(d, c, TRUE);
            notify(d, c->id, EN_CHANGE_);
        } else if (wp == 22) {
            edit_paste(d, c);
            notify(d, c->id, EN_CHANGE_);
        } else if (wp == 8) {
            if (c->caret == c->anchor && c->caret > 0)
                c->anchor = c->caret - 1;
            edit_delete_sel(c);
            notify(d, c->id, EN_CHANGE_);
        } else if (wp >= 32 && wp != 127) {
            char s[2] = { (char)wp, 0 };
            edit_insert(c, s);
            notify(d, c->id, EN_CHANGE_);
        } else
            return FALSE;
        d->caret_on = TRUE;
        dlg_invalidate(d);
        return TRUE;
    }
    return FALSE;
}

static void list_select(DLG *d, CTL *c, int i)
{
    if (i < 0)
        i = 0;
    if (i >= c->n)
        i = c->n - 1;
    if (i == c->sel)
        return;
    c->sel = i;
    list_ensure_visible(c);
    notify(d, c->id, LN_SELCHANGE);
    dlg_invalidate(d);
}

static BOOL list_key(DLG *d, CTL *c, WPARAM wp)
{
    int rows = list_rows(c);
    switch (wp) {
    case VK_UP:
        list_select(d, c, c->sel - 1);
        return TRUE;
    case VK_DOWN:
        list_select(d, c, c->sel + 1);
        return TRUE;
    case VK_PRIOR:
        list_select(d, c, c->sel - rows);
        return TRUE;
    case VK_NEXT:
        list_select(d, c, c->sel + rows);
        return TRUE;
    case VK_HOME:
        list_select(d, c, 0);
        return TRUE;
    case VK_END:
        list_select(d, c, c->n - 1);
        return TRUE;
    }
    return FALSE;
}

static void radio_check(DLG *d, CTL *c)
{
    for (int i = 0; i < d->nctl; i++)
        if (d->ctl[i].type == C_RADIO && d->ctl[i].group == c->group)
            d->ctl[i].checked = FALSE;
    c->checked = TRUE;
    d->focus = (int)(c - d->ctl);
    notify(d, c->id, BN_CLICK);
    dlg_invalidate(d);
}

static void radio_move(DLG *d, CTL *c, int dir)
{
    int i = (int)(c - d->ctl);
    for (int k = 1; k < d->nctl; k++) {
        int j = (i + dir * k + d->nctl) % d->nctl;
        if (d->ctl[j].type == C_RADIO && d->ctl[j].group == c->group && !d->ctl[j].disabled) {
            radio_check(d, &d->ctl[j]);
            return;
        }
    }
}

static CTL *default_button(DLG *d)
{
    for (int i = 0; i < d->nctl; i++)
        if (d->ctl[i].type == C_BUTTON && d->ctl[i].is_default && !d->ctl[i].disabled && !d->ctl[i].hidden)
            return &d->ctl[i];
    return NULL;
}

static LRESULT CALLBACK dlg_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    DLG *d = dlg_from(h);
    if (d && d->on_msg) {
        BOOL handled = FALSE;
        LRESULT r = d->on_msg(d, msg, wp, lp, &handled);
        if (handled)
            return r;
        d = dlg_from(h);
    }
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (d)
            paint(d, dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ACTIVATE:
        if (d)
            dlg_invalidate(d);
        break;
    case WM_TIMER:
        if (!d)
            return 0;
        if (wp == 1) {
            d->caret_on = !d->caret_on;
            if (d->focus >= 0 && d->ctl[d->focus].type == C_EDIT)
                dlg_invalidate(d);
        } else if (wp == 2 && d->on_timer)
            d->on_timer(d);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        if (!d)
            return 0;
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        int i = hit(d, x, y);
        if (i < 0)
            return 0;
        CTL *c = &d->ctl[i];
        if (c->disabled)
            return 0;
        if (c->type != C_RADIO)
            d->focus = i;
        switch (c->type) {
        case C_BUTTON:
            d->pressed = i;
            d->pressed_in = TRUE;
            SetCapture(h);
            break;
        case C_EDIT:
            if (c->drop && x >= c->r.right - 2 - SB_W) {
                notify(d, c->id, EN_DROP);
                break;
            }
            if (msg == WM_LBUTTONDBLCLK) {
                c->anchor = 0;
                c->caret = lstrlenA(c->text);
            } else {
                c->caret = c->anchor = edit_pos_from_x(d, c, x);
                d->pressed = i;
                SetCapture(h);
            }
            d->caret_on = TRUE;
            break;
        case C_LIST: {
            if (list_scroll(c) && x >= c->r.right - 2 - SB_W) {
                int rows = list_rows(c);
                if (y < c->r.top + 2 + SB_W)
                    c->top--;
                else if (y >= c->r.bottom - 2 - SB_W)
                    c->top++;
                else if (y < c->r.top + (c->r.bottom - c->r.top) / 2)
                    c->top -= rows;
                else
                    c->top += rows;
                list_clamp(c);
                break;
            }
            int row = c->top + (y - c->r.top - 2) / c->rowh;
            if (row >= 0 && row < c->n) {
                list_select(d, c, row);
                if (msg == WM_LBUTTONDBLCLK)
                    notify(d, c->id, LN_DBLCLK);
            }
            break;
        }
        case C_RADIO:
            radio_check(d, c);
            break;
        case C_CHECK:
            c->checked = !c->checked;
            notify(d, c->id, BN_CLICK);
            break;
        }
        dlg_invalidate(d);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (d && d->pressed >= 0) {
            CTL *c = &d->ctl[d->pressed];
            POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
            if (c->type == C_BUTTON) {
                BOOL in = PtInRect(&c->r, p);
                if (in != d->pressed_in) {
                    d->pressed_in = in;
                    dlg_invalidate(d);
                }
            } else if (c->type == C_EDIT) {
                c->caret = edit_pos_from_x(d, c, p.x);
                dlg_invalidate(d);
            }
        }
        return 0;
    case WM_LBUTTONUP:
        if (d && d->pressed >= 0) {
            int i = d->pressed;
            BOOL in = d->pressed_in;
            d->pressed = -1;
            d->pressed_in = FALSE;
            ReleaseCapture();
            dlg_invalidate(d);
            if (d->ctl[i].type == C_BUTTON && in)
                notify(d, d->ctl[i].id, BN_CLICK);
        }
        return 0;
    case WM_MOUSEWHEEL:
        if (d)
            for (int i = 0; i < d->nctl; i++)
                if (d->ctl[i].type == C_LIST && !d->ctl[i].hidden) {
                    CTL *c = &d->ctl[i];
                    c->top -= ((short)HIWORD(wp) / WHEEL_DELTA) * 3;
                    list_clamp(c);
                    dlg_invalidate(d);
                    break;
                }
        return 0;
    case WM_KEYDOWN:
    case WM_CHAR: {
        if (!d)
            return 0;
        CTL *f = d->focus >= 0 ? &d->ctl[d->focus] : NULL;
        if (msg == WM_KEYDOWN && wp == VK_TAB) {
            cycle_focus(d, (GetKeyState(VK_SHIFT) & 0x8000) ? -1 : 1);
            return 0;
        }
        if (msg == WM_CHAR && (wp == 9 || wp == 13 || wp == 27))
            return 0;
        if (msg == WM_KEYDOWN && wp == VK_ESCAPE) {
            notify(d, IDCANCEL, BN_CLICK);
            return 0;
        }
        if (msg == WM_KEYDOWN && wp == VK_RETURN) {
            if (f && f->type == C_BUTTON && !f->disabled)
                notify(d, f->id, BN_CLICK);
            else {
                CTL *b = default_button(d);
                if (b)
                    notify(d, b->id, BN_CLICK);
                else if (f && f->type == C_LIST && f->sel >= 0)
                    notify(d, f->id, LN_DBLCLK);
            }
            return 0;
        }
        if (!f)
            return 0;
        if (f->type == C_EDIT && edit_key(d, f, msg, wp))
            return 0;
        if (msg == WM_KEYDOWN && f->type == C_LIST && list_key(d, f, wp))
            return 0;
        if (msg == WM_KEYDOWN && f->type == C_RADIO && (wp == VK_UP || wp == VK_LEFT || wp == VK_DOWN || wp == VK_RIGHT)) {
            radio_move(d, f, (wp == VK_UP || wp == VK_LEFT) ? -1 : 1);
            return 0;
        }
        if (msg == WM_CHAR && wp == ' ') {
            if (f->type == C_BUTTON)
                notify(d, f->id, BN_CLICK);
            else if (f->type == C_CHECK) {
                f->checked = !f->checked;
                notify(d, f->id, BN_CLICK);
                dlg_invalidate(d);
            }
            return 0;
        }
        if (msg == WM_CHAR && f->type == C_LIST && wp > ' ') {
            /* jump to the next row starting with the letter */
            char ch = (char)wp;
            for (int k = 1; k <= f->n; k++) {
                int i = (f->sel + k + f->n) % f->n;
                if (f->n && (f->items[i].text[0] | 32) == (ch | 32)) {
                    list_select(d, f, i);
                    break;
                }
            }
            return 0;
        }
        return 0;
    }
    case WM_CLOSE:
        if (d)
            notify(d, IDCANCEL, BN_CLICK);
        return 0;
    case WM_DESTROY:
        if (d && d->on_destroy)
            d->on_destroy(d);
        return 0;
    case WM_NCDESTROY:
        if (d) {
            SetWindowLongA(h, GWL_USERDATA, 0);
            for (int i = 0; i < d->nctl; i++)
                xfree(d->ctl[i].items);
            cv_free(&d->cv);
            if (!d->modal)
                xfree(d);
            else
                d->hwnd = NULL;
        }
        break;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

void dlg_show(DLG *d)
{
    SetTimer(d->hwnd, 1, 530, NULL);
    if (d->on_timer)
        SetTimer(d->hwnd, 2, 1000, NULL);
    ShowWindow(d->hwnd, SW_SHOWNORMAL);
    SetForegroundWindow(d->hwnd);
    SetFocus(d->hwnd);
    UpdateWindow(d->hwnd);
}

int dlg_run_modal(DLG *d)
{
    d->modal = TRUE;
    HWND owner = d->owner;
    BOOL owner_enabled = owner && IsWindow(owner) && IsWindowEnabled(owner);
    if (owner_enabled)
        EnableWindow(owner, FALSE);
    dlg_show(d);
    MSG m;
    BOOL quit = FALSE;
    while (!d->done) {
        int r = GetMessageA(&m, NULL, 0, 0);
        if (r <= 0) {
            quit = TRUE;
            break;
        }
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    int result = d->done ? d->result : IDCANCEL;
    if (owner_enabled && IsWindow(owner))
        EnableWindow(owner, TRUE);
    if (d->hwnd)
        DestroyWindow(d->hwnd);
    xfree(d);
    if (quit)
        PostQuitMessage(0);
    if (owner && IsWindow(owner) && IsWindowVisible(owner))
        SetForegroundWindow(owner);
    return result;
}

void dlg_end(DLG *d, int result)
{
    d->result = result;
    d->done = TRUE;
    if (!d->modal && d->hwnd)
        DestroyWindow(d->hwnd);
}

/* ------------------------------------------------------------------ message boxes */
int msgbox(HWND owner, const char *text, const char *title, UINT type)
{
    int icon = -1;
    switch (type & MB_ICONMASK) {
    case MB_ICONHAND:
        icon = IC_ERROR;
        break;
    case MB_ICONEXCLAMATION:
        icon = IC_WARNING;
        break;
    case MB_ICONASTERISK:
        icon = IC_INFO;
        break;
    case MB_ICONQUESTION:
        icon = IC_QUESTION;
        break;
    }
    slog("message box [%s]: %s", title, text);
    MessageBeep(type & MB_ICONMASK);
    HDC probe = CreateCompatibleDC(NULL);
    SelectObject(probe, g_font);
    int maxw = 330, st[40], ln[40];
    int lines = tx_wrap(probe, text, maxw, st, ln, 40);
    int tw = 0;
    for (int i = 0; i < lines; i++) {
        int w = tx_width(probe, text + st[i], ln[i]);
        if (w > tw)
            tw = w;
    }
    int th = tx_height(probe) * lines;
    DeleteDC(probe);
    static const char *labels[] = { "OK", "Cancel", "Yes", "No" };
    int ids[4], nb = 0;
    switch (type & MB_TYPEMASK) {
    case MB_OKCANCEL:
        ids[nb++] = IDOK;
        ids[nb++] = IDCANCEL;
        break;
    case MB_YESNO:
        ids[nb++] = IDYES;
        ids[nb++] = IDNO;
        break;
    case MB_YESNOCANCEL:
        ids[nb++] = IDYES;
        ids[nb++] = IDNO;
        ids[nb++] = IDCANCEL;
        break;
    default:
        ids[nb++] = IDOK;
    }
    int tx = icon >= 0 ? 62 : 16;
    int cw = tx + tw + 20, bw = nb * 81 + 10;
    if (cw < bw + 20)
        cw = bw + 20;
    if (cw < 200)
        cw = 200;
    int body = th > 32 ? th : 32;
    int ch = 16 + body + 16 + 23 + 12;
    DLG *d = dlg_create(title && title[0] ? title : "Infinity 95", cw, ch, owner, -1);
    if (!d)
        return IDCANCEL;
    if (icon >= 0)
        dlg_add(d, C_ICON, 16, 14, 32, 32, "", 0)->icon = icon;
    dlg_add(d, C_LABEL, tx, 16 + (body - th) / 2, tw + 8, th + 2, text, 0);
    int bx = (cw - (nb * 81 - 6)) / 2;
    for (int i = 0; i < nb; i++) {
        const char *l = ids[i] == IDOK ? labels[0] : ids[i] == IDCANCEL ? labels[1] : ids[i] == IDYES ? labels[2] : labels[3];
        CTL *b = dlg_add(d, C_BUTTON, bx + i * 81, ch - 12 - 23, 75, 23, l, ids[i]);
        if (i == 0) {
            b->is_default = TRUE;
            d->focus = d->nctl - 1;
        }
    }
    SetWindowPos(d->hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    return dlg_run_modal(d);
}

/* ------------------------------------------------------------------ rename prompt */
static void rename_cmd(DLG *d, int id, int code)
{
    if (code != BN_CLICK)
        return;
    if (id == IDOK) {
        scopy((char *)d->data, dlg_ctl(d, 100)->text, MAX_PATH);
        dlg_end(d, IDOK);
    } else if (id == IDCANCEL)
        dlg_end(d, IDCANCEL);
}

BOOL rename_prompt(HWND owner, const char *title, char *name, int n)
{
    DLG *d = dlg_create(title, 300, 96, owner, -1);
    if (!d)
        return FALSE;
    char buf[MAX_PATH];
    scopy(buf, name, MAX_PATH);
    d->data = buf;
    d->on_cmd = rename_cmd;
    dlg_add(d, C_LABEL, 12, 12, 276, 16, "New name:", 0);
    CTL *e = dlg_add(d, C_EDIT, 12, 30, 276, 21, name, 100);
    e->anchor = 0;
    e->caret = lstrlenA(name);
    d->focus = d->nctl - 1;
    dlg_add(d, C_BUTTON, 132, 64, 75, 23, "OK", IDOK)->is_default = TRUE;
    dlg_add(d, C_BUTTON, 213, 64, 75, 23, "Cancel", IDCANCEL);
    if (dlg_run_modal(d) != IDOK)
        return FALSE;
    str_trim(buf);
    if (!buf[0])
        return FALSE;
    scopy(name, buf, n);
    return TRUE;
}

/* ------------------------------------------------------------------ the file picker */
typedef struct {
    char dir[MAX_PATH];         /* "" = the drive list */
    char *out;
    int n;
    BOOL programs;
} BROWSE;

static void browse_fill(DLG *d)
{
    BROWSE *b = d->data;
    CTL *l = dlg_ctl(d, 100);
    list_clear(l);
    dlg_set_text(d, 102, b->dir[0] ? b->dir : "My Computer");
    if (!b->dir[0]) {
        char drives[128];
        int n = GetLogicalDriveStringsA(sizeof drives, drives);
        for (char *p = drives; p < drives + n && *p; p += lstrlenA(p) + 1) {
            UINT t = GetDriveTypeA(p);
            list_add(l, p, "", t == DRIVE_CDROM ? IC_CDROM : IC_DRIVE, 1);
        }
    } else {
        DENTRY *e = xalloc(512 * sizeof(DENTRY));
        int n = e ? dir_list(b->dir, e, 512, TRUE) : 0;
        for (int i = 0; i < n; i++) {
            BOOL isdir = (e[i].attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
            const char *ext = path_ext(e[i].name);
            if (!isdir && b->programs && !is_program_ext(ext) && !is_shortcut_ext(ext))
                continue;
            LITEM *it = list_add(l, e[i].name, "", isdir ? IC_FOLDER : -1, isdir ? 1 : 0);
            if (it && !isdir) {
                char full[MAX_PATH];
                path_join(full, b->dir, e[i].name);
                it->hicon = str_ieq(ext, ".EXE") ? icon_stock(IC_APP, 16) : icon_for_path(full, 16);
            }
        }
        xfree(e);
    }
    if (l->n)
        l->sel = 0;
    dlg_invalidate(d);
}

static void browse_open_sel(DLG *d)
{
    BROWSE *b = d->data;
    CTL *l = dlg_ctl(d, 100);
    if (l->sel < 0)
        return;
    LITEM *it = &l->items[l->sel];
    if (it->data) {
        if (!b->dir[0])
            scopy(b->dir, it->text, MAX_PATH);
        else {
            char t[MAX_PATH];
            path_join(t, b->dir, it->text);
            scopy(b->dir, t, MAX_PATH);
        }
        browse_fill(d);
        return;
    }
    path_join(b->out, b->dir, it->text);
    dlg_end(d, IDOK);
}

static void browse_cmd(DLG *d, int id, int code)
{
    BROWSE *b = d->data;
    if (id == 100 && code == LN_DBLCLK)
        browse_open_sel(d);
    else if (id == 100 && code == LN_SELCHANGE) {
        CTL *l = dlg_ctl(d, 100);
        if (l->sel >= 0 && !l->items[l->sel].data)
            dlg_set_text(d, 101, l->items[l->sel].text);
    } else if (id == 103 && code == BN_CLICK) {
        if (lstrlenA(b->dir) <= 3)
            b->dir[0] = 0;
        else {
            char t[MAX_PATH];
            path_dir(t, b->dir);
            scopy(b->dir, t, MAX_PATH);
        }
        browse_fill(d);
    } else if (id == IDOK && code == BN_CLICK) {
        CTL *e = dlg_ctl(d, 101);
        CTL *l = dlg_ctl(d, 100);
        if (e->text[0]) {
            char t[MAX_PATH];
            if (e->text[1] == ':')
                scopy(t, e->text, MAX_PATH);
            else
                path_join(t, b->dir[0] ? b->dir : "C:\\", e->text);
            if (dir_exists(t)) {
                scopy(b->dir, t, MAX_PATH);
                dlg_set_text(d, 101, "");
                browse_fill(d);
                return;
            }
            scopy(b->out, t, b->n);
            dlg_end(d, IDOK);
        } else
            browse_open_sel(d);
        (void)l;
    } else if (id == IDCANCEL && code == BN_CLICK)
        dlg_end(d, IDCANCEL);
}

BOOL browse_dialog(HWND owner, char *path, int n, const char *title, BOOL programs_only)
{
    DLG *d = dlg_create(title, 380, 290, owner, IC_FOLDER);
    if (!d)
        return FALSE;
    BROWSE b;
    memset(&b, 0, sizeof b);
    char result[MAX_PATH];
    result[0] = 0;
    b.out = result;
    b.n = MAX_PATH;
    b.programs = programs_only;
    scopy(b.dir, dir_exists(WINAPPS_DIR) ? WINAPPS_DIR : SHELL_ROOT, MAX_PATH);
    d->data = &b;
    d->on_cmd = browse_cmd;
    dlg_add(d, C_LABEL, 10, 13, 60, 16, "Look in:", 0);
    dlg_add(d, C_EDIT, 70, 10, 260, 21, "", 102)->disabled = TRUE;
    dlg_add(d, C_BUTTON, 336, 9, 34, 23, "Up", 103);
    CTL *l = dlg_add(d, C_LIST, 10, 40, 360, 176, "", 100);
    l->rowh = 18;
    dlg_add(d, C_LABEL, 10, 228, 70, 16, "File name:", 0);
    dlg_add(d, C_EDIT, 80, 225, 200, 21, "", 101);
    dlg_add(d, C_LABEL, 10, 256, 270, 30,
            programs_only ? "Showing programs (.EXE .COM .BAT) and shortcuts." : "Showing all files.", 0);
    dlg_add(d, C_BUTTON, 295, 224, 75, 23, "Open", IDOK)->is_default = TRUE;
    dlg_add(d, C_BUTTON, 295, 252, 75, 23, "Cancel", IDCANCEL);
    d->focus = 3;
    browse_fill(d);
    if (dlg_run_modal(d) != IDOK || !result[0])
        return FALSE;
    scopy(path, result, n);
    return TRUE;
}

void dlgkit_init(void)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = dlg_proc;
    wc.hInstance = g_inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hIcon = NULL;
    wc.lpszClassName = DLG_CLASS;
    RegisterClassA(&wc);
}
