/* Application kit: basics, run-time USER32 lookups, message box, dialogs,
 * settings, process launching and file associations. */
#include "kit.h"

int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
int GetDlgCtrlIDsafe(HWND h);

HINSTANCE kit_inst;
HFONT kit_font, kit_font_bold, kit_font_fixed;
static HANDLE kheap;

/* ------------------------------------------------------------------ basics */
void *kit_alloc(DWORD n) { return HeapAlloc(kheap ? kheap : GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1); }
void *kit_realloc(void *p, DWORD n)
{
    if (!p)
        return kit_alloc(n);
    return HeapReAlloc(kheap ? kheap : GetProcessHeap(), HEAP_ZERO_MEMORY, p, n ? n : 1);
}
void kit_free(void *p)
{
    if (p)
        HeapFree(kheap ? kheap : GetProcessHeap(), 0, p);
}
char *kit_strdup(const char *s)
{
    if (!s)
        s = "";
    int l = lstrlenA(s);
    char *d = kit_alloc(l + 1);
    if (d)
        memcpy(d, s, l + 1);
    return d;
}

void kit_fmt(char *buf, int n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    rtl_vsnprintf(buf, n, fmt, ap);
    va_end(ap);
}

void kit_log(const char *fmt, ...)
{
    char b[600];
    char name[64];
    GetModuleFileNameA(NULL, b, sizeof b);
    lstrcpynA(name, kit_path_name(b), sizeof name);
    int l = lstrlenA(name);
    name[l] = ':';
    name[l + 1] = ' ';
    name[l + 2] = 0;
    lstrcpyA(b, name);
    va_list ap;
    va_start(ap, fmt);
    rtl_vsnprintf(b + lstrlenA(b), sizeof b - lstrlenA(b), fmt, ap);
    va_end(ap);
    OutputDebugStringA(b);
}

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

int kit_stricmp(const char *a, const char *b)
{
    while (*a && lower((unsigned char)*a) == lower((unsigned char)*b)) {
        a++;
        b++;
    }
    return lower((unsigned char)*a) - lower((unsigned char)*b);
}

int kit_strnicmp(const char *a, const char *b, int n)
{
    for (int i = 0; i < n; i++) {
        int x = lower((unsigned char)a[i]), y = lower((unsigned char)b[i]);
        if (x != y)
            return x - y;
        if (!x)
            return 0;
    }
    return 0;
}

const char *kit_stristr(const char *hay, const char *needle)
{
    int n = lstrlenA(needle);
    if (!n)
        return hay;
    for (; *hay; hay++)
        if (!kit_strnicmp(hay, needle, n))
            return hay;
    return NULL;
}

BOOL kit_wildmatch(const char *p, const char *s)
{
    const char *star = NULL, *ss = NULL;
    while (*s) {
        if (*p == '*') {
            star = p++;
            ss = s;
        } else if (*p == '?' || (*p && lower((unsigned char)*p) == lower((unsigned char)*s))) {
            p++;
            s++;
        } else if (star) {
            p = star + 1;
            s = ++ss;
        } else
            return FALSE;
    }
    while (*p == '*')
        p++;
    return !*p;
}

void kit_fmt_num(char *buf, int n, DWORD v)
{
    char t[32];
    int l = 0;
    do {
        t[l++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    int o = 0;
    for (int i = l - 1; i >= 0 && o < n - 1; i--) {
        buf[o++] = t[i];
        if (i && i % 3 == 0 && o < n - 1)
            buf[o++] = ',';
    }
    buf[o] = 0;
}

void kit_fmt_size(char *buf, int n, DWORD lo, DWORD hi)
{
    unsigned long long v = ((unsigned long long)hi << 32) | lo;
    if (v < 1024 && v)
        kit_fmt(buf, n, "1 KB");
    else if (v == 0)
        kit_fmt(buf, n, "0 KB");
    else if (v < 10ull * 1024 * 1024 * 1024) {
        char t[32];
        kit_fmt_num(t, sizeof t, (DWORD)((v + 1023) / 1024));
        kit_fmt(buf, n, "%s KB", t);
    } else
        kit_fmt(buf, n, "%llu MB", v / (1024 * 1024));
}

void kit_fmt_filetime(char *buf, int n, const FILETIME *ft)
{
    FILETIME lt;
    SYSTEMTIME st;
    if (!ft || (!ft->dwLowDateTime && !ft->dwHighDateTime) || !FileTimeToLocalFileTime(ft, &lt) ||
        !FileTimeToSystemTime(&lt, &st)) {
        lstrcpynA(buf, "", n);
        return;
    }
    int h = st.wHour % 12;
    if (!h)
        h = 12;
    kit_fmt(buf, n, "%d/%d/%04d %d:%02d %s", st.wMonth, st.wDay, st.wYear, h, st.wMinute,
            st.wHour < 12 ? "AM" : "PM");
}

/* ------------------------------------------------------------------ paths */
void kit_path_normalize(const char *in, char *out, int n)
{
    char tmp[MAX_PATH * 2];
    int l = 0;
    /* slashes, and a relative path stays relative */
    for (const char *p = in; *p && l < (int)sizeof tmp - 1; p++)
        tmp[l++] = *p == '/' ? '\\' : *p;
    tmp[l] = 0;
    /* split into components */
    char *parts[128];
    int np = 0;
    char prefix[8] = "";
    char *p = tmp;
    if (p[0] && p[1] == ':') {
        prefix[0] = (char)(p[0] >= 'a' && p[0] <= 'z' ? p[0] - 32 : p[0]);
        prefix[1] = ':';
        prefix[2] = 0;
        p += 2;
    }
    int absolute = *p == '\\';
    while (*p) {
        while (*p == '\\')
            *p++ = 0;
        if (!*p)
            break;
        char *s = p;
        while (*p && *p != '\\')
            p++;
        if (*p)
            *p++ = 0;
        /* trim trailing spaces and dots of a name */
        if (!lstrcmpA(s, "."))
            continue;
        if (!lstrcmpA(s, "..")) {
            if (np && lstrcmpA(parts[np - 1], ".."))
                np--;
            else if (!absolute && np < 128)
                parts[np++] = s;
            continue;
        }
        if (np < 128)
            parts[np++] = s;
    }
    int o = 0;
    out[0] = 0;
    for (const char *q = prefix; *q && o < n - 1; q++)
        out[o++] = *q;
    if ((absolute || prefix[0]) && o < n - 1)
        out[o++] = '\\';
    for (int i = 0; i < np; i++) {
        for (const char *q = parts[i]; *q && o < n - 1; q++)
            out[o++] = *q;
        if (i < np - 1 && o < n - 1)
            out[o++] = '\\';
    }
    out[o] = 0;
}

void kit_path_join(char *out, int n, const char *dir, const char *name)
{
    char t[MAX_PATH * 2];
    int l = lstrlenA(dir);
    lstrcpynA(t, dir, sizeof t);
    if (l && t[l - 1] != '\\' && t[l - 1] != '/' && l < (int)sizeof t - 1) {
        t[l++] = '\\';
        t[l] = 0;
    }
    lstrcpynA(t + l, name, sizeof t - l);
    lstrcpynA(out, t, n);
}

const char *kit_path_name(const char *p)
{
    const char *r = p;
    for (; *p; p++)
        if ((*p == '\\' || *p == '/') && p[1])
            r = p + 1;
    return r;
}

const char *kit_path_ext(const char *p)
{
    const char *n = kit_path_name(p), *dot = NULL;
    for (; *n; n++)
        if (*n == '.')
            dot = n;
    return dot ? dot : "";
}

void kit_path_parent(const char *p, char *out, int n)
{
    char t[MAX_PATH * 2];
    kit_path_normalize(p, t, sizeof t);
    int l = lstrlenA(t);
    if (l <= 3 && t[1] == ':') {
        lstrcpynA(out, t, n);
        return;
    }
    while (l > 0 && t[l - 1] != '\\')
        l--;
    if (l > 0)
        l--;
    t[l] = 0;
    if (l == 2 && t[1] == ':') {
        t[2] = '\\';
        t[3] = 0;
    }
    lstrcpynA(out, t, n);
}

BOOL kit_is_dir(const char *p)
{
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

BOOL kit_exists(const char *p) { return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES; }

/* ------------------------------------------------------------------ run-time USER32 */
static struct {
    int (WINAPI *MessageBoxA)(HWND, LPCSTR, LPCSTR, UINT);
    HMENU (WINAPI *CreateMenu)(void);
    HMENU (WINAPI *CreatePopupMenu)(void);
    BOOL (WINAPI *AppendMenuA)(HMENU, UINT, UINT_PTR, LPCSTR);
    BOOL (WINAPI *SetMenu)(HWND, HMENU);
    BOOL (WINAPI *DrawMenuBar)(HWND);
    DWORD (WINAPI *CheckMenuItem)(HMENU, UINT, UINT);
    BOOL (WINAPI *EnableMenuItem)(HMENU, UINT, UINT);
    BOOL (WINAPI *TrackPopupMenu)(HMENU, UINT, int, int, int, HWND, const RECT *);
    BOOL (WINAPI *DestroyMenu)(HMENU);
    BOOL (WINAPI *IsDialogMessageA)(HWND, LPMSG);
    BOOL (WINAPI *GetOpenFileNameA)(void *);
    BOOL (WINAPI *GetSaveFileNameA)(void *);
    int menus_ok;
} U;

static void resolve_user32(void)
{
    HMODULE u = GetModuleHandleA("USER32.DLL");
#define R(n) U.n = (void *)GetProcAddress(u, #n)
    R(MessageBoxA);
    R(CreateMenu);
    R(CreatePopupMenu);
    R(AppendMenuA);
    R(SetMenu);
    R(DrawMenuBar);
    R(CheckMenuItem);
    R(EnableMenuItem);
    R(TrackPopupMenu);
    R(DestroyMenu);
    R(IsDialogMessageA);
#undef R
    U.menus_ok = U.CreateMenu && U.CreatePopupMenu && U.AppendMenuA && U.SetMenu && U.TrackPopupMenu &&
                 U.CheckMenuItem && U.EnableMenuItem;
    if (GetEnvironmentVariableA("INF_KIT_MENUS", NULL, 0))
        U.menus_ok = 0;
}

BOOL kit_have_real_menus(void) { return U.menus_ok; }

void kitmenu_register(void);
LRESULT CALLBACK kit_dlg_wndproc(HWND h, UINT m, WPARAM w, LPARAM l);

void kit_init(HINSTANCE inst)
{
    kit_inst = inst;
    kheap = GetProcessHeap();
    resolve_user32();
    kit_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    LOGFONTA lf;
    memset(&lf, 0, sizeof lf);
    lf.lfHeight = 13;
    lf.lfWeight = FW_BOLD;
    lstrcpyA(lf.lfFaceName, "MS Sans Serif");
    kit_font_bold = CreateFontIndirectA(&lf);
    kit_font_fixed = (HFONT)GetStockObject(ANSI_FIXED_FONT);
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = kit_dlg_wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "KitDialog";
    wc.cbWndExtra = sizeof(void *) * 4;
    RegisterClassA(&wc);
    kitmenu_register();
    kitedit_register();
    kitlist_register();
    kittree_register();
    kit_log("kit ready (%s menus, %s edit)", U.menus_ok ? "system" : "kit", kit_edit_class());
}

/* ------------------------------------------------------------------ message box */
int kit_msgbox(HWND owner, const char *text, const char *caption, UINT flags)
{
    kit_log("message: %s: %s", caption ? caption : "", text);
    if (U.MessageBoxA && !GetEnvironmentVariableA("INF_KIT_MSGBOX", NULL, 0))
        return U.MessageBoxA(owner, text, caption, flags);
    /* stand-in built from ordinary controls */
    HDC dc = GetDC(NULL);
    HGDIOBJ of = SelectObject(dc, kit_font);
    RECT tr = { 0, 0, 360, 0 };
    DrawTextA(dc, text, -1, &tr, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, of);
    ReleaseDC(NULL, dc);
    int tw = tr.right < 160 ? 160 : tr.right, th = tr.bottom < 32 ? 32 : tr.bottom;
    UINT type = flags & MB_TYPEMASK;
    static const struct {
        int n;
        int ids[3];
        const char *txt[3];
    } sets[6] = {
        { 1, { IDOK }, { "OK" } },
        { 2, { IDOK, IDCANCEL }, { "OK", "Cancel" } },
        { 3, { IDABORT, IDRETRY, IDIGNORE }, { "&Abort", "&Retry", "&Ignore" } },
        { 3, { IDYES, IDNO, IDCANCEL }, { "&Yes", "&No", "Cancel" } },
        { 2, { IDYES, IDNO }, { "&Yes", "&No" } },
        { 2, { IDRETRY, IDCANCEL }, { "&Retry", "Cancel" } },
    };
    int set = type < 6 ? (int)type : 0;
    int bw = 75, bh = 23, gap = 8;
    int icon = (flags & MB_ICONMASK) ? 44 : 0;
    int cw = tw + 24 + icon, need = sets[set].n * (bw + gap) + 16;
    if (cw < need)
        cw = need;
    int ch = th + 20 + bh + 20;
    HWND dlg = kit_dlg_begin(owner, caption ? caption : "Error", cw, ch);
    if (!dlg)
        return IDCANCEL;
    if (icon) {
        const char *ic = (flags & MB_ICONMASK) == MB_ICONHAND ? IDI_HAND
                       : (flags & MB_ICONMASK) == MB_ICONQUESTION ? IDI_QUESTION
                       : (flags & MB_ICONMASK) == MB_ICONEXCLAMATION ? IDI_EXCLAMATION : IDI_ASTERISK;
        HWND s = kit_dlg_item(dlg, "Static", "", WS_CHILD | WS_VISIBLE | SS_ICON, 12, 12, 32, 32, 900);
        SendMessageA(s, STM_SETICON, (WPARAM)LoadIconA(NULL, ic), 0);
    }
    kit_dlg_item(dlg, "Static", text, WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, 12 + icon, 14, tw, th, 901);
    int x = (cw - sets[set].n * (bw + gap) + gap) / 2;
    int def = (flags & MB_DEFMASK) == MB_DEFBUTTON2 ? 1 : (flags & MB_DEFMASK) == MB_DEFBUTTON3 ? 2 : 0;
    HWND first = NULL;
    for (int i = 0; i < sets[set].n; i++) {
        HWND b = kit_dlg_item(dlg, "Button", sets[set].txt[i],
                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | (i == def ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON),
                              x + i * (bw + gap), ch - bh - 12, bw, bh, sets[set].ids[i]);
        if (i == def)
            first = b;
    }
    if (first)
        SetPropA(dlg, "kit.focus", first);
    MessageBeep(flags & MB_ICONMASK);
    return kit_dlg_run(dlg, NULL, NULL);
}

void kit_error(HWND owner, const char *caption, const char *fmt, ...)
{
    DWORD err = GetLastError();
    char msg[800], sys[256] = "";
    va_list ap;
    va_start(ap, fmt);
    rtl_vsnprintf(msg, sizeof msg - 300, fmt, ap);
    va_end(ap);
    if (err && FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, err, 0, sys,
                              sizeof sys, NULL)) {
        int l = lstrlenA(sys);
        while (l && (sys[l - 1] == '\n' || sys[l - 1] == '\r' || sys[l - 1] == ' '))
            sys[--l] = 0;
    } else if (err)
        kit_fmt(sys, sizeof sys, "Error %u.", err);
    if (sys[0]) {
        lstrcatA(msg, "\n\n");
        lstrcatA(msg, sys);
    }
    kit_msgbox(owner, msg, caption, MB_OK | MB_ICONEXCLAMATION);
}

/* ------------------------------------------------------------------ accelerators and loop */
BOOL kit_translate_accel(HWND w, MSG *m, const kit_accel *tab, int n)
{
    if (m->message != WM_KEYDOWN && m->message != WM_SYSKEYDOWN)
        return FALSE;
    BOOL c = GetKeyState(VK_CONTROL) < 0, s = GetKeyState(VK_SHIFT) < 0, a = GetKeyState(VK_MENU) < 0;
    for (int i = 0; i < n; i++)
        if (tab[i].vk == m->wParam && tab[i].ctrl == c && tab[i].shift == s && tab[i].alt == a) {
            SendMessageA(w, WM_COMMAND, MAKEWPARAM(tab[i].cmd, 1), 0);
            return TRUE;
        }
    return FALSE;
}

int kit_run(HWND main, const kit_accel *tab, int n)
{
    MSG m;
    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        HWND top = m.hwnd;
        while (top && (GetWindowLongA(top, GWL_STYLE) & WS_CHILD))
            top = GetParent(top);
        if (top == main) {
            if (kit_menu_translate(&m))
                continue;
            if (tab && kit_translate_accel(main, &m, tab, n))
                continue;
        }
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    return (int)m.wParam;
}

/* ------------------------------------------------------------------ dialogs */
typedef struct {
    kit_dlgproc proc;
    void *ctx;
    int done, result;
    HWND owner;
} dlgstate;

static dlgstate *dlg_state(HWND d) { return (dlgstate *)GetWindowLongA(d, 0); }

void *kit_dlg_ctx(HWND dlg)
{
    dlgstate *s = dlg_state(dlg);
    return s ? s->ctx : NULL;
}

LRESULT CALLBACK kit_dlg_wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    dlgstate *s = dlg_state(h);
    if (s && s->proc) {
        INT_PTR r = s->proc(h, m, w, l, s->ctx);
        if (r && (m == WM_COMMAND || m == WM_NOTIFY || m == WM_TIMER || m == WM_KEYDOWN))
            return 0;
        if (r && (m == WM_CTLCOLORSTATIC || m == WM_CTLCOLORBTN || m == WM_CTLCOLOREDIT || m == WM_CTLCOLORLISTBOX))
            return r;
        if (r && m == WM_PAINT)
            return 0;
    }
    switch (m) {
    case WM_COMMAND:
        if (LOWORD(w) == IDOK || LOWORD(w) == IDCANCEL || LOWORD(w) == IDYES || LOWORD(w) == IDNO ||
            LOWORD(w) == IDABORT || LOWORD(w) == IDRETRY || LOWORD(w) == IDIGNORE) {
            if (HIWORD(w) == BN_CLICKED || HIWORD(w) == 1 || !l)
                kit_dlg_end(h, LOWORD(w));
        }
        return 0;
    case WM_CLOSE:
        kit_dlg_end(h, IDCANCEL);
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

HWND kit_dlg_begin(HWND owner, const char *title, int cw, int ch)
{
    RECT r = { 0, 0, cw, ch };
    /* no WS_CLIPCHILDREN: a group box paints only its frame and caption, so a
     * dialog that clipped its children would never paint the inside of one */
    DWORD st = WS_POPUP | WS_CAPTION | WS_SYSMENU, ex = WS_EX_DLGMODALFRAME;
    AdjustWindowRectEx(&r, st, FALSE, ex);
    int w = r.right - r.left, h = r.bottom - r.top;
    RECT o;
    if (owner && IsWindow(owner))
        GetWindowRect(owner, &o);
    else {
        o.left = o.top = 0;
        o.right = GetSystemMetrics(SM_CXSCREEN);
        o.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    int x = (o.left + o.right - w) / 2, y = (o.top + o.bottom - h) / 2;
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    if (x + w > sw) x = sw - w;
    if (y + h > sh) y = sh - h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    HWND d = CreateWindowExA(ex, "KitDialog", title, st, x, y, w, h, owner, NULL, kit_inst, NULL);
    if (!d)
        return NULL;
    dlgstate *s = kit_alloc(sizeof *s);
    s->owner = owner;
    SetWindowLongA(d, 0, (LONG)s);
    return d;
}

HWND kit_dlg_item(HWND dlg, const char *cls, const char *text, DWORD style, int x, int y, int w, int h, int id)
{
    DWORD ex = 0;
    if (!lstrcmpiA(cls, "Edit") || !lstrcmpiA(cls, "KitEdit")) {
        cls = kit_edit_class();
        ex = WS_EX_CLIENTEDGE;
        style |= WS_TABSTOP;
    } else if (!lstrcmpiA(cls, "ListBox") || !lstrcmpiA(cls, "KitList") || !lstrcmpiA(cls, "KitTree"))
        ex = WS_EX_CLIENTEDGE;
    HWND c = CreateWindowExA(ex, cls, text, style | WS_CHILD, x, y, w, h, dlg, (HMENU)(INT_PTR)id, kit_inst, NULL);
    if (c)
        SendMessageA(c, WM_SETFONT, (WPARAM)kit_font, 0);
    return c;
}

void kit_dlg_end(HWND dlg, int result)
{
    dlgstate *s = dlg_state(dlg);
    if (s && !s->done) {
        s->done = 1;
        s->result = result;
        PostMessageA(dlg, WM_NULL, 0, 0);
    }
}

void kit_dlg_settext(HWND dlg, int id, const char *t) { SetWindowTextA(GetDlgItem(dlg, id), t); }
void kit_dlg_gettext(HWND dlg, int id, char *t, int n)
{
    t[0] = 0;
    GetWindowTextA(GetDlgItem(dlg, id), t, n);
}
int kit_dlg_getint(HWND dlg, int id, BOOL *ok)
{
    char b[32];
    kit_dlg_gettext(dlg, id, b, sizeof b);
    int v = 0, neg = 0, i = 0, any = 0;
    while (b[i] == ' ')
        i++;
    if (b[i] == '-') {
        neg = 1;
        i++;
    }
    for (; b[i] >= '0' && b[i] <= '9'; i++, any = 1)
        v = v * 10 + (b[i] - '0');
    if (ok)
        *ok = any && (!b[i] || b[i] == ' ');
    return neg ? -v : v;
}
void kit_dlg_check(HWND dlg, int id, BOOL on) { SendMessageA(GetDlgItem(dlg, id), BM_SETCHECK, on ? BST_CHECKED : 0, 0); }
BOOL kit_dlg_checked(HWND dlg, int id) { return SendMessageA(GetDlgItem(dlg, id), BM_GETCHECK, 0, 0) == BST_CHECKED; }

static BOOL focusable(HWND c)
{
    DWORD st = GetWindowLongA(c, GWL_STYLE);
    return (st & WS_VISIBLE) && !(st & WS_DISABLED) && (st & WS_TABSTOP);
}

HWND kit_focus_next(HWND dlg, HWND from, BOOL back)
{
    HWND list[128];
    int n = 0, cur = -1;
    for (HWND c = GetWindow(dlg, GW_CHILD); c && n < 128; c = GetWindow(c, GW_HWNDNEXT)) {
        if (focusable(c)) {
            if (c == from || IsChild(c, from))
                cur = n;
            list[n++] = c;
        }
    }
    if (!n)
        return NULL;
    int i = cur < 0 ? (back ? n - 1 : 0) : (cur + (back ? n - 1 : 1)) % n;
    return list[i];
}

static HWND default_button(HWND dlg)
{
    for (HWND c = GetWindow(dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        char cls[16];
        GetClassNameA(c, cls, sizeof cls);
        if (!lstrcmpiA(cls, "Button") && (GetWindowLongA(c, GWL_STYLE) & 15) == BS_DEFPUSHBUTTON &&
            IsWindowEnabled(c))
            return c;
    }
    return NULL;
}

/* keyboard navigation for a dialog; TRUE when the message was consumed */
static BOOL dlg_keys(HWND dlg, MSG *m)
{
    if (m->message != WM_KEYDOWN && m->message != WM_CHAR)
        return FALSE;
    if (m->hwnd != dlg && !IsChild(dlg, m->hwnd))
        return FALSE;
    char cls[16] = "";
    GetClassNameA(m->hwnd, cls, sizeof cls);
    DWORD st = GetWindowLongA(m->hwnd, GWL_STYLE);
    BOOL multiline_edit = (!lstrcmpiA(cls, "Edit") || !lstrcmpiA(cls, "KitEditor")) && (st & ES_MULTILINE);
    if (m->message == WM_CHAR)
        return (m->wParam == '\t' || m->wParam == '\r' || m->wParam == 27) && !multiline_edit;
    switch (m->wParam) {
    case VK_TAB: {
        if (GetKeyState(VK_CONTROL) < 0)
            return FALSE;
        HWND n = kit_focus_next(dlg, m->hwnd, GetKeyState(VK_SHIFT) < 0);
        if (n) {
            SetFocus(n);
            if (!lstrcmpiA(cls, "Edit") || !lstrcmpiA(cls, "KitEdit"))
                ;
            char nc[16];
            GetClassNameA(n, nc, sizeof nc);
            if (!lstrcmpiA(nc, "Edit") || !lstrcmpiA(nc, "KitEdit"))
                SendMessageA(n, EM_SETSEL, 0, -1);
        }
        return TRUE;
    }
    case VK_RETURN: {
        if (multiline_edit)
            return FALSE;
        if (!lstrcmpiA(cls, "Button") && ((st & 15) == BS_PUSHBUTTON || (st & 15) == BS_DEFPUSHBUTTON)) {
            SendMessageA(dlg, WM_COMMAND, MAKEWPARAM(GetDlgCtrlIDsafe(m->hwnd), BN_CLICKED), (LPARAM)m->hwnd);
            return TRUE;
        }
        HWND d = default_button(dlg);
        int id = d ? GetWindowLongA(d, GWL_ID) : IDOK;
        SendMessageA(dlg, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), (LPARAM)d);
        return TRUE;
    }
    case VK_ESCAPE:
        SendMessageA(dlg, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
        return TRUE;
    }
    return FALSE;
}

int GetDlgCtrlIDsafe(HWND h) { return (int)GetWindowLongA(h, GWL_ID); }

int kit_dlg_run(HWND dlg, kit_dlgproc proc, void *ctx)
{
    dlgstate *s = dlg_state(dlg);
    if (!s)
        return IDCANCEL;
    s->proc = proc;
    s->ctx = ctx;
    HWND owner = s->owner;
    if (proc)
        proc(dlg, WM_INITDIALOG, 0, 0, ctx);
    HWND prev_focus = GetFocus();
    if (owner)
        EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    UpdateWindow(dlg);
    SetActiveWindow(dlg);
    HWND f = (HWND)GetPropA(dlg, "kit.focus");
    if (!f)
        f = kit_focus_next(dlg, NULL, FALSE);
    if (f) {
        SetFocus(f);
        char nc[16];
        GetClassNameA(f, nc, sizeof nc);
        if (!lstrcmpiA(nc, "Edit") || !lstrcmpiA(nc, "KitEdit"))
            SendMessageA(f, EM_SETSEL, 0, -1);
    } else
        SetFocus(dlg);
    MSG m;
    int quit = 0, quit_code = 0;
    while (!s->done) {
        if (GetMessageA(&m, NULL, 0, 0) <= 0) {
            quit = 1;
            quit_code = (int)m.wParam;
            break;
        }
        if (dlg_keys(dlg, &m))
            continue;
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    int result = s->done ? s->result : IDCANCEL;
    if (owner) {
        EnableWindow(owner, TRUE);
        SetActiveWindow(owner);
    }
    RemovePropA(dlg, "kit.focus");
    SetWindowLongA(dlg, 0, 0);
    DestroyWindow(dlg);
    kit_free(s);
    if (prev_focus && IsWindow(prev_focus))
        SetFocus(prev_focus);
    if (quit)
        PostQuitMessage(quit_code);
    return result;
}

/* ------------------------------------------------------------------ one-line input */
typedef struct {
    char *buf;
    int n;
} inputctx;

static INT_PTR input_proc(HWND d, UINT m, WPARAM w, LPARAM l, void *c)
{
    inputctx *ic = c;
    if (m == WM_INITDIALOG) {
        kit_dlg_settext(d, 100, ic->buf);
        return TRUE;
    }
    if (m == WM_COMMAND && LOWORD(w) == IDOK) {
        kit_dlg_gettext(d, 100, ic->buf, ic->n);
        kit_dlg_end(d, IDOK);
        return TRUE;
    }
    return FALSE;
}

BOOL kit_input(HWND owner, const char *title, const char *prompt, char *buf, int n)
{
    HWND d = kit_dlg_begin(owner, title, 320, 100);
    if (!d)
        return FALSE;
    kit_dlg_item(d, "Static", prompt, WS_VISIBLE | SS_LEFT, 10, 10, 300, 16, 99);
    kit_dlg_item(d, "Edit", "", WS_VISIBLE | ES_AUTOHSCROLL, 10, 30, 300, 22, 100);
    kit_dlg_item(d, "Button", "OK", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 150, 66, 75, 23, IDOK);
    kit_dlg_item(d, "Button", "Cancel", WS_VISIBLE | WS_TABSTOP, 235, 66, 75, 23, IDCANCEL);
    inputctx ic = { buf, n };
    return kit_dlg_run(d, input_proc, &ic) == IDOK;
}

/* ------------------------------------------------------------------ drawing */
void kit_fill(HDC dc, const RECT *r, COLORREF c)
{
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, r, b);
    DeleteObject(b);
}

void kit_fill_sys(HDC dc, const RECT *r, int idx) { FillRect(dc, r, GetSysColorBrush(idx)); }

void kit_draw_3d(HDC dc, const RECT *r, BOOL sunken)
{
    RECT t = *r;
    DrawEdge(dc, &t, sunken ? EDGE_SUNKEN : EDGE_RAISED, BF_RECT);
}

/* ------------------------------------------------------------------ settings */
static kit_reg_api regapi;
static int reg_state;   /* 0 unknown, 1 present, -1 absent */

const kit_reg_api *kit_reg(void)
{
    if (!reg_state) {
        HMODULE a = LoadLibraryA("ADVAPI32.DLL");
        reg_state = -1;
        if (a) {
#define R(f, n) regapi.f = (void *)GetProcAddress(a, n)
            R(OpenKeyExA, "RegOpenKeyExA");
            R(CreateKeyExA, "RegCreateKeyExA");
            R(CloseKey, "RegCloseKey");
            R(QueryValueExA, "RegQueryValueExA");
            R(SetValueExA, "RegSetValueExA");
            R(DeleteValueA, "RegDeleteValueA");
            R(DeleteKeyA, "RegDeleteKeyA");
            R(EnumKeyExA, "RegEnumKeyExA");
            R(EnumValueA, "RegEnumValueA");
            R(QueryInfoKeyA, "RegQueryInfoKeyA");
            R(FlushKey, "RegFlushKey");
#undef R
            if (regapi.OpenKeyExA && regapi.CloseKey && regapi.QueryValueExA && regapi.SetValueExA &&
                regapi.CreateKeyExA && regapi.EnumKeyExA && regapi.EnumValueA)
                reg_state = 1;
        }
    }
    return reg_state > 0 ? &regapi : NULL;
}

static void ini_path(char *p, int n)
{
    GetWindowsDirectoryA(p, n);
    kit_path_join(p, n, p, "INFAPPS.INI");
}

static HKEY app_key(const char *app, BOOL create)
{
    const kit_reg_api *r = kit_reg();
    if (!r)
        return NULL;
    char k[160];
    kit_fmt(k, sizeof k, "Software\\Infinity\\%s", app);
    HKEY h = NULL;
    if (create) {
        DWORD disp;
        if (r->CreateKeyExA(HKEY_CURRENT_USER, k, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &h, &disp))
            return NULL;
    } else if (r->OpenKeyExA(HKEY_CURRENT_USER, k, 0, KEY_READ, &h))
        return NULL;
    return h;
}

DWORD kit_get_setting(const char *app, const char *key, DWORD def)
{
    HKEY h = app_key(app, FALSE);
    if (h) {
        DWORD v, t, sz = 4;
        LONG e = kit_reg()->QueryValueExA(h, key, NULL, &t, (BYTE *)&v, &sz);
        kit_reg()->CloseKey(h);
        if (!e && t == REG_DWORD)
            return v;
    }
    char ini[MAX_PATH];
    ini_path(ini, sizeof ini);
    return (DWORD)GetPrivateProfileIntA(app, key, (int)def, ini);
}

void kit_set_setting(const char *app, const char *key, DWORD v)
{
    HKEY h = app_key(app, TRUE);
    if (h) {
        kit_reg()->SetValueExA(h, key, 0, REG_DWORD, (BYTE *)&v, 4);
        kit_reg()->CloseKey(h);
        return;
    }
    char ini[MAX_PATH], b[16];
    ini_path(ini, sizeof ini);
    kit_fmt(b, sizeof b, "%u", v);
    WritePrivateProfileStringA(app, key, b, ini);
}

BOOL kit_get_setting_str(const char *app, const char *key, char *buf, int n)
{
    HKEY h = app_key(app, FALSE);
    if (h) {
        DWORD t, sz = n;
        LONG e = kit_reg()->QueryValueExA(h, key, NULL, &t, (BYTE *)buf, &sz);
        kit_reg()->CloseKey(h);
        if (!e && t == REG_SZ)
            return TRUE;
    }
    char ini[MAX_PATH];
    ini_path(ini, sizeof ini);
    return GetPrivateProfileStringA(app, key, "", buf, n, ini) > 0;
}

void kit_set_setting_str(const char *app, const char *key, const char *v)
{
    HKEY h = app_key(app, TRUE);
    if (h) {
        kit_reg()->SetValueExA(h, key, 0, REG_SZ, (const BYTE *)v, lstrlenA(v) + 1);
        kit_reg()->CloseKey(h);
        return;
    }
    char ini[MAX_PATH];
    ini_path(ini, sizeof ini);
    WritePrivateProfileStringA(app, key, v, ini);
}

/* ------------------------------------------------------------------ programs and associations */
BOOL kit_run_program(HWND owner, const char *exe, const char *args, const char *dir)
{
    char cmd[MAX_PATH * 3];
    kit_fmt(cmd, sizeof cmd, "\"%s\"%s%s", exe, args && *args ? " " : "", args ? args : "");
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNORMAL;
    char d[MAX_PATH];
    if (!dir) {
        kit_path_parent(exe, d, sizeof d);
        dir = d;
    }
    kit_log("run %s (in %s)", cmd, dir);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi)) {
        kit_error(owner, "Cannot Run Program", "Cannot run \"%s\".", exe);
        return FALSE;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return TRUE;
}

static const struct {
    const char *ext, *cmd;
} builtin_assoc[] = {
    { ".txt", "C:\\INFINITY\\JOTTER.EXE \"%1\"" },
    { ".log", "C:\\INFINITY\\JOTTER.EXE \"%1\"" },
    { ".ini", "C:\\INFINITY\\JOTTER.EXE \"%1\"" },
    { ".inf", "C:\\INFINITY\\JOTTER.EXE \"%1\"" },
    { ".bat", "C:\\INFINITY\\JOTTER.EXE \"%1\"" },
    { ".c", "C:\\INFINITY\\JOTTER.EXE \"%1\"" },
    { ".h", "C:\\INFINITY\\JOTTER.EXE \"%1\"" },
    { ".cfg", "C:\\INFINITY\\JOTTER.EXE \"%1\"" },
    { ".md", "C:\\INFINITY\\JOTTER.EXE \"%1\"" },
    { ".htm", "C:\\INFINITY\\JOTTER.EXE \"%1\"" },
    { ".html", "C:\\INFINITY\\JOTTER.EXE \"%1\"" },
    { ".bmp", "C:\\INFINITY\\DOODLE.EXE \"%1\"" },
    { ".png", "C:\\INFINITY\\DOODLE.EXE \"%1\"" },
    { ".jpg", "C:\\INFINITY\\DOODLE.EXE \"%1\"" },
    { ".jpeg", "C:\\INFINITY\\DOODLE.EXE \"%1\"" },
    { ".gif", "C:\\INFINITY\\DOODLE.EXE \"%1\"" },
    { ".webp", "C:\\INFINITY\\DOODLE.EXE \"%1\"" },
    { ".reg", "C:\\INFINITY\\REGEDIT.EXE \"%1\"" },
};

static BOOL progid_of(const kit_reg_api *r, const char *ext, char *progid, DWORD n)
{
    HKEY h;
    DWORD t, sz = n;
    if (!ext[0] || r->OpenKeyExA(HKEY_CLASSES_ROOT, ext, 0, KEY_READ, &h))
        return FALSE;
    LONG e = r->QueryValueExA(h, NULL, NULL, &t, (BYTE *)progid, &sz);
    r->CloseKey(h);
    return !e && t == REG_SZ && progid[0];
}

/* the verbs a document type offers besides "open", from HKCR\<progid>\shell */
int kit_document_verbs(const char *ext, char verbs[][32], char labels[][64], int max)
{
    const kit_reg_api *r = kit_reg();
    char progid[128], k[200];
    if (!r || !progid_of(r, ext, progid, sizeof progid))
        return 0;
    HKEY h;
    kit_fmt(k, sizeof k, "%s\\shell", progid);
    if (r->OpenKeyExA(HKEY_CLASSES_ROOT, k, 0, KEY_READ, &h))
        return 0;
    int n = 0;
    char name[32];
    for (DWORD i = 0; n < max; i++) {
        DWORD nl = sizeof name;
        if (r->EnumKeyExA(h, i, name, &nl, NULL, NULL, NULL, NULL))
            break;
        if (!kit_stricmp(name, "open"))
            continue;
        HKEY v;
        lstrcpynA(verbs[n], name, 32);
        lstrcpynA(labels[n], name, 64);
        if (!r->OpenKeyExA(h, name, 0, KEY_READ, &v)) {
            DWORD t, sz = 64;
            char lab[64];
            if (!r->QueryValueExA(v, NULL, NULL, &t, (BYTE *)lab, &sz) && t == REG_SZ && lab[0])
                lstrcpynA(labels[n], lab, 64);
            r->CloseKey(v);
        }
        n++;
    }
    r->CloseKey(h);
    return n;
}

static BOOL verb_command(const char *ext, const char *verb, char *cmd, int n)
{
    const kit_reg_api *r = kit_reg();
    char progid[128], k[200];
    HKEY h;
    cmd[0] = 0;
    if (!r || !progid_of(r, ext, progid, sizeof progid))
        return FALSE;
    kit_fmt(k, sizeof k, "%s\\shell\\%s\\command", progid, verb);
    if (r->OpenKeyExA(HKEY_CLASSES_ROOT, k, 0, KEY_READ, &h))
        return FALSE;
    DWORD t, sz = n;
    LONG e = r->QueryValueExA(h, NULL, NULL, &t, (BYTE *)cmd, &sz);
    r->CloseKey(h);
    return !e && (t == REG_SZ || t == REG_EXPAND_SZ) && cmd[0];
}

BOOL kit_find_association(const char *ext, char *cmd, int n)
{
    const kit_reg_api *r = kit_reg();
    cmd[0] = 0;
    if (r && ext[0]) {
        HKEY h;
        char progid[128];
        DWORD t, sz = sizeof progid;
        if (!r->OpenKeyExA(HKEY_CLASSES_ROOT, ext, 0, KEY_READ, &h)) {
            LONG e = r->QueryValueExA(h, NULL, NULL, &t, (BYTE *)progid, &sz);
            r->CloseKey(h);
            if (!e && t == REG_SZ && progid[0]) {
                char k[200];
                kit_fmt(k, sizeof k, "%s\\shell\\open\\command", progid);
                if (!r->OpenKeyExA(HKEY_CLASSES_ROOT, k, 0, KEY_READ, &h)) {
                    sz = n;
                    e = r->QueryValueExA(h, NULL, NULL, &t, (BYTE *)cmd, &sz);
                    r->CloseKey(h);
                    if (!e && (t == REG_SZ || t == REG_EXPAND_SZ) && cmd[0])
                        return TRUE;
                }
            }
        }
    }
    for (int i = 0; i < KIT_ARRAY(builtin_assoc); i++)
        if (!kit_stricmp(ext, builtin_assoc[i].ext)) {
            lstrcpynA(cmd, builtin_assoc[i].cmd, n);
            return TRUE;
        }
    cmd[0] = 0;
    return FALSE;
}

BOOL kit_open_document(HWND owner, const char *path)
{
    return kit_open_document_verb(owner, path, NULL);
}

BOOL kit_open_document_verb(HWND owner, const char *path, const char *verb)
{
    const char *ext = kit_path_ext(path);
    if (!verb && (!kit_stricmp(ext, ".exe") || !kit_stricmp(ext, ".com")))
        return kit_run_program(owner, path, NULL, NULL);
    char cmd[MAX_PATH * 2];
    if (verb) {
        if (!verb_command(ext, verb, cmd, sizeof cmd)) {
            kit_error(owner, "Open", "\"%s\" has no \"%s\" command.", path, verb);
            return FALSE;
        }
    } else if (!kit_find_association(ext, cmd, sizeof cmd)) {
        char m[MAX_PATH + 200];
        kit_fmt(m, sizeof m, "There is no program associated with \"%s\" files.\n\nOpen it with Jotter?", ext);
        if (kit_msgbox(owner, m, "Open With", MB_YESNO | MB_ICONQUESTION) != IDYES)
            return FALSE;
        lstrcpyA(cmd, "C:\\INFINITY\\JOTTER.EXE \"%1\"");
    }
    /* substitute %1 (or append the path) and split program from arguments */
    char full[MAX_PATH * 3];
    int o = 0, subst = 0;
    for (const char *p = cmd; *p && o < (int)sizeof full - MAX_PATH - 2; p++) {
        if (p[0] == '%' && (p[1] == '1' || p[1] == 'L' || p[1] == 'l')) {
            for (const char *q = path; *q; q++)
                full[o++] = *q;
            p++;
            subst = 1;
        } else
            full[o++] = *p;
    }
    full[o] = 0;
    if (!subst) {
        lstrcatA(full, " \"");
        lstrcatA(full, path);
        lstrcatA(full, "\"");
    }
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    char dir[MAX_PATH];
    kit_path_parent(path, dir, sizeof dir);
    kit_log("open %s -> %s", path, full);
    if (!CreateProcessA(NULL, full, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi)) {
        kit_error(owner, "Open", "Cannot open \"%s\".", path);
        return FALSE;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return TRUE;
}
