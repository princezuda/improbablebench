/* Popup menus drawn by the shell: the Start menu and its cascades, the
 * desktop and taskbar context menus, the Run history drop-down. The root
 * menu takes the foreground (so it gets the keyboard and learns when the
 * user clicks elsewhere); cascades never activate. */
#include "shell.h"

#define MENU_CLASS "InfShellMenu"
#define SEP_H 8
#define POPUP_PAD 3
#define SCROLL_H 12

static MENU *root;
static HWND prev_fg;
static CANVAS mcv;

MENU *menu_root(void) { return root; }
BOOL menu_is_open(void) { return root != NULL; }
HWND menu_prev_foreground(void) { return prev_fg; }

MENU *menu_new(int kind)
{
    MENU *m = xalloc(sizeof *m);
    m->kind = kind;
    m->sel = -1;
    m->rowh = kind == MK_START ? 34 : 20;
    return m;
}

MITEM *menu_add(MENU *m, const char *text, int icon, int cmd)
{
    if (m->n >= m->cap) {
        int nc = m->cap ? m->cap * 2 : 16;
        MITEM *ni = xrealloc(m->it, nc * sizeof(MITEM));
        if (!ni)
            return NULL;
        m->it = ni;
        m->cap = nc;
    }
    MITEM *it = &m->it[m->n++];
    memset(it, 0, sizeof *it);
    scopy(it->text, text, sizeof it->text);
    it->icon = icon;
    it->cmd = cmd;
    return it;
}

MITEM *menu_add_sub(MENU *m, const char *text, int icon, void (*fill)(MENU *, MITEM *))
{
    MITEM *it = menu_add(m, text, icon, 0);
    if (it) {
        it->flags |= MI_SUB;
        it->fill = fill;
    }
    return it;
}

void menu_add_sep(MENU *m)
{
    MITEM *it = menu_add(m, "", -1, 0);
    if (it)
        it->flags = MI_SEP;
}

void menu_clear(MENU *m)
{
    m->n = 0;
    m->sel = -1;
    m->scroll = 0;
}

static void menu_destroy_window(MENU *m)
{
    if (m->hwnd) {
        HWND h = m->hwnd;
        m->hwnd = NULL;
        SetWindowLongA(h, GWL_USERDATA, 0);
        DestroyWindow(h);
    }
}

static void close_child(MENU *m)
{
    if (!m || !m->child)
        return;
    close_child(m->child);
    menu_destroy_window(m->child);
    menu_free(m->child);
    m->child = NULL;
}

void menu_free(MENU *m)
{
    if (!m)
        return;
    xfree(m->it);
    xfree(m);
}

/* ------------------------------------------------------------------ geometry */
static int item_h(MENU *m, int i) { return (m->it[i].flags & MI_SEP) ? SEP_H : m->rowh; }
static int top_pad(MENU *m) { return m->kind == MK_START ? 2 : POPUP_PAD; }
static int area_bottom(MENU *m) { return m->h - (m->kind == MK_START ? 2 + m->bottom_reserved : POPUP_PAD); }
static BOOL has_icons(MENU *m)
{
    for (int i = 0; i < m->n; i++)
        if (m->it[i].icon >= 0 || m->it[i].hicon)
            return TRUE;
    return FALSE;
}

static BOOL needs_scroll(MENU *m)
{
    int total = 0;
    for (int i = 0; i < m->n; i++)
        total += item_h(m, i);
    return total > area_bottom(m) - top_pad(m);
}

/* y of item i inside the window, or -1 when scrolled out */
static int item_y(MENU *m, int i, int *h)
{
    int y = top_pad(m) + (needs_scroll(m) ? SCROLL_H : 0);
    int lim = area_bottom(m) - (needs_scroll(m) ? SCROLL_H : 0);
    for (int k = m->scroll; k < m->n; k++) {
        int ih = item_h(m, k);
        if (y + ih > lim)
            return -1;
        if (k == i) {
            if (h)
                *h = ih;
            return y;
        }
        y += ih;
    }
    return -1;
}

static int hit(MENU *m, int x, int y)
{
    for (int i = m->scroll; i < m->n; i++) {
        int h;
        int iy = item_y(m, i, &h);
        if (iy < 0)
            break;
        if (y >= iy && y < iy + h && x >= m->item_x && x < m->w - 2)
            return (m->it[i].flags & MI_SEP) ? -1 : i;
    }
    return -1;
}

static void layout(MENU *m)
{
    HDC dc = CreateCompatibleDC(NULL);
    SelectObject(dc, g_font);
    int textw = 0, rows = 0;
    for (int i = 0; i < m->n; i++) {
        int w = tx_width(dc, m->it[i].text, -1);
        if (m->it[i].flags & MI_BOLD) {
            SelectObject(dc, g_font_bold);
            w = tx_width(dc, m->it[i].text, -1);
            SelectObject(dc, g_font);
        }
        if (w > textw)
            textw = w;
        rows += item_h(m, i);
    }
    DeleteDC(dc);
    RECT wa;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0);
    int maxh = (wa.bottom - wa.top) - 8;
    if (m->kind == MK_START) {
        m->item_x = 2 + m->banner_w;
        m->w = m->fixed_w ? m->fixed_w : 230;
        m->h = rows + 4 + m->bottom_reserved;
        if (m->max_rows && m->n > m->max_rows) {
            int hh = 0;
            for (int i = 0; i < m->max_rows; i++)
                hh += item_h(m, i);
            m->h = hh + 4 + m->bottom_reserved + 2 * SCROLL_H;
        }
        if (m->max_rows && m->h < 282)
            m->h = 282;         /* room for the banner, even with few search results */
    } else {
        m->item_x = POPUP_PAD;
        m->w = textw + (has_icons(m) ? 28 : 18) + 28 + POPUP_PAD * 2;
        if (m->w < 110)
            m->w = 110;
        if (m->w > 420)
            m->w = 420;
        if (m->fixed_w > m->w)
            m->w = m->fixed_w;
        m->h = rows + POPUP_PAD * 2;
    }
    if (m->h > maxh)
        m->h = maxh;
}

static void position(MENU *m)
{
    int sw = g_sw, sh = g_sh;
    if (m->parent) {
        MENU *p = m->parent;
        int ih;
        int iy = item_y(p, m->parent_index, &ih);
        if (iy < 0)
            iy = 0;
        m->x = p->x + p->w - 3;
        m->y = p->y + iy - POPUP_PAD;
        if (m->x + m->w > sw)
            m->x = p->x - m->w + 3;
        if (m->x < 0)
            m->x = 0;
    } else {
        m->x = m->anchor_x;
        m->y = m->anchor_bottom ? m->anchor_y - m->h : m->anchor_y;
        if (m->x + m->w > sw)
            m->x = sw - m->w;
        if (m->x < 0)
            m->x = 0;
    }
    if (m->y + m->h > sh - (m->kind == MK_START ? 0 : TASKBAR_H))
        m->y = sh - (m->kind == MK_START ? 0 : TASKBAR_H) - m->h;
    if (m->y < 0)
        m->y = 0;
}

void menu_relayout(MENU *m)
{
    if (m->child)
        close_child(m);
    layout(m);
    position(m);
    if (m->sel >= m->n)
        m->sel = -1;
    if (m->hwnd) {
        SetWindowPos(m->hwnd, HWND_TOPMOST, m->x, m->y, m->w, m->h, SWP_NOACTIVATE);
        InvalidateRect(m->hwnd, NULL, FALSE);
    }
}

/* ------------------------------------------------------------------ painting */
static void paint_item(MENU *m, CANVAS *c, int i)
{
    int ih;
    int y = item_y(m, i, &ih);
    if (y < 0)
        return;
    MITEM *it = &m->it[i];
    int x0 = m->item_x, x1 = m->w - (m->kind == MK_START ? 2 : POPUP_PAD);
    if (it->flags & MI_SEP) {
        hline(c->dc, x0 + 1, x1 - 1, y + SEP_H / 2 - 1, sysc(COLOR_3DSHADOW));
        hline(c->dc, x0 + 1, x1 - 1, y + SEP_H / 2, sysc(COLOR_3DHILIGHT));
        return;
    }
    BOOL sel = i == m->sel;
    BOOL dis = (it->flags & MI_DISABLED) != 0;
    RECT r = { x0, y, x1, y + ih };
    if (sel)
        fill(c->dc, &r, sysc(COLOR_HIGHLIGHT));
    COLORREF tc = sel ? sysc(COLOR_HIGHLIGHTTEXT) : sysc(COLOR_MENUTEXT);
    int big = ih >= 30;
    int isz = big ? 32 : 16;
    int tx = x0 + (big ? 44 : (has_icons(m) ? 26 : 16));
    HICON ic = it->hicon ? it->hicon : it->icon >= 0 ? icon_stock(it->icon, isz) : NULL;
    if (ic)
        draw_icon(c, ic, x0 + (big ? 6 : 4), y + (ih - isz) / 2, isz);
    if (it->flags & (MI_CHECK | MI_RADIO)) {
        int cx = x0 + 8, cy = y + ih / 2;
        if (it->flags & MI_RADIO)
            fillr(c->dc, cx - 2, cy - 2, 5, 5, tc);
        else
            for (int k = 0; k < 3; k++) {
                vline(c->dc, cx - 3 + k, cy - 1 + k, cy + 2 + k, tc);
                vline(c->dc, cx + k, cy + 1 - k, cy + 4 - k, tc);
                vline(c->dc, cx + 3 + k, cy - 2 - k, cy + 1 - k, tc);
            }
    }
    SelectObject(c->dc, (it->flags & MI_BOLD) ? g_font_bold : g_font);
    RECT tr = { tx, y, x1 - 18, y + ih };
    if (it->sub[0]) {
        /* two parts: the name, then where it lives, dimmed */
        int nw = tx_width(c->dc, it->text, -1);
        int room = tr.right - tr.left;
        RECT a = tr, b = tr;
        a.right = tr.left + (nw < room * 2 / 3 ? nw : room * 2 / 3);
        b.left = a.right + 8;
        if (dis)
            tc = sysc(COLOR_GRAYTEXT);
        tx_rect(c, &a, it->text, tc, DT_LEFT);
        if (b.right > b.left + 20)
            tx_rect(c, &b, it->sub, sel ? mix(tc, sysc(COLOR_HIGHLIGHT), 90) : sysc(COLOR_GRAYTEXT), DT_LEFT);
    } else if (dis) {
        if (!sel) {
            RECT sh = tr;
            OffsetRect(&sh, 1, 1);
            tx_rect(c, &sh, it->text, sysc(COLOR_3DHILIGHT), DT_LEFT);
        }
        tx_rect(c, &tr, it->text, sysc(COLOR_GRAYTEXT), DT_LEFT);
    } else
        tx_rect(c, &tr, it->text, tc, DT_LEFT);
    SelectObject(c->dc, g_font);
    if (it->flags & MI_SUB)
        draw_arrow_right(c->dc, x1 - 12, y + ih / 2 - 4, dis ? sysc(COLOR_GRAYTEXT) : tc);
}

static void paint(MENU *m, HDC dc)
{
    if (!cv_ensure(&mcv, m->w, m->h))
        return;
    RECT r = { 0, 0, m->w, m->h };
    fill(mcv.dc, &r, sysc(COLOR_MENU));
    edge_raised(mcv.dc, &r);
    if (m->kind == MK_START)
        start_paint_extra(m, &mcv);
    if (needs_scroll(m)) {
        int top = top_pad(m), bot = area_bottom(m) - SCROLL_H;
        int cx = m->item_x + (m->w - m->item_x) / 2 - 4;
        draw_arrow_up(mcv.dc, cx, top + 4, m->scroll > 0 ? sysc(COLOR_MENUTEXT) : sysc(COLOR_GRAYTEXT));
        BOOL more = FALSE;
        for (int i = m->scroll; i < m->n; i++)
            if (item_y(m, i, NULL) < 0)
                more = TRUE;
        draw_arrow_down(mcv.dc, cx, bot + 4, more ? sysc(COLOR_MENUTEXT) : sysc(COLOR_GRAYTEXT));
    }
    for (int i = m->scroll; i < m->n; i++)
        paint_item(m, &mcv, i);
    BitBlt(dc, 0, 0, m->w, m->h, mcv.dc, 0, 0, SRCCOPY);
}

/* ------------------------------------------------------------------ behaviour */
static void ensure_visible(MENU *m, int i)
{
    if (i < 0)
        return;
    if (i < m->scroll)
        m->scroll = i;
    while (item_y(m, i, NULL) < 0 && m->scroll < m->n - 1)
        m->scroll++;
}

static void set_sel(MENU *m, int i)
{
    if (m->sel == i)
        return;
    m->sel = i;
    ensure_visible(m, i);
    if (m->hwnd)
        InvalidateRect(m->hwnd, NULL, FALSE);
}

static void open_child(MENU *m, int i, BOOL select_first);

static void execute(MENU *m, int i)
{
    if (i < 0 || i >= m->n)
        return;
    MITEM *it = &m->it[i];
    if (it->flags & (MI_SEP | MI_DISABLED))
        return;
    if (it->flags & MI_SUB) {
        open_child(m, i, TRUE);
        return;
    }
    MITEM copy = *it;
    void (*cb)(MITEM *, void *) = root ? root->on_cmd : NULL;
    void *ctx = root ? root->ctx : NULL;
    menu_close_all();
    slog("menu: %s", copy.text);
    if (cb)
        cb(&copy, ctx);
}

static LRESULT CALLBACK menu_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp);

static BOOL create_window(MENU *m)
{
    DWORD ex = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | (m->parent ? WS_EX_NOACTIVATE : 0);
    m->hwnd = CreateWindowExA(ex, MENU_CLASS, "", WS_POPUP, m->x, m->y, m->w, m->h, NULL, NULL, g_inst, NULL);
    if (!m->hwnd)
        return FALSE;
    SetWindowLongA(m->hwnd, GWL_USERDATA, (LONG)m);
    return TRUE;
}

static int first_selectable(MENU *m)
{
    for (int i = 0; i < m->n; i++)
        if (!(m->it[i].flags & (MI_SEP | MI_DISABLED)))
            return i;
    return -1;
}

static void open_child(MENU *m, int i, BOOL select_first)
{
    if (m->child && m->child->parent_index == i) {
        if (select_first && m->child->sel < 0)
            set_sel(m->child, first_selectable(m->child));
        return;
    }
    close_child(m);
    MITEM *it = &m->it[i];
    if (!(it->flags & MI_SUB) || !it->fill)
        return;
    MENU *c = menu_new(MK_POPUP);
    c->parent = m;
    c->parent_index = i;
    it->fill(c, it);
    if (!c->n) {
        MITEM *e = menu_add(c, "(Empty)", -1, 0);
        if (e)
            e->flags |= MI_DISABLED;
    }
    layout(c);
    position(c);
    if (!create_window(c)) {
        menu_free(c);
        return;
    }
    m->child = c;
    if (select_first)
        c->sel = first_selectable(c);
    ShowWindow(c->hwnd, SW_SHOWNA);
    UpdateWindow(c->hwnd);
}

static MENU *deepest(void)
{
    MENU *m = root;
    while (m && m->child)
        m = m->child;
    return m;
}

static void move_sel(MENU *m, int dir)
{
    if (!m->n)
        return;
    int i = m->sel;
    for (int k = 0; k < m->n; k++) {
        i = i < 0 ? (dir > 0 ? 0 : m->n - 1) : (i + dir + m->n) % m->n;
        if (!(m->it[i].flags & (MI_SEP | MI_DISABLED)))
            break;
    }
    set_sel(m, i);
}

LRESULT menu_route_key(UINT msg, WPARAM wp)
{
    if (!root)
        return 0;
    if (root->kind == MK_START && start_key(root, msg, wp))
        return 1;
    MENU *m = deepest();
    m->keyboard = TRUE;
    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
        switch (wp) {
        case VK_DOWN:
            move_sel(m, 1);
            return 1;
        case VK_UP:
            move_sel(m, -1);
            return 1;
        case VK_HOME:
            m->sel = -1;
            move_sel(m, 1);
            return 1;
        case VK_END:
            m->sel = -1;
            move_sel(m, -1);
            return 1;
        case VK_RIGHT:
            if (m->sel >= 0 && (m->it[m->sel].flags & MI_SUB) && !(m->it[m->sel].flags & MI_DISABLED))
                open_child(m, m->sel, TRUE);
            return 1;
        case VK_LEFT:
            if (m->parent) {
                MENU *p = m->parent;
                close_child(p);
                InvalidateRect(p->hwnd, NULL, FALSE);
            }
            return 1;
        case VK_ESCAPE:
        case VK_MENU:
            if (m->parent && wp == VK_ESCAPE) {
                MENU *p = m->parent;
                close_child(p);
                InvalidateRect(p->hwnd, NULL, FALSE);
            } else
                menu_close_all();
            return 1;
        case VK_RETURN:
            if (m->sel >= 0)
                execute(m, m->sel);
            return 1;
        }
    } else if (msg == WM_CHAR && wp > ' ') {
        char c = (char)wp;
        if (c >= 'a' && c <= 'z')
            c -= 32;
        int start = m->sel;
        for (int k = 1; k <= m->n; k++) {
            int i = (start + k + m->n) % m->n;
            MITEM *it = &m->it[i];
            if (it->flags & (MI_SEP | MI_DISABLED))
                continue;
            const char *t = it->text;
            if ((u8)t[0] == 0xE2 && t[1] && t[2]) {
                t += 3;
                while (*t == ' ')
                    t++;
            }
            char f = *t;
            if (f >= 'a' && f <= 'z')
                f -= 32;
            if (f == c) {
                set_sel(m, i);
                execute(m, i);
                return 1;
            }
        }
        return 1;
    }
    return 0;
}

static LRESULT CALLBACK menu_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    MENU *m = (MENU *)GetWindowLongA(h, GWL_USERDATA);
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (m)
            paint(m, dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEACTIVATE:
        return (m && m->parent) ? MA_NOACTIVATE : MA_ACTIVATE;
    case WM_MOUSEMOVE: {
        if (!m)
            return 0;
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        int i = hit(m, x, y);
        if (i >= 0 && i != m->sel) {
            m->keyboard = FALSE;
            set_sel(m, i);
            SetTimer(h, 1, 300, NULL);
        } else if (i < 0 && m->sel >= 0 && !m->child && !(m->kind == MK_START && m->sel >= 0 && m->keyboard)) {
            set_sel(m, -1);
        }
        return 0;
    }
    case WM_TIMER:
        if (wp == 1 && m) {
            KillTimer(h, 1);
            if (m->sel >= 0 && (m->it[m->sel].flags & MI_SUB) && !(m->it[m->sel].flags & MI_DISABLED))
                open_child(m, m->sel, FALSE);
            else if (m->child) {
                close_child(m);
                InvalidateRect(h, NULL, FALSE);
            }
        }
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        if (m && m->kind == MK_START && start_click(m, (short)LOWORD(lp), (short)HIWORD(lp)))
            return 0;
        if (m && needs_scroll(m)) {
            int y = (short)HIWORD(lp);
            if (y < top_pad(m) + SCROLL_H && m->scroll > 0) {
                m->scroll--;
                InvalidateRect(h, NULL, FALSE);
            } else if (y >= area_bottom(m) - SCROLL_H && y < area_bottom(m)) {
                for (int i = m->scroll; i < m->n; i++)
                    if (item_y(m, i, NULL) < 0) {
                        m->scroll++;
                        break;
                    }
                InvalidateRect(h, NULL, FALSE);
            }
        }
        return 0;
    case WM_LBUTTONUP: {
        if (!m)
            return 0;
        int i = hit(m, (short)LOWORD(lp), (short)HIWORD(lp));
        if (i >= 0) {
            m->sel = i;
            execute(m, i);
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        if (!m)
            return 0;
        int i = hit(m, (short)LOWORD(lp), (short)HIWORD(lp));
        if (i >= 0 && !(m->it[i].flags & MI_SUB)) {
            m->sel = i;
            execute(m, i);
        }
        return 0;
    }
    case WM_MOUSEWHEEL:
        if (m) {
            MENU *t = deepest();
            short d = (short)HIWORD(wp);
            if (!needs_scroll(t))
                return 0;
            if (d > 0 && t->scroll > 0)
                t->scroll -= t->scroll >= 3 ? 3 : t->scroll;
            else if (d < 0)
                for (int k = 0; k < 3; k++) {
                    BOOL more = FALSE;
                    for (int i = t->scroll; i < t->n; i++)
                        if (item_y(t, i, NULL) < 0)
                            more = TRUE;
                    if (more)
                        t->scroll++;
                }
            InvalidateRect(t->hwnd, NULL, FALSE);
        }
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_CHAR:
        if (menu_route_key(msg, wp))
            return 0;
        break;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE && m && m == root)
            PostMessageA(h, WM_SH_MENUCLOSE, 0, 0);
        return 0;
    case WM_SH_MENUCLOSE:
        if (m && m == root && GetForegroundWindow() != h) {
            prev_fg = NULL;         /* the user went elsewhere: do not pull focus back */
            menu_close_all();
        }
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

void menu_popup(MENU *m, int x, int y, int anchor_bottom, void (*on_cmd)(MITEM *, void *), void *ctx)
{
    menu_close_all();
    root = m;
    m->on_cmd = on_cmd;
    m->ctx = ctx;
    m->anchor_x = x;
    m->anchor_y = y;
    m->anchor_bottom = anchor_bottom;
    HWND fg = GetForegroundWindow();
    prev_fg = fg;
    layout(m);
    position(m);
    if (!create_window(m)) {
        root = NULL;
        menu_free(m);
        return;
    }
    ShowWindow(m->hwnd, SW_SHOW);
    SetForegroundWindow(m->hwnd);
    SetFocus(m->hwnd);
    UpdateWindow(m->hwnd);
}

void menu_close_all(void)
{
    if (!root)
        return;
    MENU *r = root;
    root = NULL;
    close_child(r);
    BOOL was_start = r->kind == MK_START;
    HWND restore = prev_fg;
    prev_fg = NULL;
    BOOL had_focus = r->hwnd && GetForegroundWindow() == r->hwnd;
    menu_destroy_window(r);
    menu_free(r);
    if (was_start)
        start_menu_closed();
    if (had_focus && restore && IsWindow(restore) && IsWindowVisible(restore))
        SetForegroundWindow(restore);
}

void menu_init(void)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_DBLCLKS | CS_SAVEBITS;
    wc.lpfnWndProc = menu_proc;
    wc.hInstance = g_inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.lpszClassName = MENU_CLASS;
    RegisterClassA(&wc);
}
