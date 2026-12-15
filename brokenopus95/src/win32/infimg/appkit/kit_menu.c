/* Application kit: menus. With a USER32 that has menus, these wrappers
 * call CreateMenu / AppendMenu / SetMenu / TrackPopupMenu. Without one, the
 * kit draws its own menu strip (a child window across the top of the
 * client area) and popup menus, with mouse and keyboard handling, check
 * marks, disabled items, separators and cascading submenus. The owner gets
 * WM_INITMENUPOPUP before a popup opens and WM_COMMAND for the choice. */
#include "kit.h"

/* shared with kit_core.c (defined there) */
BOOL kit_have_real_menus(void);

typedef struct kmenu kmenu;
typedef struct {
    UINT id;
    char *text;
    kmenu *sub;
    BYTE sep, checked, disabled;
} kmitem;
struct kmenu {
    DWORD magic;
    int n, cap;
    kmitem *items;
};
#define KM_MAGIC 0x554E454Du

static HMENU (WINAPI *pCreateMenu)(void);
static HMENU (WINAPI *pCreatePopupMenu)(void);
static BOOL (WINAPI *pAppendMenuA)(HMENU, UINT, UINT_PTR, LPCSTR);
static BOOL (WINAPI *pSetMenu)(HWND, HMENU);
static BOOL (WINAPI *pDrawMenuBar)(HWND);
static DWORD (WINAPI *pCheckMenuItem)(HMENU, UINT, UINT);
static BOOL (WINAPI *pEnableMenuItem)(HMENU, UINT, UINT);
static BOOL (WINAPI *pTrackPopupMenu)(HMENU, UINT, int, int, int, HWND, const RECT *);

static void resolve(void)
{
    static int done;
    if (done)
        return;
    done = 1;
    HMODULE u = GetModuleHandleA("USER32.DLL");
    pCreateMenu = (void *)GetProcAddress(u, "CreateMenu");
    pCreatePopupMenu = (void *)GetProcAddress(u, "CreatePopupMenu");
    pAppendMenuA = (void *)GetProcAddress(u, "AppendMenuA");
    pSetMenu = (void *)GetProcAddress(u, "SetMenu");
    pDrawMenuBar = (void *)GetProcAddress(u, "DrawMenuBar");
    pCheckMenuItem = (void *)GetProcAddress(u, "CheckMenuItem");
    pEnableMenuItem = (void *)GetProcAddress(u, "EnableMenuItem");
    pTrackPopupMenu = (void *)GetProcAddress(u, "TrackPopupMenu");
}

static BOOL real(void)
{
    resolve();
    return kit_have_real_menus();
}

static kmenu *km(HMENU h)
{
    kmenu *m = (kmenu *)h;
    return (m && m->magic == KM_MAGIC) ? m : NULL;
}

static kmenu *km_new(void)
{
    kmenu *m = kit_alloc(sizeof *m);
    m->magic = KM_MAGIC;
    return m;
}

static kmitem *km_append(kmenu *m)
{
    if (m->n == m->cap) {
        m->cap = m->cap ? m->cap * 2 : 8;
        m->items = kit_realloc(m->items, m->cap * sizeof(kmitem));
    }
    kmitem *it = &m->items[m->n++];
    memset(it, 0, sizeof *it);
    return it;
}

HMENU kit_menu_bar(void) { return real() ? pCreateMenu() : (HMENU)km_new(); }
HMENU kit_menu_popup(void) { return real() ? pCreatePopupMenu() : (HMENU)km_new(); }

void kit_menu_add(HMENU h, UINT id, const char *text)
{
    if (!text) {
        kit_menu_sep(h);
        return;
    }
    if (real()) {
        pAppendMenuA(h, MF_STRING, id, text);
        return;
    }
    kmenu *m = km(h);
    if (!m)
        return;
    kmitem *it = km_append(m);
    it->id = id;
    it->text = kit_strdup(text);
}

void kit_menu_sub(HMENU h, HMENU sub, const char *text)
{
    if (real()) {
        pAppendMenuA(h, MF_POPUP | MF_STRING, (UINT_PTR)sub, text);
        return;
    }
    kmenu *m = km(h);
    if (!m)
        return;
    kmitem *it = km_append(m);
    it->sub = km(sub);
    it->text = kit_strdup(text);
}

void kit_menu_sep(HMENU h)
{
    if (real()) {
        pAppendMenuA(h, MF_SEPARATOR, 0, NULL);
        return;
    }
    kmenu *m = km(h);
    if (m)
        km_append(m)->sep = 1;
}

static kmitem *km_find(kmenu *m, UINT id)
{
    if (!m)
        return NULL;
    for (int i = 0; i < m->n; i++) {
        if (!m->items[i].sep && !m->items[i].sub && m->items[i].id == id)
            return &m->items[i];
        if (m->items[i].sub) {
            kmitem *r = km_find(m->items[i].sub, id);
            if (r)
                return r;
        }
    }
    return NULL;
}

void kit_menu_check(HMENU h, UINT id, BOOL on)
{
    if (real()) {
        pCheckMenuItem(h, id, MF_BYCOMMAND | (on ? MF_CHECKED : MF_UNCHECKED));
        return;
    }
    kmitem *it = km_find(km(h), id);
    if (it)
        it->checked = (BYTE)on;
}

void kit_menu_enable(HMENU h, UINT id, BOOL on)
{
    if (real()) {
        pEnableMenuItem(h, id, MF_BYCOMMAND | (on ? MF_ENABLED : MF_GRAYED));
        return;
    }
    kmitem *it = km_find(km(h), id);
    if (it)
        it->disabled = (BYTE)!on;
}

/* ------------------------------------------------------------------ the strip */
#define BAR_H 20
#define ITEM_H 18
#define SEP_H 8

typedef struct {
    kmenu *menu;
    HWND owner;
    WNDPROC oldproc;
    int hot;                   /* highlighted top item, -1 */
    int x[32], w[32];
} kbar;

static kbar *bar_of(HWND owner)
{
    HWND b = (HWND)GetPropA(owner, "kit.menubar");
    return b ? (kbar *)GetWindowLongA(b, 0) : NULL;
}

static void layout_bar(HWND bw, kbar *b)
{
    HDC dc = GetDC(bw);
    HGDIOBJ of = SelectObject(dc, kit_font);
    int x = 2;
    for (int i = 0; i < b->menu->n && i < 32; i++) {
        RECT r = { 0, 0, 0, 0 };
        DrawTextA(dc, b->menu->items[i].text, -1, &r, DT_CALCRECT | DT_SINGLELINE);
        b->x[i] = x;
        b->w[i] = r.right + 14;
        x += b->w[i];
    }
    SelectObject(dc, of);
    ReleaseDC(bw, dc);
}

static int bar_hit(kbar *b, int x)
{
    for (int i = 0; i < b->menu->n && i < 32; i++)
        if (x >= b->x[i] && x < b->x[i] + b->w[i])
            return i;
    return -1;
}

static void open_from_bar(HWND bw, kbar *b, int idx, BOOL keyboard);

static LRESULT CALLBACK bar_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    kbar *b = (kbar *)GetWindowLongA(h, 0);
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        FillRect(dc, &r, GetSysColorBrush(COLOR_MENU));
        if (b) {
            HGDIOBJ of = SelectObject(dc, kit_font);
            SetBkMode(dc, TRANSPARENT);
            for (int i = 0; i < b->menu->n && i < 32; i++) {
                RECT ir = { b->x[i], 1, b->x[i] + b->w[i], r.bottom - 1 };
                if (i == b->hot) {
                    FillRect(dc, &ir, GetSysColorBrush(COLOR_HIGHLIGHT));
                    SetTextColor(dc, GetSysColor(COLOR_HIGHLIGHTTEXT));
                } else
                    SetTextColor(dc, GetSysColor(COLOR_MENUTEXT));
                DrawTextA(dc, b->menu->items[i].text, -1, &ir, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }
            SelectObject(dc, of);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN:
        if (b) {
            int i = bar_hit(b, (short)LOWORD(l));
            if (i >= 0)
                open_from_bar(h, b, i, FALSE);
        }
        return 0;
    case WM_NCDESTROY:
        if (b) {
            SetWindowLongA(h, 0, 0);
            kit_free(b);
        }
        break;
    }
    return DefWindowProcA(h, m, w, l);
}

/* the owner is subclassed so the strip follows its size */
static LRESULT CALLBACK owner_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    HWND bw = (HWND)GetPropA(h, "kit.menubar");
    kbar *b = bw ? (kbar *)GetWindowLongA(bw, 0) : NULL;
    WNDPROC old = (WNDPROC)GetPropA(h, "kit.menuold");
    if (m == WM_SIZE && bw)
        MoveWindow(bw, 0, 0, LOWORD(l), BAR_H, TRUE);
    if (m == WM_NCDESTROY) {
        RemovePropA(h, "kit.menubar");
        RemovePropA(h, "kit.menuold");
        if (old)
            SetWindowLongA(h, GWL_WNDPROC, (LONG)old);
    }
    (void)b;
    return old ? CallWindowProcA(old, h, m, w, l) : DefWindowProcA(h, m, w, l);
}

void kit_menu_set(HWND w, HMENU bar)
{
    if (real()) {
        pSetMenu(w, bar);
        if (pDrawMenuBar)
            pDrawMenuBar(w);
        return;
    }
    kmenu *m = km(bar);
    if (!m)
        return;
    RECT r;
    GetClientRect(w, &r);
    HWND bw = CreateWindowExA(0, "KitMenuBar", "", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, r.right, BAR_H, w,
                              (HMENU)0xFFF0, kit_inst, NULL);
    kbar *b = kit_alloc(sizeof *b);
    b->menu = m;
    b->owner = w;
    b->hot = -1;
    SetWindowLongA(bw, 0, (LONG)b);
    layout_bar(bw, b);
    SetPropA(w, "kit.menubar", bw);
    SetPropA(w, "kit.menuold", (HANDLE)GetWindowLongA(w, GWL_WNDPROC));
    SetWindowLongA(w, GWL_WNDPROC, (LONG)owner_proc);
    /* the client area shrank: let the application lay itself out again */
    SendMessageA(w, WM_SIZE, SIZE_RESTORED, MAKELPARAM(r.right, r.bottom));
}

void kit_client_rect(HWND w, RECT *r)
{
    GetClientRect(w, r);
    if (GetPropA(w, "kit.menubar"))
        r->top += BAR_H;
}

/* ------------------------------------------------------------------ popups */
typedef struct {
    kmenu *menu;
    HWND wnd;
    int sel;
    int y[64], h[64];
    int width;
} kpop;

static int pop_item_at(kpop *p, int y)
{
    for (int i = 0; i < p->menu->n && i < 64; i++)
        if (y >= p->y[i] && y < p->y[i] + p->h[i])
            return i;
    return -1;
}

static void draw_text_parts(HDC dc, const char *t, RECT *r, UINT fmt)
{
    /* "Name\tShortcut": name left, shortcut right */
    char a[128];
    const char *tab = t;
    while (*tab && *tab != '\t')
        tab++;
    int n = (int)(tab - t) < 127 ? (int)(tab - t) : 127;
    memcpy(a, t, n);
    a[n] = 0;
    DrawTextA(dc, a, -1, r, fmt | DT_LEFT);
    if (*tab) {
        RECT rr = *r;
        rr.right -= 4;
        DrawTextA(dc, tab + 1, -1, &rr, (fmt & ~DT_LEFT) | DT_RIGHT);
    }
}

static LRESULT CALLBACK popup_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    kpop *p = (kpop *)GetWindowLongA(h, 0);
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        FillRect(dc, &r, GetSysColorBrush(COLOR_MENU));
        DrawEdge(dc, &r, EDGE_RAISED, BF_RECT);
        if (p) {
            HGDIOBJ of = SelectObject(dc, kit_font);
            SetBkMode(dc, TRANSPARENT);
            for (int i = 0; i < p->menu->n && i < 64; i++) {
                kmitem *it = &p->menu->items[i];
                RECT ir = { 3, p->y[i], r.right - 3, p->y[i] + p->h[i] };
                if (it->sep) {
                    RECT s = { 4, ir.top + 3, r.right - 4, ir.top + 5 };
                    DrawEdge(dc, &s, EDGE_ETCHED, BF_TOP);
                    continue;
                }
                BOOL hl = i == p->sel;
                if (hl)
                    FillRect(dc, &ir, GetSysColorBrush(COLOR_HIGHLIGHT));
                COLORREF col = it->disabled ? GetSysColor(COLOR_GRAYTEXT)
                                            : GetSysColor(hl ? COLOR_HIGHLIGHTTEXT : COLOR_MENUTEXT);
                if (it->disabled && !hl) {
                    RECT sh = ir;
                    OffsetRect(&sh, 1, 1);
                    sh.left += 18;
                    SetTextColor(dc, GetSysColor(COLOR_3DHILIGHT));
                    draw_text_parts(dc, it->text, &sh, DT_VCENTER | DT_SINGLELINE);
                }
                SetTextColor(dc, col);
                RECT tr = ir;
                tr.left += 18;
                tr.right -= 12;
                draw_text_parts(dc, it->text, &tr, DT_VCENTER | DT_SINGLELINE);
                if (it->checked) {
                    /* a check mark */
                    HPEN pen = CreatePen(PS_SOLID, 1, col);
                    HGDIOBJ op = SelectObject(dc, pen);
                    int cx = ir.left + 5, cy = ir.top + ITEM_H / 2;
                    for (int k = 0; k < 2; k++) {
                        MoveToEx(dc, cx, cy - 1 + k, NULL);
                        LineTo(dc, cx + 2, cy + 1 + k);
                        LineTo(dc, cx + 7, cy - 4 + k);
                    }
                    SelectObject(dc, op);
                    DeleteObject(pen);
                }
                if (it->sub) {
                    HBRUSH br = CreateSolidBrush(col);
                    HGDIOBJ ob = SelectObject(dc, br);
                    HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
                    POINT tri[3] = { { ir.right - 9, ir.top + 5 }, { ir.right - 5, ir.top + 9 },
                                     { ir.right - 9, ir.top + 13 } };
                    Polygon(dc, tri, 3);
                    SelectObject(dc, op);
                    SelectObject(dc, ob);
                    DeleteObject(br);
                }
            }
            SelectObject(dc, of);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    }
    return DefWindowProcA(h, m, w, l);
}

static HWND pop_open(kpop *p, HWND owner, int x, int y, int alt_x)
{
    SendMessageA(owner, WM_INITMENUPOPUP, (WPARAM)p->menu, 0);
    HDC dc = GetDC(NULL);
    HGDIOBJ of = SelectObject(dc, kit_font);
    int yy = 3, wmax = 80;
    for (int i = 0; i < p->menu->n && i < 64; i++) {
        kmitem *it = &p->menu->items[i];
        p->y[i] = yy;
        p->h[i] = it->sep ? SEP_H : ITEM_H;
        yy += p->h[i];
        if (!it->sep) {
            RECT r = { 0, 0, 0, 0 };
            char a[160];
            lstrcpynA(a, it->text, sizeof a);
            for (char *c = a; *c; c++)
                if (*c == '\t')
                    *c = ' ', c[1] = c[1] ? c[1] : 0;
            DrawTextA(dc, a, -1, &r, DT_CALCRECT | DT_SINGLELINE);
            int w = r.right + 18 + 24 + (it->sub ? 10 : 0);
            for (const char *c = it->text; *c; c++)
                if (*c == '\t')
                    w += 24;
            if (w > wmax)
                wmax = w;
        }
    }
    SelectObject(dc, of);
    ReleaseDC(NULL, dc);
    int w = wmax + 6, h = yy + 3;
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    if (x + w > sw)
        x = alt_x >= 0 ? alt_x - w : sw - w;
    if (x < 0)
        x = 0;
    if (y + h > sh)
        y = sh - h;
    if (y < 0)
        y = 0;
    p->width = w;
    p->sel = -1;
    p->wnd = CreateWindowExA(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, "KitMenuPopup", "", WS_POPUP, x, y, w, h, owner, NULL,
                             kit_inst, NULL);
    SetWindowLongA(p->wnd, 0, (LONG)p);
    ShowWindow(p->wnd, SW_SHOWNOACTIVATE);
    UpdateWindow(p->wnd);
    return p->wnd;
}

static int next_item(kmenu *m, int from, int dir)
{
    if (!m->n)
        return -1;
    int i = from;
    for (int k = 0; k < m->n; k++) {
        i = (i + dir + m->n) % m->n;
        if (!m->items[i].sep)
            return i;
    }
    return -1;
}

static int mnemonic(const char *t)
{
    for (; *t; t++)
        if (*t == '&' && t[1] && t[1] != '&')
            return (t[1] >= 'a' && t[1] <= 'z') ? t[1] - 32 : t[1];
    return 0;
}

/* result of a tracking session */
enum { TR_CANCEL = 0, TR_CHOSE, TR_LEFT, TR_RIGHT, TR_BARSWITCH };

/* modal tracking; `bar` (may be NULL) lets the pointer move to other top items */
static int track(kmenu *root, HWND owner, int x, int y, kbar *b, HWND bw, UINT *chosen, int *switch_to,
                 BOOL select_first)
{
    kpop stack[6];
    int depth = 1;
    memset(stack, 0, sizeof stack);
    stack[0].menu = root;
    pop_open(&stack[0], owner, x, y, -1);
    if (select_first) {
        stack[0].sel = next_item(root, -1, 1);
        InvalidateRect(stack[0].wnd, NULL, FALSE);
    }
    SetCapture(stack[0].wnd);
    int result = TR_CANCEL;
    *chosen = 0;
    BOOL moved = FALSE, button_down = GetKeyState(VK_LBUTTON) < 0;
    MSG m;
    for (;;) {
        if (!GetMessageA(&m, NULL, 0, 0)) {
            PostQuitMessage((int)m.wParam);
            break;
        }
        if (m.message >= WM_MOUSEFIRST && m.message <= WM_MOUSELAST && m.message != WM_MOUSEWHEEL) {
            POINT pt;
            GetCursorPos(&pt);
            /* which level is under the pointer? */
            int lvl = -1;
            for (int i = depth - 1; i >= 0; i--) {
                RECT r;
                GetWindowRect(stack[i].wnd, &r);
                if (PtInRect(&r, pt)) {
                    lvl = i;
                    break;
                }
            }
            if (lvl < 0 && b && bw) {
                POINT bp = pt;
                ScreenToClient(bw, &bp);
                RECT br;
                GetClientRect(bw, &br);
                if (PtInRect(&br, bp)) {
                    int hi = bar_hit(b, bp.x);
                    if (hi >= 0 && hi != b->hot && (m.message == WM_MOUSEMOVE || m.message == WM_LBUTTONDOWN)) {
                        *switch_to = hi;
                        result = TR_BARSWITCH;
                        break;
                    }
                    if (m.message == WM_LBUTTONDOWN && hi == b->hot) {
                        result = TR_CANCEL;
                        break;
                    }
                    continue;
                }
            }
            if (m.message == WM_MOUSEMOVE) {
                moved = TRUE;
                if (lvl >= 0) {
                    kpop *p = &stack[lvl];
                    POINT cp = pt;
                    ScreenToClient(p->wnd, &cp);
                    int it = pop_item_at(p, cp.y);
                    if (it >= 0 && p->menu->items[it].sep)
                        it = -1;
                    if (it != p->sel) {
                        p->sel = it;
                        InvalidateRect(p->wnd, NULL, FALSE);
                    }
                    /* close deeper levels that no longer belong, open a submenu */
                    while (depth > lvl + 1 && (it < 0 || stack[lvl + 1].menu != p->menu->items[it].sub)) {
                        DestroyWindow(stack[--depth].wnd);
                    }
                    if (it >= 0 && p->menu->items[it].sub && !p->menu->items[it].disabled && depth == lvl + 1 &&
                        depth < 6) {
                        RECT r;
                        GetWindowRect(p->wnd, &r);
                        stack[depth].menu = p->menu->items[it].sub;
                        pop_open(&stack[depth], owner, r.right - 3, r.top + p->y[it] - 3, r.left + 3);
                        depth++;
                        SetCapture(stack[0].wnd);
                    }
                }
                continue;
            }
            if (m.message == WM_LBUTTONDOWN || m.message == WM_RBUTTONDOWN) {
                if (lvl < 0) {
                    result = TR_CANCEL;
                    break;
                }
                button_down = TRUE;
                continue;
            }
            if (m.message == WM_LBUTTONUP || m.message == WM_RBUTTONUP) {
                if (lvl >= 0) {
                    kpop *p = &stack[lvl];
                    if (p->sel >= 0) {
                        kmitem *it = &p->menu->items[p->sel];
                        if (!it->sub && !it->sep && !it->disabled) {
                            *chosen = it->id;
                            result = TR_CHOSE;
                            break;
                        }
                    }
                } else if (moved && button_down) {
                    /* released outside after a press-drag-release from the strip */
                    result = TR_CANCEL;
                    break;
                }
                continue;
            }
            continue;
        }
        if (m.message == WM_KEYDOWN || m.message == WM_SYSKEYDOWN) {
            kpop *p = &stack[depth - 1];
            switch (m.wParam) {
            case VK_UP:
            case VK_DOWN:
                p->sel = next_item(p->menu, p->sel < 0 ? (m.wParam == VK_DOWN ? -1 : 0) : p->sel,
                                   m.wParam == VK_DOWN ? 1 : -1);
                InvalidateRect(p->wnd, NULL, FALSE);
                continue;
            case VK_RIGHT:
                if (p->sel >= 0 && p->menu->items[p->sel].sub && depth < 6) {
                    RECT r;
                    GetWindowRect(p->wnd, &r);
                    stack[depth].menu = p->menu->items[p->sel].sub;
                    pop_open(&stack[depth], owner, r.right - 3, r.top + p->y[p->sel] - 3, r.left + 3);
                    stack[depth].sel = next_item(stack[depth].menu, -1, 1);
                    depth++;
                    SetCapture(stack[0].wnd);
                    continue;
                }
                if (b) {
                    result = TR_RIGHT;
                    goto out;
                }
                continue;
            case VK_LEFT:
                if (depth > 1) {
                    DestroyWindow(stack[--depth].wnd);
                    continue;
                }
                if (b) {
                    result = TR_LEFT;
                    goto out;
                }
                continue;
            case VK_ESCAPE:
                if (depth > 1) {
                    DestroyWindow(stack[--depth].wnd);
                    continue;
                }
                result = TR_CANCEL;
                goto out;
            case VK_MENU:
            case VK_F10:
                result = TR_CANCEL;
                goto out;
            case VK_RETURN:
                if (p->sel >= 0) {
                    kmitem *it = &p->menu->items[p->sel];
                    if (it->sub) {
                        PostMessageA(m.hwnd, WM_KEYDOWN, VK_RIGHT, 0);
                        continue;
                    }
                    if (!it->disabled) {
                        *chosen = it->id;
                        result = TR_CHOSE;
                        goto out;
                    }
                }
                continue;
            default: {
                /* mnemonic letter */
                int key = (int)m.wParam;
                for (int i = 0; i < p->menu->n; i++) {
                    kmitem *it = &p->menu->items[i];
                    if (!it->sep && !it->disabled && mnemonic(it->text) == key) {
                        p->sel = i;
                        InvalidateRect(p->wnd, NULL, FALSE);
                        if (it->sub)
                            PostMessageA(m.hwnd, WM_KEYDOWN, VK_RIGHT, 0);
                        else {
                            *chosen = it->id;
                            result = TR_CHOSE;
                            goto out;
                        }
                        break;
                    }
                }
                continue;
            }
            }
        }
        if (m.message == WM_CHAR || m.message == WM_SYSCHAR || m.message == WM_KEYUP || m.message == WM_SYSKEYUP)
            continue;
        TranslateMessage(&m);
        DispatchMessageA(&m);
        if (!IsWindow(owner))
            break;
    }
out:
    ReleaseCapture();
    for (int i = depth - 1; i >= 0; i--)
        DestroyWindow(stack[i].wnd);
    return result;
}

static void open_from_bar(HWND bw, kbar *b, int idx, BOOL keyboard)
{
    UINT chosen = 0;
    for (;;) {
        if (idx < 0 || idx >= b->menu->n)
            break;
        kmitem *top = &b->menu->items[idx];
        b->hot = idx;
        InvalidateRect(bw, NULL, FALSE);
        UpdateWindow(bw);
        if (!top->sub) {
            if (!top->disabled)
                chosen = top->id;
            break;
        }
        POINT pt = { b->x[idx], BAR_H };
        ClientToScreen(bw, &pt);
        int sw = -1;
        int r = track(top->sub, b->owner, pt.x, pt.y, b, bw, &chosen, &sw, keyboard);
        if (r == TR_BARSWITCH) {
            idx = sw;
            continue;
        }
        if (r == TR_LEFT) {
            idx = (idx + b->menu->n - 1) % b->menu->n;
            keyboard = TRUE;
            continue;
        }
        if (r == TR_RIGHT) {
            idx = (idx + 1) % b->menu->n;
            keyboard = TRUE;
            continue;
        }
        break;
    }
    b->hot = -1;
    InvalidateRect(bw, NULL, FALSE);
    if (chosen)
        PostMessageA(b->owner, WM_COMMAND, MAKEWPARAM(chosen, 0), 0);
}

UINT kit_menu_track(HMENU popup, HWND owner, int sx, int sy)
{
    if (real())
        return (UINT)pTrackPopupMenu(popup, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN, sx, sy, 0, owner, NULL);
    kmenu *m = km(popup);
    if (!m)
        return 0;
    UINT chosen = 0;
    int sw;
    track(m, owner, sx, sy, NULL, NULL, &chosen, &sw, FALSE);
    return chosen;
}

BOOL kit_menu_translate(MSG *m)
{
    if (real())
        return FALSE;
    if (m->message != WM_SYSKEYDOWN && !(m->message == WM_KEYDOWN && m->wParam == VK_F10))
        return FALSE;
    HWND top = m->hwnd;
    while (top && (GetWindowLongA(top, GWL_STYLE) & WS_CHILD))
        top = GetParent(top);
    if (!top)
        return FALSE;
    HWND bw = (HWND)GetPropA(top, "kit.menubar");
    kbar *b = bw ? (kbar *)GetWindowLongA(bw, 0) : NULL;
    if (!b)
        return FALSE;
    if (m->wParam == VK_F10) {
        open_from_bar(bw, b, 0, TRUE);
        return TRUE;
    }
    int key = (int)m->wParam;
    for (int i = 0; i < b->menu->n; i++)
        if (mnemonic(b->menu->items[i].text) == key) {
            open_from_bar(bw, b, i, TRUE);
            return TRUE;
        }
    return FALSE;
}

void kitmenu_register(void)
{
    resolve();
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = bar_proc;
    wc.hInstance = kit_inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.lpszClassName = "KitMenuBar";
    wc.cbWndExtra = 4;
    RegisterClassA(&wc);
    wc.lpfnWndProc = popup_proc;
    wc.lpszClassName = "KitMenuPopup";
    wc.style = CS_SAVEBITS;
    RegisterClassA(&wc);
}
