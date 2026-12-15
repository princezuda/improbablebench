/* Application kit: KitEdit, a single-line edit control used when the
 * system Edit class does not work, and kit_edit_keys() which makes either
 * kind report Enter and Escape to its parent (KITEN_RETURN / KITEN_ESCAPE
 * as WM_COMMAND notification codes). */
#include "kit.h"


typedef struct {
    char *t;
    int len, cap, limit;
    int caret, anchor;
    int scroll;                /* pixels hidden on the left */
    HFONT font;
    BOOL focus, readonly, drag;
} kedit;

static kedit *ke(HWND h) { return (kedit *)GetWindowLongA(h, 0); }

static void ke_notify(HWND h, int code)
{
    HWND p = GetParent(h);
    if (p)
        SendMessageA(p, WM_COMMAND, MAKEWPARAM(GetWindowLongA(h, GWL_ID), code), (LPARAM)h);
}

static int ke_textx(HWND h, kedit *e, int pos)
{
    HDC dc = GetDC(h);
    HGDIOBJ of = SelectObject(dc, e->font ? e->font : kit_font);
    SIZE sz = { 0, 0 };
    if (pos > 0)
        GetTextExtentPoint32A(dc, e->t, pos, &sz);
    SelectObject(dc, of);
    ReleaseDC(h, dc);
    return sz.cx;
}

static int ke_hit(HWND h, kedit *e, int x)
{
    x += e->scroll - 2;
    HDC dc = GetDC(h);
    HGDIOBJ of = SelectObject(dc, e->font ? e->font : kit_font);
    int best = e->len, prev = 0;
    for (int i = 1; i <= e->len; i++) {
        SIZE sz;
        GetTextExtentPoint32A(dc, e->t, i, &sz);
        if (sz.cx > x) {
            best = (x - prev < sz.cx - x) ? i - 1 : i;
            break;
        }
        prev = sz.cx;
    }
    if (x <= 0)
        best = 0;
    SelectObject(dc, of);
    ReleaseDC(h, dc);
    return best;
}

static void ke_caret(HWND h, kedit *e)
{
    RECT r;
    GetClientRect(h, &r);
    int cx = ke_textx(h, e, e->caret);
    int w = r.right - 4;
    if (cx - e->scroll > w)
        e->scroll = cx - w + w / 4;
    if (cx - e->scroll < 0)
        e->scroll = cx - w / 4 < 0 ? 0 : cx - w / 4;
    if (e->focus)
        SetCaretPos(2 + cx - e->scroll, (r.bottom - 14) / 2);
    InvalidateRect(h, NULL, TRUE);
}

static void ke_setsel(HWND h, kedit *e, int a, int c)
{
    if (a < 0) a = 0;
    if (c < 0) c = e->len;
    if (a > e->len) a = e->len;
    if (c > e->len) c = e->len;
    e->anchor = a;
    e->caret = c;
    ke_caret(h, e);
}

static BOOL ke_reserve(kedit *e, int n)
{
    if (n + 1 <= e->cap)
        return TRUE;
    int nc = (n + 64) * 2;
    char *nt = kit_realloc(e->t, nc);
    if (!nt)
        return FALSE;
    e->t = nt;
    e->cap = nc;
    return TRUE;
}

/* replace the selection with s (length n) */
static void ke_replace(HWND h, kedit *e, const char *s, int n, BOOL notify)
{
    int a = e->anchor < e->caret ? e->anchor : e->caret, b = e->anchor < e->caret ? e->caret : e->anchor;
    int newlen = e->len - (b - a) + n;
    if (e->limit && newlen > e->limit) {
        n -= newlen - e->limit;
        if (n < 0)
            n = 0;
        newlen = e->len - (b - a) + n;
        MessageBeep(0);
    }
    if (!ke_reserve(e, newlen))
        return;
    memmove(e->t + a + n, e->t + b, e->len - b + 1);
    memcpy(e->t + a, s, n);
    e->len = newlen;
    e->anchor = e->caret = a + n;
    ke_caret(h, e);
    if (notify)
        ke_notify(h, EN_CHANGE);
}

static void ke_copy(HWND h, kedit *e)
{
    int a = e->anchor < e->caret ? e->anchor : e->caret, b = e->anchor < e->caret ? e->caret : e->anchor;
    if (a == b || !OpenClipboard(h))
        return;
    EmptyClipboard();
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, b - a + 1);
    if (g) {
        char *p = GlobalLock(g);
        memcpy(p, e->t + a, b - a);
        p[b - a] = 0;
        GlobalUnlock(g);
        SetClipboardData(CF_TEXT, g);
    }
    CloseClipboard();
}

static void ke_paste(HWND h, kedit *e)
{
    if (e->readonly || !OpenClipboard(h))
        return;
    HGLOBAL g = GetClipboardData(CF_TEXT);
    if (g) {
        const char *p = GlobalLock(g);
        if (p) {
            int n = 0;
            while (p[n] && p[n] != '\r' && p[n] != '\n')
                n++;
            ke_replace(h, e, p, n, TRUE);
            GlobalUnlock(g);
        }
    }
    CloseClipboard();
}

static LRESULT CALLBACK kitedit_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    kedit *e = ke(h);
    switch (m) {
    case WM_NCCREATE: {
        e = kit_alloc(sizeof *e);
        SetWindowLongA(h, 0, (LONG)e);
        CREATESTRUCTA *cs = (CREATESTRUCTA *)l;
        e->readonly = (cs->style & ES_READONLY) != 0;
        const char *t = cs->lpszName ? cs->lpszName : "";
        e->len = lstrlenA(t);
        ke_reserve(e, e->len);
        memcpy(e->t, t, e->len + 1);
        break;
    }
    case WM_NCDESTROY:
        if (e) {
            kit_free(e->t);
            kit_free(e);
            SetWindowLongA(h, 0, 0);
        }
        break;
    case WM_SETTEXT: {
        const char *t = l ? (const char *)l : "";
        e->len = lstrlenA(t);
        ke_reserve(e, e->len);
        memcpy(e->t, t, e->len + 1);
        e->caret = e->anchor = 0;
        e->scroll = 0;
        ke_caret(h, e);
        ke_notify(h, EN_CHANGE);
        return TRUE;
    }
    case WM_GETTEXT: {
        int n = (int)w;
        if (n <= 0)
            return 0;
        int c = e->len < n - 1 ? e->len : n - 1;
        memcpy((char *)l, e->t, c);
        ((char *)l)[c] = 0;
        return c;
    }
    case WM_GETTEXTLENGTH:
        return e->len;
    case WM_SETFONT:
        e->font = (HFONT)w;
        if (l)
            InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_GETFONT:
        return (LRESULT)e->font;
    case WM_GETDLGCODE:
        return DLGC_WANTCHARS | DLGC_WANTARROWS | DLGC_HASSETSEL;
    case WM_SETFOCUS: {
        e->focus = TRUE;
        RECT r;
        GetClientRect(h, &r);
        CreateCaret(h, NULL, 1, 14);
        ShowCaret(h);
        ke_caret(h, e);
        ke_notify(h, EN_SETFOCUS);
        return 0;
    }
    case WM_KILLFOCUS:
        e->focus = FALSE;
        DestroyCaret();
        InvalidateRect(h, NULL, TRUE);
        ke_notify(h, EN_KILLFOCUS);
        return 0;
    case WM_ENABLE:
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        BOOL en = IsWindowEnabled(h);
        FillRect(dc, &r, GetSysColorBrush(en && !e->readonly ? COLOR_WINDOW : COLOR_BTNFACE));
        HGDIOBJ of = SelectObject(dc, e->font ? e->font : kit_font);
        SetBkMode(dc, TRANSPARENT);
        int y = (r.bottom - 14) / 2 - 1;
        int a = e->anchor < e->caret ? e->anchor : e->caret, b = e->anchor < e->caret ? e->caret : e->anchor;
        SetTextColor(dc, GetSysColor(en ? COLOR_WINDOWTEXT : COLOR_GRAYTEXT));
        TextOutA(dc, 2 - e->scroll, y, e->t, e->len);
        if (e->focus && a != b) {
            SIZE s1 = { 0, 0 }, s2;
            if (a)
                GetTextExtentPoint32A(dc, e->t, a, &s1);
            GetTextExtentPoint32A(dc, e->t, b, &s2);
            RECT sr = { 2 - e->scroll + s1.cx, y, 2 - e->scroll + s2.cx, y + 16 };
            FillRect(dc, &sr, GetSysColorBrush(COLOR_HIGHLIGHT));
            SetTextColor(dc, GetSysColor(COLOR_HIGHLIGHTTEXT));
            TextOutA(dc, sr.left, y, e->t + a, b - a);
        }
        SelectObject(dc, of);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_LBUTTONDOWN: {
        SetFocus(h);
        int p = ke_hit(h, e, (short)LOWORD(l));
        if (w & MK_SHIFT)
            ke_setsel(h, e, e->anchor, p);
        else
            ke_setsel(h, e, p, p);
        e->drag = TRUE;
        SetCapture(h);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (e->drag)
            ke_setsel(h, e, e->anchor, ke_hit(h, e, (short)LOWORD(l)));
        return 0;
    case WM_LBUTTONUP:
        if (e->drag) {
            e->drag = FALSE;
            ReleaseCapture();
        }
        return 0;
    case WM_LBUTTONDBLCLK:
        ke_setsel(h, e, 0, e->len);
        return 0;
    case WM_KEYDOWN: {
        BOOL shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0;
        int c = e->caret;
        switch (w) {
        case VK_LEFT:
            if (ctrl) {
                while (c > 0 && e->t[c - 1] == ' ') c--;
                while (c > 0 && e->t[c - 1] != ' ') c--;
            } else if (c > 0)
                c--;
            break;
        case VK_RIGHT:
            if (ctrl) {
                while (c < e->len && e->t[c] != ' ') c++;
                while (c < e->len && e->t[c] == ' ') c++;
            } else if (c < e->len)
                c++;
            break;
        case VK_HOME: c = 0; break;
        case VK_END: c = e->len; break;
        case VK_DELETE:
            if (e->readonly)
                return 0;
            if (shift) {
                ke_copy(h, e);
                ke_replace(h, e, "", 0, TRUE);
                return 0;
            }
            if (e->anchor == e->caret && e->caret < e->len)
                e->anchor = e->caret + 1;
            ke_replace(h, e, "", 0, TRUE);
            return 0;
        case VK_INSERT:
            if (ctrl)
                ke_copy(h, e);
            else if (shift)
                ke_paste(h, e);
            return 0;
        case VK_RETURN:
            ke_notify(h, KITEN_RETURN);
            return 0;
        case VK_ESCAPE:
            ke_notify(h, KITEN_ESCAPE);
            return 0;
        default:
            return 0;
        }
        ke_setsel(h, e, shift ? e->anchor : c, c);
        return 0;
    }
    case WM_CHAR: {
        BOOL ctrl = GetKeyState(VK_CONTROL) < 0;
        if (w == 1 && ctrl) {           /* Ctrl+A */
            ke_setsel(h, e, 0, e->len);
            return 0;
        }
        if (w == 3) {
            ke_copy(h, e);
            return 0;
        }
        if (w == 22) {
            ke_paste(h, e);
            return 0;
        }
        if (w == 24) {
            ke_copy(h, e);
            if (!e->readonly)
                ke_replace(h, e, "", 0, TRUE);
            return 0;
        }
        if (e->readonly)
            return 0;
        if (w == 8) {
            if (e->anchor == e->caret && e->caret > 0)
                e->anchor = e->caret - 1;
            ke_replace(h, e, "", 0, TRUE);
            return 0;
        }
        if (w < 32 || w == 127)
            return 0;
        char c = (char)w;
        ke_replace(h, e, &c, 1, TRUE);
        return 0;
    }
    case EM_SETSEL:
        ke_setsel(h, e, (int)w, (int)l);
        return 0;
    case EM_GETSEL: {
        int a = e->anchor < e->caret ? e->anchor : e->caret, b = e->anchor < e->caret ? e->caret : e->anchor;
        if (w)
            *(DWORD *)w = a;
        if (l)
            *(DWORD *)l = b;
        return MAKELONG(a, b);
    }
    case EM_REPLACESEL: {
        const char *s = l ? (const char *)l : "";
        ke_replace(h, e, s, lstrlenA(s), TRUE);
        return 0;
    }
    case EM_LIMITTEXT:
        e->limit = (int)w;
        return 0;
    case EM_SETREADONLY:
        e->readonly = (BOOL)w;
        InvalidateRect(h, NULL, TRUE);
        return TRUE;
    case EM_GETLINECOUNT:
        return 1;
    case EM_GETMODIFY:
        return 0;
    case WM_COPY:
        ke_copy(h, e);
        return 0;
    case WM_CUT:
        ke_copy(h, e);
        if (!e->readonly)
            ke_replace(h, e, "", 0, TRUE);
        return 0;
    case WM_PASTE:
        ke_paste(h, e);
        return 0;
    case WM_CLEAR:
        if (!e->readonly)
            ke_replace(h, e, "", 0, TRUE);
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

void kitedit_register(void)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = kitedit_proc;
    wc.hInstance = kit_inst;
    wc.hCursor = LoadCursorA(NULL, IDC_IBEAM);
    wc.lpszClassName = "KitEdit";
    wc.cbWndExtra = 4;
    RegisterClassA(&wc);
}

const char *kit_edit_class(void)
{
    static const char *cls;
    if (!cls) {
        cls = "KitEdit";
        if (!GetEnvironmentVariableA("INF_KIT_EDIT", NULL, 0)) {
            HWND t = CreateWindowExA(0, "Edit", "x", WS_POPUP, 0, 0, 50, 20, NULL, NULL, kit_inst, NULL);
            if (t) {
                /* a working edit control always has at least one line */
                if (SendMessageA(t, EM_GETLINECOUNT, 0, 0) >= 1)
                    cls = "Edit";
                DestroyWindow(t);
            }
        }
    }
    return cls;
}

/* subclass a system Edit so Enter and Escape reach the parent */
static LRESULT CALLBACK editkeys_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    WNDPROC old = (WNDPROC)GetPropA(h, "kit.oldproc");
    if (m == WM_KEYDOWN && (w == VK_RETURN || w == VK_ESCAPE)) {
        HWND p = GetParent(h);
        SendMessageA(p, WM_COMMAND, MAKEWPARAM(GetWindowLongA(h, GWL_ID), w == VK_RETURN ? KITEN_RETURN : KITEN_ESCAPE),
                     (LPARAM)h);
        return 0;
    }
    if (m == WM_CHAR && (w == '\r' || w == 27))
        return 0;
    if (m == WM_NCDESTROY)
        RemovePropA(h, "kit.oldproc");
    return CallWindowProcA(old, h, m, w, l);
}

void kit_edit_keys(HWND edit)
{
    char cls[16];
    GetClassNameA(edit, cls, sizeof cls);
    if (!lstrcmpiA(cls, "KitEdit") || GetPropA(edit, "kit.oldproc"))
        return;
    SetPropA(edit, "kit.oldproc", (HANDLE)GetWindowLongA(edit, GWL_WNDPROC));
    SetWindowLongA(edit, GWL_WNDPROC, (LONG)editkeys_proc);
}
