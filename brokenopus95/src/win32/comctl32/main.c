/* COMCTL32 entry point, class registration and the small exported helpers:
 * InitCommonControls(Ex), MenuHelp, ShowHideMenuCtl, GetEffectiveClientRect,
 * CreateMappedBitmap, CreateToolbar(Ex), CreateUpDownControl, the flat
 * scroll bar entry points (plain scroll bars here), window subclassing,
 * the string and memory helpers apps reach by ordinal, and the drag list. */
#include "cc.h"

HINSTANCE cc_inst;
static BOOL registered;

static void register_all(void)
{
    if (registered)
        return;
    registered = TRUE;
    toolbar_register();
    status_register();
    tooltips_register();
    progress_register();
    trackbar_register();
    updown_register();
    listview_register();
    treeview_register();
    header_register();
    tab_register();
    hotkey_register();
    animate_register();
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        cc_inst = inst;
        register_all();
    }
    return TRUE;
}

void WINAPI InitCommonControls(void) { register_all(); }

BOOL WINAPI InitCommonControlsEx(const INITCOMMONCONTROLSEX *icc)
{
    if (!icc || icc->dwSize != sizeof *icc)
        return FALSE;
    register_all();
    return TRUE;
}

ATOM cc_register(const char *name, WNDPROC proc, UINT style, HCURSOR cursor, HBRUSH bg, int extra)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = style | CS_GLOBALCLASS;
    wc.lpfnWndProc = proc;
    wc.cbWndExtra = extra ? extra : sizeof(void *);
    wc.hInstance = cc_inst;
    wc.hCursor = cursor ? cursor : LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    wc.hbrBackground = bg;
    wc.lpszClassName = name;
    return RegisterClassA(&wc);
}

/* ------------------------------------------------------------------ strings */
char *cc_strdup(const char *s)
{
    if (!s)
        return NULL;
    int n = lstrlenA(s) + 1;
    char *r = CC_ALLOC(n);
    if (r)
        memcpy(r, s, n);
    return r;
}

char *cc_strdup_w(const WCHAR *s)
{
    if (!s)
        return NULL;
    int n = WideCharToMultiByte(CP_ACP, 0, s, -1, NULL, 0, NULL, NULL);
    if (n <= 0)
        n = 1;
    char *r = CC_ALLOC(n + 1);
    if (r)
        WideCharToMultiByte(CP_ACP, 0, s, -1, r, n, NULL, NULL);
    return r;
}

WCHAR *cc_wstrdup_a(const char *s)
{
    if (!s)
        return NULL;
    int n = MultiByteToWideChar(CP_ACP, 0, s, -1, NULL, 0);
    if (n <= 0)
        n = 1;
    WCHAR *r = CC_ALLOC((n + 1) * sizeof(WCHAR));
    if (r)
        MultiByteToWideChar(CP_ACP, 0, s, -1, r, n);
    return r;
}

void cc_a2w(const char *a, WCHAR *w, int n)
{
    if (!w || n <= 0)
        return;
    w[0] = 0;
    if (a && !MultiByteToWideChar(CP_ACP, 0, a, -1, w, n))
        w[n - 1] = 0;
    w[n - 1] = 0;
}

void cc_w2a(const WCHAR *w, char *a, int n)
{
    if (!a || n <= 0)
        return;
    a[0] = 0;
    if (w && !WideCharToMultiByte(CP_ACP, 0, w, -1, a, n, NULL, NULL))
        a[n - 1] = 0;
    a[n - 1] = 0;
}

void cc_setstr(char **dst, const char *src)
{
    if (!CC_ISCALLBACK(*dst))
        CC_FREE(*dst);
    if (src == LPSTR_TEXTCALLBACKA)
        *dst = CC_CALLBACK;
    else
        *dst = cc_strdup(src);
}

void cc_setstr_w(char **dst, const WCHAR *src)
{
    if (!CC_ISCALLBACK(*dst))
        CC_FREE(*dst);
    if (src == LPSTR_TEXTCALLBACKW)
        *dst = CC_CALLBACK;
    else
        *dst = cc_strdup_w(src);
}

/* ------------------------------------------------------------------ notifications */
LRESULT cc_notify(HWND self, HWND to, UINT code, NMHDR *nm)
{
    if (!to || !IsWindow(to))
        return 0;
    nm->hwndFrom = self;
    nm->idFrom = GetWindowLongA(self, GWL_ID);
    nm->code = code;
    return SendMessageA(to, WM_NOTIFY, nm->idFrom, (LPARAM)nm);
}

LRESULT cc_notify_simple(HWND self, HWND to, UINT code)
{
    NMHDR nm;
    return cc_notify(self, to, code, &nm);
}

BOOL cc_parent_unicode(HWND self, HWND parent)
{
    if (!parent || !IsWindow(parent))
        return FALSE;
    return SendMessageA(parent, WM_NOTIFYFORMAT, (WPARAM)self, NF_QUERY) == NFR_UNICODE;
}

void cc_command(HWND self, HWND to, WORD code)
{
    if (to)
        SendMessageA(to, WM_COMMAND, MAKEWPARAM(GetWindowLongA(self, GWL_ID), code), (LPARAM)self);
}

/* ------------------------------------------------------------------ drawing helpers */
HFONT cc_gui_font(void) { return (HFONT)GetStockObject(DEFAULT_GUI_FONT); }

void cc_fill(HDC dc, const RECT *r, COLORREF c)
{
    COLORREF o = SetBkColor(dc, c);
    ExtTextOutA(dc, 0, 0, ETO_OPAQUE, r, NULL, 0, NULL);
    SetBkColor(dc, o);
}

void cc_fill_sys(HDC dc, const RECT *r, int idx) { FillRect(dc, r, GetSysColorBrush(idx)); }

void cc_draw_text(HDC dc, const char *s, RECT *r, UINT fmt, BOOL disabled)
{
    if (!s)
        return;
    int mode = SetBkMode(dc, TRANSPARENT);
    if (disabled) {
        COLORREF o = SetTextColor(dc, GetSysColor(COLOR_3DHILIGHT));
        RECT s2 = *r;
        OffsetRect(&s2, 1, 1);
        DrawTextA(dc, s, -1, &s2, fmt);
        SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
        DrawTextA(dc, s, -1, r, fmt);
        SetTextColor(dc, o);
    } else
        DrawTextA(dc, s, -1, r, fmt);
    SetBkMode(dc, mode);
}

int cc_text_width(HDC dc, const char *s)
{
    SIZE sz = { 0, 0 };
    if (s && *s)
        GetTextExtentPoint32A(dc, s, lstrlenA(s), &sz);
    return sz.cx;
}

static HBRUSH dither;
HBRUSH cc_dither_brush(void)
{
    if (!dither) {
        static const WORD pat[8] = { 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA };
        HBITMAP b = CreateBitmap(8, 8, 1, 1, pat);
        dither = CreatePatternBrush(b);
        DeleteObject(b);
    }
    return dither;
}

/* a checkerboard of two colours (pressed-in toolbar buttons, trackbar channels) */
void cc_draw_dither(HDC dc, const RECT *r, COLORREF a, COLORREF b)
{
    COLORREF ot = SetTextColor(dc, a), ob = SetBkColor(dc, b);
    HGDIOBJ old = SelectObject(dc, cc_dither_brush());
    PatBlt(dc, r->left, r->top, r->right - r->left, r->bottom - r->top, PATCOPY);
    SelectObject(dc, old);
    SetTextColor(dc, ot);
    SetBkColor(dc, ob);
}

int cc_font_height(HWND h, HFONT f)
{
    HDC dc = GetDC(h);
    HGDIOBJ o = SelectObject(dc, f ? f : cc_gui_font());
    TEXTMETRICA tm;
    GetTextMetricsA(dc, &tm);
    SelectObject(dc, o);
    ReleaseDC(h, dc);
    return tm.tmHeight;
}

/* ------------------------------------------------------------------ dialog templates */
void cc_template_size(const void *tmpl, BOOL *ex, int *cx, int *cy, DWORD *style)
{
    const WORD *w = tmpl;
    if (w[1] == 0xFFFF) {
        /* DLGTEMPLATEEX: ver, sig, helpid, exstyle, style, count, x, y, cx, cy */
        *ex = TRUE;
        *style = *(const DWORD *)(w + 6);
        *cx = (short)w[11];
        *cy = (short)w[12];
    } else {
        const DLGTEMPLATE *t = tmpl;
        *ex = FALSE;
        *style = t->style;
        *cx = t->cx;
        *cy = t->cy;
    }
}

/* ------------------------------------------------------------------ menu help */
void WINAPI MenuHelp(UINT msg, WPARAM wp, LPARAM lp, HMENU mainmenu, HINSTANCE inst, HWND status, UINT *ids)
{
    if (!status || !ids)
        return;
    if (msg == WM_MENUSELECT) {
        UINT flags = HIWORD(wp);
        if (flags == 0xFFFF && !lp) {
            /* the menu closed */
            SendMessageA(status, SB_SIMPLE, FALSE, 0);
            return;
        }
        char text[256] = "";
        UINT sid = 0;
        if (flags & MF_POPUP) {
            /* pairs after the first: (string id, popup menu handle) */
            HMENU sub = GetSubMenu((HMENU)lp, LOWORD(wp));
            for (UINT *p = ids + 2; p[0] || p[1]; p += 2)
                if ((HMENU)(ULONG_PTR)p[1] == sub) {
                    sid = p[0];
                    break;
                }
        } else if (!(flags & MF_SEPARATOR) && LOWORD(wp))
            sid = ids[0] + LOWORD(wp);
        if (sid)
            LoadStringA(inst, sid, text, sizeof text);
        SendMessageA(status, SB_SIMPLE, TRUE, 0);
        SendMessageA(status, SB_SETTEXTA, 255 | SBT_NOBORDERS, (LPARAM)text);
    } else if (msg == WM_COMMAND && !lp) {
        SendMessageA(status, SB_SIMPLE, FALSE, 0);
    }
}

/* info: pairs (menu id, control id); the first pair holds (0, menu handle) */
BOOL WINAPI ShowHideMenuCtl(HWND h, UINT_PTR flags, LPINT info)
{
    if (!info)
        return FALSE;
    HMENU menu = (HMENU)(ULONG_PTR)info[1];
    for (LPINT p = info + 2; p[0]; p += 2) {
        if ((UINT_PTR)p[0] != flags)
            continue;
        HWND c = GetDlgItem(h, p[1]);
        UINT st = GetMenuState(menu, flags, MF_BYCOMMAND);
        if (st != (UINT)-1 && (st & MF_CHECKED)) {
            if (c)
                ShowWindow(c, SW_HIDE);
            CheckMenuItem(menu, flags, MF_BYCOMMAND | MF_UNCHECKED);
        } else {
            if (c)
                ShowWindow(c, SW_SHOW);
            CheckMenuItem(menu, flags, MF_BYCOMMAND | MF_CHECKED);
        }
        return TRUE;
    }
    return FALSE;
}

/* info: pairs (flag, control id) after a leading pair, ended by a zero flag */
void WINAPI GetEffectiveClientRect(HWND h, LPRECT r, const INT *info)
{
    GetClientRect(h, r);
    if (!info)
        return;
    for (const INT *p = info + 2; p[0]; p += 2) {
        HWND c = GetDlgItem(h, p[1]);
        if (!c || !(GetWindowLongA(c, GWL_STYLE) & WS_VISIBLE))
            continue;
        RECT cr;
        GetWindowRect(c, &cr);
        MapWindowPoints(NULL, h, (POINT *)&cr, 2);
        RECT out;
        SubtractRect(&out, r, &cr);
        *r = out;
    }
}

/* ------------------------------------------------------------------ bitmaps */
static COLORREF map_color(COLORREF c, const COLORMAP *map, int n)
{
    static const struct { COLORREF from; int to; } def[] = {
        { RGB(0, 0, 0), COLOR_BTNTEXT },
        { RGB(128, 128, 128), COLOR_BTNSHADOW },
        { RGB(192, 192, 192), COLOR_BTNFACE },
        { RGB(255, 255, 255), COLOR_BTNHIGHLIGHT },
    };
    if (map) {
        for (int i = 0; i < n; i++)
            if ((map[i].from & 0xFFFFFF) == (c & 0xFFFFFF))
                return map[i].to;
        return c;
    }
    for (int i = 0; i < 4; i++)
        if (def[i].from == (c & 0xFFFFFF))
            return GetSysColor(def[i].to);
    return c;
}

HBITMAP WINAPI CreateMappedBitmap(HINSTANCE inst, INT_PTR id, UINT flags, LPCOLORMAP map, int nmap)
{
    HRSRC rs = FindResourceA(inst, (LPCSTR)id, (LPCSTR)RT_BITMAP);
    if (!rs)
        return NULL;
    const BITMAPINFOHEADER *bh = LockResource(LoadResource(inst, rs));
    if (!bh || bh->biSize < sizeof(BITMAPINFOHEADER))
        return NULL;
    int w = bh->biWidth, h = bh->biHeight < 0 ? -bh->biHeight : bh->biHeight;
    /* decode through a 32-bit DIB so every depth is handled the same way */
    DWORD sz = SizeofResource(inst, rs);
    BITMAPINFOHEADER *copy = CC_ALLOC(sz + 64);
    if (!copy)
        return NULL;
    memcpy(copy, bh, sz);
    int ncol = bh->biBitCount <= 8 ? (bh->biClrUsed ? (int)bh->biClrUsed : 1 << bh->biBitCount) : 0;
    RGBQUAD *pal = (RGBQUAD *)((BYTE *)copy + copy->biSize);
    for (int i = 0; i < ncol; i++) {
        COLORREF c = map_color(RGB(pal[i].rgbRed, pal[i].rgbGreen, pal[i].rgbBlue), map, nmap);
        pal[i].rgbRed = GetRValue(c);
        pal[i].rgbGreen = GetGValue(c);
        pal[i].rgbBlue = GetBValue(c);
    }
    const BYTE *bits = (const BYTE *)pal + ncol * sizeof(RGBQUAD) +
                       (bh->biCompression == BI_BITFIELDS && bh->biBitCount > 8 ? 12 : 0);
    HDC sdc = GetDC(NULL);
    HBITMAP r = CreateCompatibleBitmap(sdc, w, h);
    HDC mdc = CreateCompatibleDC(sdc);
    HGDIOBJ o = SelectObject(mdc, r);
    SetDIBitsToDevice(mdc, 0, 0, w, h, 0, 0, 0, h, bits, (BITMAPINFO *)copy, DIB_RGB_COLORS);
    if (!ncol) {
        /* true-colour source: map pixel by pixel */
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                COLORREF c = GetPixel(mdc, x, y), m = map_color(c, map, nmap);
                if (m != c)
                    SetPixelV(mdc, x, y, m);
            }
    }
    SelectObject(mdc, o);
    DeleteDC(mdc);
    ReleaseDC(NULL, sdc);
    CC_FREE(copy);
    return r;
}

/* ------------------------------------------------------------------ creation helpers */
HWND WINAPI CreateToolbarEx(HWND parent, DWORD style, UINT id, int nbitmaps, HINSTANCE bminst, UINT_PTR bmid,
                            LPCTBBUTTON buttons, int nbuttons, int dxButton, int dyButton, int dxBitmap, int dyBitmap,
                            UINT structsize)
{
    HWND h = CreateWindowExA(0, TOOLBARCLASSNAMEA, NULL, style | WS_CHILD, 0, 0, 100, 30, parent, (HMENU)(UINT_PTR)id,
                             (HINSTANCE)GetWindowLongA(parent, GWL_HINSTANCE), NULL);
    if (!h)
        return NULL;
    SendMessageA(h, TB_BUTTONSTRUCTSIZE, structsize, 0);
    if (dxBitmap && dyBitmap)
        SendMessageA(h, TB_SETBITMAPSIZE, 0, MAKELONG(dxBitmap, dyBitmap));
    if (dxButton && dyButton)
        SendMessageA(h, TB_SETBUTTONSIZE, 0, MAKELONG(dxButton, dyButton));
    if (nbitmaps > 0) {
        TBADDBITMAP ab = { bminst, bmid };
        SendMessageA(h, TB_ADDBITMAP, nbitmaps, (LPARAM)&ab);
    }
    if (buttons && nbuttons > 0)
        SendMessageA(h, TB_ADDBUTTONSA, nbuttons, (LPARAM)buttons);
    return h;
}

/* the 3.x form: 16-byte buttons (no string index), default 16x15 bitmaps */
HWND WINAPI CreateToolbar(HWND parent, DWORD style, UINT id, int nbitmaps, HINSTANCE bminst, UINT_PTR bmid,
                          LPCTBBUTTON buttons, int nbuttons)
{
    return CreateToolbarEx(parent, style, id, nbitmaps, bminst, bmid, buttons, nbuttons, 0, 0, 0, 0, 16);
}

HWND WINAPI CreateUpDownControl(DWORD style, int x, int y, int cx, int cy, HWND parent, int id, HINSTANCE inst,
                                HWND buddy, int upper, int lower, int pos)
{
    HWND h = CreateWindowExA(0, UPDOWN_CLASSA, NULL, style, x, y, cx, cy, parent, (HMENU)(INT_PTR)id, inst, NULL);
    if (!h)
        return NULL;
    if (buddy)
        SendMessageA(h, UDM_SETBUDDY, (WPARAM)buddy, 0);
    SendMessageA(h, UDM_SETRANGE, 0, MAKELONG(upper, lower));
    SendMessageA(h, UDM_SETPOS, 0, MAKELONG(pos, 0));
    return h;
}

HWND WINAPI CreateStatusWindowA(LONG style, LPCSTR text, HWND parent, UINT id)
{
    return CreateWindowExA(0, STATUSCLASSNAMEA, text, style, -100, -100, 10, 10, parent, (HMENU)(UINT_PTR)id,
                           NULL, NULL);
}

HWND WINAPI CreateStatusWindowW(LONG style, LPCWSTR text, HWND parent, UINT id)
{
    return CreateWindowExW(0, STATUSCLASSNAMEW, text, style, -100, -100, 10, 10, parent, (HMENU)(UINT_PTR)id,
                           NULL, NULL);
}

/* ------------------------------------------------------------------ mouse tracking, flat scroll bars */
BOOL WINAPI _TrackMouseEvent(LPTRACKMOUSEEVENT t) { return TrackMouseEvent(t); }

BOOL WINAPI InitializeFlatSB(HWND h) { return TRUE; }
HRESULT WINAPI UninitializeFlatSB(HWND h) { return S_OK; }
BOOL WINAPI FlatSB_GetScrollInfo(HWND h, int bar, LPSCROLLINFO si) { return GetScrollInfo(h, bar, si); }
int WINAPI FlatSB_SetScrollInfo(HWND h, int bar, LPSCROLLINFO si, BOOL redraw) { return SetScrollInfo(h, bar, si, redraw); }
int WINAPI FlatSB_GetScrollPos(HWND h, int bar) { return GetScrollPos(h, bar); }
int WINAPI FlatSB_SetScrollPos(HWND h, int bar, int pos, BOOL redraw) { return SetScrollPos(h, bar, pos, redraw); }
BOOL WINAPI FlatSB_GetScrollRange(HWND h, int bar, LPINT a, LPINT b) { return GetScrollRange(h, bar, a, b); }
int WINAPI FlatSB_SetScrollRange(HWND h, int bar, int a, int b, BOOL redraw) { return SetScrollRange(h, bar, a, b, redraw); }
BOOL WINAPI FlatSB_ShowScrollBar(HWND h, int bar, BOOL show) { return ShowScrollBar(h, bar, show); }
BOOL WINAPI FlatSB_EnableScrollBar(HWND h, int bar, UINT arrows) { return EnableScrollBar(h, bar, arrows); }
BOOL WINAPI FlatSB_GetScrollProp(HWND h, INT prop, LPINT v)
{
    if (v)
        *v = 0;
    return FALSE;
}
BOOL WINAPI FlatSB_SetScrollProp(HWND h, UINT prop, INT_PTR v, BOOL redraw) { return FALSE; }

/* ------------------------------------------------------------------ memory and strings (ordinals 71-74, 233-236) */
LPVOID WINAPI Alloc(DWORD n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1); }
LPVOID WINAPI ReAlloc(LPVOID p, DWORD n)
{
    return p ? HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, p, n ? n : 1) : Alloc(n);
}
BOOL WINAPI Free(LPVOID p) { return p ? HeapFree(GetProcessHeap(), 0, p) : TRUE; }
DWORD WINAPI GetSize(LPVOID p) { return p ? HeapSize(GetProcessHeap(), 0, p) : 0; }

INT WINAPI Str_GetPtrA(LPCSTR s, LPSTR buf, INT n)
{
    int len = s ? lstrlenA(s) : 0;
    if (!buf)
        return len;
    if (n <= 0)
        return 0;
    int c = len < n - 1 ? len : n - 1;
    if (c)
        memcpy(buf, s, c);
    buf[c] = 0;
    return c;
}

INT WINAPI Str_GetPtrW(LPCWSTR s, LPWSTR buf, INT n)
{
    int len = s ? lstrlenW(s) : 0;
    if (!buf)
        return len;
    if (n <= 0)
        return 0;
    int c = len < n - 1 ? len : n - 1;
    if (c)
        memcpy(buf, s, c * 2);
    buf[c] = 0;
    return c;
}

BOOL WINAPI Str_SetPtrA(LPSTR *p, LPCSTR s)
{
    if (!p)
        return FALSE;
    if (!s) {
        Free(*p);
        *p = NULL;
        return TRUE;
    }
    int n = lstrlenA(s) + 1;
    LPSTR r = ReAlloc(*p, n);
    if (!r)
        return FALSE;
    memcpy(r, s, n);
    *p = r;
    return TRUE;
}

BOOL WINAPI Str_SetPtrW(LPWSTR *p, LPCWSTR s)
{
    if (!p)
        return FALSE;
    if (!s) {
        Free(*p);
        *p = NULL;
        return TRUE;
    }
    int n = (lstrlenW(s) + 1) * 2;
    LPWSTR r = ReAlloc(*p, n);
    if (!r)
        return FALSE;
    memcpy(r, s, n);
    *p = r;
    return TRUE;
}

/* ------------------------------------------------------------------ window subclassing (410-413) */
typedef LRESULT(CALLBACK *SUBCLASSPROC_)(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
typedef struct SUBENTRY {
    struct SUBENTRY *next;
    SUBCLASSPROC_ proc;
    UINT_PTR id;
    DWORD_PTR ref;
} SUBENTRY;
typedef struct {
    WNDPROC orig;
    SUBENTRY *list;     /* most recent first */
    SUBENTRY *running;  /* entry whose proc is executing (for DefSubclassProc) */
    int depth;
} SUBCLASS;
static const char subprop[] = "CC32SubclassInfo";

static LRESULT CALLBACK subclass_wndproc(HWND h, UINT m, WPARAM w, LPARAM l);

static LRESULT sub_call(HWND h, SUBCLASS *s, SUBENTRY *e, UINT m, WPARAM w, LPARAM l)
{
    SUBENTRY *save = s->running;
    s->running = e;
    s->depth++;
    LRESULT r = e ? e->proc(h, m, w, l, e->id, e->ref) : CallWindowProcA(s->orig, h, m, w, l);
    s->depth--;
    s->running = save;
    if (m == WM_NCDESTROY && !s->depth) {
        /* unhook completely once the window is gone */
        SetWindowLongA(h, GWL_WNDPROC, (LONG)s->orig);
        RemovePropA(h, subprop);
        while (s->list) {
            SUBENTRY *n = s->list->next;
            CC_FREE(s->list);
            s->list = n;
        }
        CC_FREE(s);
    }
    return r;
}

static LRESULT CALLBACK subclass_wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    SUBCLASS *s = GetPropA(h, subprop);
    if (!s)
        return DefWindowProcA(h, m, w, l);
    return sub_call(h, s, s->list, m, w, l);
}

BOOL WINAPI SetWindowSubclass(HWND h, SUBCLASSPROC_ proc, UINT_PTR id, DWORD_PTR ref)
{
    if (!h || !proc)
        return FALSE;
    SUBCLASS *s = GetPropA(h, subprop);
    if (!s) {
        s = CC_ALLOC(sizeof *s);
        if (!s)
            return FALSE;
        SetPropA(h, subprop, s);
        s->orig = (WNDPROC)SetWindowLongA(h, GWL_WNDPROC, (LONG)subclass_wndproc);
    }
    for (SUBENTRY *e = s->list; e; e = e->next)
        if (e->proc == proc && e->id == id) {
            e->ref = ref;
            return TRUE;
        }
    SUBENTRY *e = CC_ALLOC(sizeof *e);
    if (!e)
        return FALSE;
    e->proc = proc;
    e->id = id;
    e->ref = ref;
    e->next = s->list;
    s->list = e;
    return TRUE;
}

BOOL WINAPI GetWindowSubclass(HWND h, SUBCLASSPROC_ proc, UINT_PTR id, DWORD_PTR *ref)
{
    SUBCLASS *s = GetPropA(h, subprop);
    for (SUBENTRY *e = s ? s->list : NULL; e; e = e->next)
        if (e->proc == proc && e->id == id) {
            if (ref)
                *ref = e->ref;
            return TRUE;
        }
    return FALSE;
}

BOOL WINAPI RemoveWindowSubclass(HWND h, SUBCLASSPROC_ proc, UINT_PTR id)
{
    SUBCLASS *s = GetPropA(h, subprop);
    if (!s)
        return FALSE;
    for (SUBENTRY **pp = &s->list; *pp; pp = &(*pp)->next)
        if ((*pp)->proc == proc && (*pp)->id == id) {
            SUBENTRY *e = *pp;
            if (s->running == e)
                s->running = e->next;   /* DefSubclassProc from inside continues down the chain */
            *pp = e->next;
            CC_FREE(e);
            if (!s->list && !s->depth) {
                SetWindowLongA(h, GWL_WNDPROC, (LONG)s->orig);
                RemovePropA(h, subprop);
                CC_FREE(s);
            }
            return TRUE;
        }
    return FALSE;
}

LRESULT WINAPI DefSubclassProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    SUBCLASS *s = GetPropA(h, subprop);
    if (!s)
        return DefWindowProcA(h, m, w, l);
    SUBENTRY *next = s->running ? s->running->next : NULL;
    return sub_call(h, s, next, m, w, l);
}

/* ------------------------------------------------------------------ drag list boxes (13-15) */
static UINT dl_msg;
typedef struct {
    WNDPROC orig;
    BOOL dragging;
    int last_insert;
} DRAGL;
static const char dlprop[] = "CC32DragList";

static LRESULT dl_send(HWND lb, UINT code, POINT pt)
{
    DRAGLISTINFO di;
    di.uNotification = code;
    di.hWnd = lb;
    di.ptCursor = pt;
    return SendMessageA(GetParent(lb), dl_msg, GetWindowLongA(lb, GWL_ID), (LPARAM)&di);
}

static LRESULT CALLBACK dl_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    DRAGL *d = GetPropA(h, dlprop);
    if (!d)
        return DefWindowProcA(h, m, w, l);
    WNDPROC orig = d->orig;
    POINT pt;
    GetCursorPos(&pt);
    switch (m) {
    case WM_LBUTTONDOWN: {
        LRESULT r = CallWindowProcA(orig, h, m, w, l);
        if (dl_send(h, DL_BEGINDRAG, pt)) {
            d->dragging = TRUE;
            d->last_insert = -1;
            SetCapture(h);
        }
        return r;
    }
    case WM_MOUSEMOVE:
        if (d->dragging) {
            LRESULT cur = dl_send(h, DL_DRAGGING, pt);
            SetCursor(LoadCursorA(NULL, (LPCSTR)(cur == DL_STOPCURSOR ? IDC_NO : IDC_ARROW)));
            return 0;
        }
        break;
    case WM_LBUTTONUP:
        if (d->dragging) {
            d->dragging = FALSE;
            ReleaseCapture();
            dl_send(h, DL_DROPPED, pt);
            return 0;
        }
        break;
    case WM_KEYDOWN:
        if (d->dragging && w == VK_ESCAPE) {
            d->dragging = FALSE;
            ReleaseCapture();
            dl_send(h, DL_CANCELDRAG, pt);
            return 0;
        }
        break;
    case WM_CAPTURECHANGED:
        if (d->dragging) {
            d->dragging = FALSE;
            dl_send(h, DL_CANCELDRAG, pt);
        }
        break;
    case WM_NCDESTROY:
        SetWindowLongA(h, GWL_WNDPROC, (LONG)orig);
        RemovePropA(h, dlprop);
        CC_FREE(d);
        break;
    }
    return CallWindowProcA(orig, h, m, w, l);
}

BOOL WINAPI MakeDragList(HWND lb)
{
    if (!dl_msg)
        dl_msg = RegisterWindowMessageA(DRAGLISTMSGSTRING);
    if (!lb || GetPropA(lb, dlprop))
        return FALSE;
    DRAGL *d = CC_ALLOC(sizeof *d);
    if (!d)
        return FALSE;
    SetPropA(lb, dlprop, d);
    d->orig = (WNDPROC)SetWindowLongA(lb, GWL_WNDPROC, (LONG)dl_proc);
    return TRUE;
}

INT WINAPI LBItemFromPt(HWND lb, POINT pt, BOOL autoscroll)
{
    RECT rc;
    ScreenToClient(lb, &pt);
    GetClientRect(lb, &rc);
    int top = SendMessageA(lb, LB_GETTOPINDEX, 0, 0), n = SendMessageA(lb, LB_GETCOUNT, 0, 0);
    if (!PtInRect(&rc, pt)) {
        if (autoscroll && pt.x >= rc.left && pt.x < rc.right) {
            if (pt.y < rc.top && top > 0)
                SendMessageA(lb, LB_SETTOPINDEX, top - 1, 0);
            else if (pt.y >= rc.bottom && top < n - 1)
                SendMessageA(lb, LB_SETTOPINDEX, top + 1, 0);
        }
        return -1;
    }
    for (int i = top; i < n; i++) {
        RECT ir;
        if (SendMessageA(lb, LB_GETITEMRECT, i, (LPARAM)&ir) == LB_ERR)
            break;
        if (ir.top > rc.bottom)
            break;
        if (PtInRect(&ir, pt))
            return i;
    }
    return -1;
}

/* an insertion arrow in the parent, left of the list box */
VOID WINAPI DrawInsert(HWND parent, HWND lb, INT item)
{
    static HWND last_parent;
    static RECT last;
    if (last_parent && !IsRectEmpty(&last)) {
        InvalidateRect(last_parent, &last, TRUE);
        UpdateWindow(last_parent);
        SetRectEmpty(&last);
    }
    last_parent = parent;
    if (item < 0 || !lb)
        return;
    RECT ir, lr;
    if (SendMessageA(lb, LB_GETITEMRECT, item, (LPARAM)&ir) == LB_ERR)
        return;
    GetWindowRect(lb, &lr);
    POINT p = { lr.left - 12, 0 };
    POINT q = { 0, ir.top };
    ClientToScreen(lb, &q);
    p.y = q.y;
    ScreenToClient(parent, &p);
    SetRect(&last, p.x, p.y - 5, p.x + 10, p.y + 6);
    HDC dc = GetDC(parent);
    HGDIOBJ ob = SelectObject(dc, GetSysColorBrush(COLOR_WINDOWTEXT)), op = SelectObject(dc, GetStockObject(NULL_PEN));
    POINT tri[3] = { { p.x, p.y - 4 }, { p.x + 8, p.y }, { p.x, p.y + 4 } };
    Polygon(dc, tri, 3);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    ReleaseDC(parent, dc);
}
