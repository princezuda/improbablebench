/* Application kit: KitTree, a tree view drawn with GDI: dotted connecting
 * lines, +/- boxes, icons, selection, lazy expansion (KTN_EXPANDING lets
 * the owner fill children on demand), keyboard navigation, scroll bars and
 * the mouse wheel. Events reach the parent as WM_NOTIFY (kt_notify). */
#include "kit.h"

#define TROWH 18
#define INDENT 19

typedef struct {
    kt_node root;               /* invisible; its children are the top level */
    kt_node *sel, *drop;
    int sx, sy;
    BOOL has_focus;
    char typebuf[32];
    DWORD typetime;
} ktree;

static ktree *kt(HWND h) { return (ktree *)GetWindowLongA(h, 0); }

static void tnotify(HWND h, int code, kt_node *n, UINT key)
{
    kt_notify nm;
    memset(&nm, 0, sizeof nm);
    nm.hdr.hwndFrom = h;
    nm.hdr.idFrom = GetWindowLongA(h, GWL_ID);
    nm.hdr.code = code;
    nm.node = n;
    nm.key = key;
    GetCursorPos(&nm.pt);
    SendMessageA(GetParent(h), WM_NOTIFY, nm.hdr.idFrom, (LPARAM)&nm);
}

/* visible-order traversal */
static kt_node *next_visible(kt_node *n)
{
    if (n->expanded && n->child)
        return n->child;
    while (n) {
        if (n->next)
            return n->next;
        n = n->parent;
        if (n && !n->parent)
            return NULL;    /* reached the invisible root */
    }
    return NULL;
}

static int depth_of(kt_node *n)
{
    int d = 0;
    while (n->parent && n->parent->parent) {
        d++;
        n = n->parent;
    }
    return d;
}

static int count_visible(ktree *t)
{
    int c = 0;
    for (kt_node *n = t->root.child; n; n = next_visible(n))
        c++;
    return c;
}

static int index_of(ktree *t, kt_node *x)
{
    int i = 0;
    for (kt_node *n = t->root.child; n; n = next_visible(n), i++)
        if (n == x)
            return i;
    return -1;
}

static kt_node *at_index(ktree *t, int i)
{
    kt_node *n = t->root.child;
    while (n && i-- > 0)
        n = next_visible(n);
    return n;
}

static int max_width(HWND h, ktree *t)
{
    HDC dc = GetDC(h);
    HGDIOBJ of = SelectObject(dc, kit_font);
    int w = 0;
    for (kt_node *n = t->root.child; n; n = next_visible(n)) {
        SIZE sz;
        GetTextExtentPoint32A(dc, n->text, lstrlenA(n->text), &sz);
        int x = 4 + depth_of(n) * INDENT + INDENT + 20 + sz.cx + 8;
        if (x > w)
            w = x;
    }
    SelectObject(dc, of);
    ReleaseDC(h, dc);
    return w;
}

static void kt_update_scroll(HWND h, ktree *t)
{
    RECT r;
    GetClientRect(h, &r);
    int ch = count_visible(t) * TROWH, cw = max_width(h, t);
    int maxy = ch - r.bottom, maxx = cw - r.right;
    if (maxy < 0) maxy = 0;
    if (maxx < 0) maxx = 0;
    if (t->sy > maxy) t->sy = maxy;
    if (t->sx > maxx) t->sx = maxx;
    if (t->sy < 0) t->sy = 0;
    if (t->sx < 0) t->sx = 0;
    SCROLLINFO si;
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SIF_ALL;
    BOOL nv = ch > r.bottom, nh = cw > r.right;
    ShowScrollBar(h, SB_VERT, nv);
    ShowScrollBar(h, SB_HORZ, nh);
    if (nv) {
        si.nMax = ch - 1;
        si.nPage = r.bottom;
        si.nPos = t->sy;
        SetScrollInfo(h, SB_VERT, &si, TRUE);
    }
    if (nh) {
        si.nMax = cw - 1;
        si.nPage = r.right;
        si.nPos = t->sx;
        SetScrollInfo(h, SB_HORZ, &si, TRUE);
    }
}

static void dotted(HDC dc, int x0, int y0, int x1, int y1)
{
    COLORREF c = GetSysColor(COLOR_GRAYTEXT);
    if (y0 == y1)
        for (int x = x0 + ((x0 + y0) & 1); x <= x1; x += 2)
            SetPixel(dc, x, y0, c);
    else
        for (int y = y0 + ((x0 + y0) & 1); y <= y1; y += 2)
            SetPixel(dc, x0, y, c);
}

static void kt_paint(HWND h, ktree *t)
{
    PAINTSTRUCT ps;
    HDC wdc = BeginPaint(h, &ps);
    RECT cr;
    GetClientRect(h, &cr);
    HDC dc = CreateCompatibleDC(wdc);
    HBITMAP bm = CreateCompatibleBitmap(wdc, cr.right > 0 ? cr.right : 1, cr.bottom > 0 ? cr.bottom : 1);
    HGDIOBJ ob = SelectObject(dc, bm);
    FillRect(dc, &cr, GetSysColorBrush(COLOR_WINDOW));
    HGDIOBJ of = SelectObject(dc, kit_font);
    SetBkMode(dc, TRANSPARENT);
    int i = 0;
    for (kt_node *n = t->root.child; n; n = next_visible(n), i++) {
        int y = i * TROWH - t->sy;
        if (y > cr.bottom)
            break;
        if (y + TROWH < 0)
            continue;
        int d = depth_of(n);
        int x = 4 + d * INDENT - t->sx;
        int mid = y + TROWH / 2, cx = x + INDENT / 2;
        /* connecting lines: ancestors that have later siblings */
        kt_node *a = n->parent;
        for (int k = d - 1; k >= 0; k--, a = a->parent)
            if (a->next)
                dotted(dc, 4 + k * INDENT - t->sx + INDENT / 2, y, 4 + k * INDENT - t->sx + INDENT / 2, y + TROWH);
        dotted(dc, cx, (n->parent == &t->root && n == t->root.child) ? mid : y, cx, n->next ? y + TROWH : mid);
        dotted(dc, cx, mid, x + INDENT, mid);
        if (n->has_children && (n->child || !n->loaded)) {
            RECT b = { cx - 4, mid - 4, cx + 5, mid + 5 };
            FillRect(dc, &b, GetSysColorBrush(COLOR_WINDOW));
            FrameRect(dc, &b, GetSysColorBrush(COLOR_GRAYTEXT));
            HPEN p = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_WINDOWTEXT));
            HGDIOBJ op = SelectObject(dc, p);
            MoveToEx(dc, cx - 2, mid, NULL);
            LineTo(dc, cx + 3, mid);
            if (!n->expanded) {
                MoveToEx(dc, cx, mid - 2, NULL);
                LineTo(dc, cx, mid + 3);
            }
            SelectObject(dc, op);
            DeleteObject(p);
        }
        int ix = x + INDENT + 1;
        kit_draw_icon(dc, ix, y + 1, 16, n->expanded && n->icon_open >= 0 ? n->icon_open : n->icon);
        SIZE sz;
        GetTextExtentPoint32A(dc, n->text, lstrlenA(n->text), &sz);
        RECT tr = { ix + 19, y + 1, ix + 19 + sz.cx + 4, y + TROWH - 1 };
        BOOL sel = n == t->sel || n == t->drop;
        if (sel) {
            BOOL act = t->has_focus || n == t->drop;
            FillRect(dc, &tr, GetSysColorBrush(act ? COLOR_HIGHLIGHT : COLOR_BTNFACE));
            SetTextColor(dc, GetSysColor(act ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT));
        } else
            SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
        TextOutA(dc, tr.left + 2, y + 2, n->text, lstrlenA(n->text));
        if (n == t->sel && t->has_focus)
            DrawFocusRect(dc, &tr);
    }
    SelectObject(dc, of);
    BitBlt(wdc, 0, 0, cr.right, cr.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, ob);
    DeleteObject(bm);
    DeleteDC(dc);
    EndPaint(h, &ps);
}

void kittree_ensure_visible(HWND h, kt_node *n)
{
    ktree *t = kt(h);
    if (!t || !n)
        return;
    for (kt_node *p = n->parent; p && p != &t->root; p = p->parent)
        if (!p->expanded)
            kittree_expand(h, p, TRUE);
    int i = index_of(t, n);
    RECT r;
    GetClientRect(h, &r);
    if (i * TROWH < t->sy)
        t->sy = i * TROWH;
    else if ((i + 1) * TROWH > t->sy + r.bottom)
        t->sy = (i + 1) * TROWH - r.bottom;
    kt_update_scroll(h, t);
    InvalidateRect(h, NULL, FALSE);
}

void kittree_select(HWND h, kt_node *n)
{
    ktree *t = kt(h);
    if (!t || t->sel == n)
        return;
    t->sel = n;
    kittree_ensure_visible(h, n);
    InvalidateRect(h, NULL, FALSE);
    tnotify(h, KTN_SELCHANGE, n, 0);
}

void kittree_expand(HWND h, kt_node *n, BOOL on)
{
    ktree *t = kt(h);
    if (!t || !n || n == &t->root)
        return;
    if (on && !n->loaded) {
        n->loaded = 1;
        tnotify(h, KTN_EXPANDING, n, 0);
    }
    if (on && !n->child)
        n->has_children = 0;
    n->expanded = (BYTE)(on && n->child);
    /* a collapsed ancestor of the selection takes the selection */
    if (!on && t->sel) {
        for (kt_node *p = t->sel->parent; p; p = p->parent)
            if (p == n) {
                t->sel = n;
                tnotify(h, KTN_SELCHANGE, n, 0);
                break;
            }
    }
    kt_update_scroll(h, t);
    InvalidateRect(h, NULL, FALSE);
}

kt_node *kittree_hit(HWND h, int x, int y)
{
    ktree *t = kt(h);
    if (!t || y < 0)
        return NULL;
    return at_index(t, (y + t->sy) / TROWH);
}

static void kt_scroll_to(HWND h, ktree *t, int bar, int pos)
{
    if (bar == SB_VERT)
        t->sy = pos;
    else
        t->sx = pos;
    kt_update_scroll(h, t);
    InvalidateRect(h, NULL, FALSE);
}

static LRESULT CALLBACK kittree_proc(HWND h, UINT m, WPARAM w, LPARAM lp)
{
    ktree *t = kt(h);
    switch (m) {
    case WM_NCCREATE:
        t = kit_alloc(sizeof *t);
        t->root.expanded = 1;
        t->root.loaded = 1;
        SetWindowLongA(h, 0, (LONG)t);
        break;
    case WM_NCDESTROY:
        if (t) {
            kittree_clear(h);
            kit_free(t);
            SetWindowLongA(h, 0, 0);
        }
        break;
    case WM_SIZE:
        kt_update_scroll(h, t);
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        kt_paint(h, t);
        return 0;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        t->has_focus = m == WM_SETFOCUS;
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTARROWS | DLGC_WANTCHARS;
    case WM_VSCROLL:
    case WM_HSCROLL: {
        int bar = m == WM_VSCROLL ? SB_VERT : SB_HORZ;
        SCROLLINFO si;
        memset(&si, 0, sizeof si);
        si.cbSize = sizeof si;
        si.fMask = SIF_ALL;
        GetScrollInfo(h, bar, &si);
        int pos = bar == SB_VERT ? t->sy : t->sx;
        switch (LOWORD(w)) {
        case SB_LINEUP: pos -= TROWH; break;
        case SB_LINEDOWN: pos += TROWH; break;
        case SB_PAGEUP: pos -= (int)si.nPage; break;
        case SB_PAGEDOWN: pos += (int)si.nPage; break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: pos = si.nTrackPos ? si.nTrackPos : (short)HIWORD(w); break;
        case SB_TOP: pos = 0; break;
        case SB_BOTTOM: pos = si.nMax; break;
        default: return 0;
        }
        kt_scroll_to(h, t, bar, pos);
        return 0;
    }
    case WM_MOUSEWHEEL:
        kt_scroll_to(h, t, SB_VERT, t->sy - (short)HIWORD(w) / WHEEL_DELTA * 3 * TROWH);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        SetFocus(h);
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        kt_node *n = kittree_hit(h, x, y);
        if (!n)
            return 0;
        int bx = 4 + depth_of(n) * INDENT - t->sx;
        if (m != WM_RBUTTONDOWN && x >= bx && x < bx + INDENT && n->has_children) {
            kittree_expand(h, n, !n->expanded);
            return 0;
        }
        kittree_select(h, n);
        if (m == WM_LBUTTONDBLCLK) {
            if (n->has_children)
                kittree_expand(h, n, !n->expanded);
            tnotify(h, KTN_ACTIVATE, n, 0);
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        kt_node *n = kittree_hit(h, (short)LOWORD(lp), (short)HIWORD(lp));
        if (n)
            tnotify(h, KTN_RCLICK, n, 0);
        return 0;
    }
    case WM_KEYDOWN: {
        kt_node *s = t->sel;
        if (!s) {
            if (t->root.child)
                kittree_select(h, t->root.child);
            return 0;
        }
        int i = index_of(t, s);
        RECT r;
        GetClientRect(h, &r);
        int page = r.bottom / TROWH > 1 ? r.bottom / TROWH - 1 : 1;
        kt_node *to = NULL;
        switch (w) {
        case VK_UP: to = i > 0 ? at_index(t, i - 1) : NULL; break;
        case VK_DOWN: to = next_visible(s); break;
        case VK_PRIOR: to = at_index(t, i - page < 0 ? 0 : i - page); break;
        case VK_NEXT: {
            int c = count_visible(t);
            to = at_index(t, i + page >= c ? c - 1 : i + page);
            break;
        }
        case VK_HOME: to = t->root.child; break;
        case VK_END: to = at_index(t, count_visible(t) - 1); break;
        case VK_RIGHT:
            if (s->has_children && !s->expanded)
                kittree_expand(h, s, TRUE);
            else if (s->expanded && s->child)
                to = s->child;
            break;
        case VK_LEFT:
            if (s->expanded)
                kittree_expand(h, s, FALSE);
            else if (s->parent && s->parent != &t->root)
                to = s->parent;
            break;
        case VK_ADD:
            kittree_expand(h, s, TRUE);
            break;
        case VK_SUBTRACT:
            kittree_expand(h, s, FALSE);
            break;
        case VK_RETURN:
            tnotify(h, KTN_ACTIVATE, s, 0);
            break;
        default:
            tnotify(h, KTN_KEYDOWN, s, (UINT)w);
            break;
        }
        if (to)
            kittree_select(h, to);
        return 0;
    }
    case WM_CHAR: {
        if (w < 33)
            return 0;
        DWORD now = GetTickCount();
        if (now - t->typetime > 900)
            t->typebuf[0] = 0;
        t->typetime = now;
        int bl = lstrlenA(t->typebuf);
        if (bl < (int)sizeof t->typebuf - 1) {
            t->typebuf[bl] = (char)w;
            t->typebuf[++bl] = 0;
        }
        kt_node *start = t->sel ? (bl == 1 ? next_visible(t->sel) : t->sel) : t->root.child;
        for (int pass = 0; pass < 2; pass++) {
            for (kt_node *n = start; n; n = next_visible(n))
                if (!kit_strnicmp(n->text, t->typebuf, bl)) {
                    kittree_select(h, n);
                    return 0;
                }
            start = t->root.child;
        }
        return 0;
    }
    }
    return DefWindowProcA(h, m, w, lp);
}

void kittree_register(void)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = kittree_proc;
    wc.hInstance = kit_inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.lpszClassName = "KitTree";
    wc.cbWndExtra = 4;
    RegisterClassA(&wc);
}

HWND kittree_create(HWND parent, int id, DWORD style)
{
    return CreateWindowExA(WS_EX_CLIENTEDGE, "KitTree", "", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | WS_HSCROLL | style,
                           0, 0, 10, 10, parent, (HMENU)(INT_PTR)id, kit_inst, NULL);
}

kt_node *kittree_add(HWND h, kt_node *parent, const char *text, int icon, int icon_open, LPARAM data,
                     BOOL has_children)
{
    ktree *t = kt(h);
    if (!t)
        return NULL;
    if (!parent)
        parent = &t->root;
    kt_node *n = kit_alloc(sizeof *n);
    n->text = kit_strdup(text);
    n->icon = icon;
    n->icon_open = icon_open;
    n->data = data;
    n->parent = parent;
    n->has_children = (BYTE)has_children;
    n->loaded = !has_children;
    if (!parent->child)
        parent->child = n;
    else {
        kt_node *c = parent->child;
        while (c->next)
            c = c->next;
        c->next = n;
    }
    parent->has_children = 1;
    return n;
}

static void free_subtree(kt_node *n)
{
    kt_node *c = n->child;
    while (c) {
        kt_node *nx = c->next;
        free_subtree(c);
        kit_free(c->text);
        kit_free(c);
        c = nx;
    }
    n->child = NULL;
}

static BOOL contains(kt_node *root, kt_node *x)
{
    for (; x; x = x->parent)
        if (x == root)
            return TRUE;
    return FALSE;
}

void kittree_delete_children(HWND h, kt_node *n)
{
    ktree *t = kt(h);
    if (!t)
        return;
    if (!n)
        n = &t->root;
    if (t->sel && t->sel != n && contains(n, t->sel))
        t->sel = n == &t->root ? NULL : n;
    if (t->drop && contains(n, t->drop))
        t->drop = NULL;
    free_subtree(n);
    n->loaded = 0;
    n->expanded = n == &t->root;
    kt_update_scroll(h, t);
    InvalidateRect(h, NULL, FALSE);
}

void kittree_delete(HWND h, kt_node *n)
{
    ktree *t = kt(h);
    if (!t || !n || n == &t->root)
        return;
    kt_node *p = n->parent;
    if (t->sel && contains(n, t->sel))
        t->sel = p == &t->root ? NULL : p;
    if (t->drop && contains(n, t->drop))
        t->drop = NULL;
    if (p->child == n)
        p->child = n->next;
    else
        for (kt_node *c = p->child; c; c = c->next)
            if (c->next == n) {
                c->next = n->next;
                break;
            }
    free_subtree(n);
    kit_free(n->text);
    kit_free(n);
    kt_update_scroll(h, t);
    InvalidateRect(h, NULL, FALSE);
}

void kittree_clear(HWND h)
{
    ktree *t = kt(h);
    if (!t)
        return;
    free_subtree(&t->root);
    t->sel = t->drop = NULL;
    t->sx = t->sy = 0;
    InvalidateRect(h, NULL, FALSE);
}

kt_node *kittree_selected(HWND h)
{
    ktree *t = kt(h);
    return t ? t->sel : NULL;
}

kt_node *kittree_root(HWND h)
{
    ktree *t = kt(h);
    return t ? &t->root : NULL;
}

void kittree_set_text(HWND h, kt_node *n, const char *text)
{
    if (!n)
        return;
    kit_free(n->text);
    n->text = kit_strdup(text);
    InvalidateRect(h, NULL, FALSE);
}

void kittree_set_drophilite(HWND h, kt_node *n)
{
    ktree *t = kt(h);
    if (t && t->drop != n) {
        t->drop = n;
        InvalidateRect(h, NULL, FALSE);
        UpdateWindow(h);
    }
}

void kittree_redraw(HWND h)
{
    ktree *t = kt(h);
    if (t) {
        kt_update_scroll(h, t);
        InvalidateRect(h, NULL, FALSE);
    }
}

void kittree_sort_children(HWND h, kt_node *n)
{
    ktree *t = kt(h);
    if (!t)
        return;
    if (!n)
        n = &t->root;
    /* insertion sort on the sibling list */
    kt_node *sorted = NULL;
    kt_node *c = n->child;
    while (c) {
        kt_node *nx = c->next;
        kt_node **pp = &sorted;
        while (*pp && kit_stricmp((*pp)->text, c->text) <= 0)
            pp = &(*pp)->next;
        c->next = *pp;
        *pp = c;
        c = nx;
    }
    n->child = sorted;
    InvalidateRect(h, NULL, FALSE);
}
