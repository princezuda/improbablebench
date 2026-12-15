/* MessageBox, MessageBoxEx and MessageBoxIndirect.
 *
 * Design
 *  - A message box is an ordinary modal dialog: an in-memory template (the
 *    dialog, one SS_NOPREFIX static for the text, the push buttons) run by
 *    DialogBoxIndirectParam, so it gets the dialog manager's keyboard
 *    interface (Tab, arrows, Enter on the default button, Alt+mnemonics,
 *    Esc) and its modal loop, owner disabling and WM_QUIT handling.
 *  - The template asks for the message box font (DS_SETFONT with the point
 *    size 0x7FFF) and leaves every size at zero; WM_INITDIALOG lays the box
 *    out in pixels the way Windows 95 does: the text is measured with
 *    DrawText(DT_CALCRECT | DT_WORDBREAK) against a width limit of 5/8 of
 *    the screen, the 32x32 icon sits at the top left and is painted by the
 *    box's own dialog procedure, the 75x23 buttons are centred below, and
 *    the box is centred in the work area.
 *  - Esc and the close box answer only when there is a Cancel button (it
 *    returns IDCANCEL) or the box has nothing but OK (it returns IDOK);
 *    otherwise the close item of the system menu is greyed.
 *  - MB_HELP adds a Help button that sends WM_HELP to the owner (or calls
 *    MessageBoxIndirect's callback) without closing the box.
 *  - Without an owner, MB_TASKMODAL disables the calling thread's other
 *    top-level windows for the duration. A bogus owner is treated as none,
 *    and the box works before the application has any window at all.
 *  - Ctrl+C (or Ctrl+Ins) copies the box as text to the clipboard: a
 *    WH_MSGFILTER hook for the thread watches the MSGF_DIALOGBOX messages
 *    that IsDialogMessage reports while the box runs.
 *  - The state (MBOX) lives on the caller's stack and is reached through a
 *    window property; nothing is shared between processes.
 */
#include "user.h"

void *dlgtpl_begin(DWORD style, DWORD exstyle, int x, int y, int cx, int cy, const char *title, int pointsize,
                   const char *face);
BOOL dlgtpl_item(void *h, DWORD style, DWORD exstyle, int x, int y, int cx, int cy, WORD id, const char *cls,
                 const char *title);
const void *dlgtpl_data(void *h);
void dlgtpl_free(void *h);

#define MB_PROP "Inf95.MessageBox"
#define MB_MAGIC 0x584F424Du    /* 'MBOX' */
#define MB_TEXT_ID 0xFFFF
#define MB_MAXBTN 5

/* layout, in pixels */
#define MB_MARGIN 12            /* around the contents */
#define MB_ICON 32
#define MB_ICON_GAP 12          /* icon to text */
#define MB_BTN_W 75
#define MB_BTN_H 23
#define MB_BTN_GAP 6            /* between buttons */
#define MB_BTN_TOP 14           /* text to buttons */
#define MB_BOTTOM 11            /* buttons to the bottom edge */

typedef struct MBOX {
    DWORD magic;
    const char *text, *caption;
    UINT style;
    HICON icon;
    int iconx, icony;
    HWND owner;                 /* as passed; WM_HELP goes there */
    DWORD help_ctx;
    MSGBOXCALLBACK cb;
    int nbtn;
    WORD ids[MB_MAXBTN];
    int def;                    /* index of the default button */
    BOOL can_cancel;            /* Esc and the close box answer */
    WORD cancel_id;             /* ... with this */
} MBOX;

static HANDLE heap(void) { return GetProcessHeap(); }

static const char *btn_label(WORD id)
{
    switch (id) {
    case IDOK: return "OK";
    case IDCANCEL: return "Cancel";
    case IDABORT: return "&Abort";
    case IDRETRY: return "&Retry";
    case IDIGNORE: return "&Ignore";
    case IDYES: return "&Yes";
    case IDNO: return "&No";
    case IDHELP: return "&Help";
    case IDTRYAGAIN: return "&Try Again";
    case IDCONTINUE: return "&Continue";
    }
    return "";
}

static BOOL has_button(const MBOX *mb, WORD id)
{
    for (int i = 0; i < mb->nbtn; i++)
        if (mb->ids[i] == id)
            return TRUE;
    return FALSE;
}

static BOOL choose_buttons(UINT style, MBOX *mb)
{
    static const WORD sets[7][3] = {
        { IDOK, 0, 0 },         { IDOK, IDCANCEL, 0 }, { IDABORT, IDRETRY, IDIGNORE }, { IDYES, IDNO, IDCANCEL },
        { IDYES, IDNO, 0 },     { IDRETRY, IDCANCEL, 0 }, { IDCANCEL, IDTRYAGAIN, IDCONTINUE },
    };
    UINT type = style & MB_TYPEMASK;
    if (type > 6)
        return FALSE;
    mb->nbtn = 0;
    for (int i = 0; i < 3 && sets[type][i]; i++)
        mb->ids[mb->nbtn++] = sets[type][i];
    if (style & MB_HELP)
        mb->ids[mb->nbtn++] = IDHELP;
    mb->can_cancel = FALSE;
    if (has_button(mb, IDCANCEL)) {
        mb->can_cancel = TRUE;
        mb->cancel_id = IDCANCEL;
    } else if (type == MB_OK) {
        mb->can_cancel = TRUE;
        mb->cancel_id = IDOK;
    }
    int d = (int)((style & MB_DEFMASK) >> 8);
    mb->def = d < mb->nbtn ? d : 0;
    return TRUE;
}

static HICON choose_icon(UINT style, HINSTANCE inst, LPCSTR user_icon, BOOL user_w)
{
    switch (style & MB_ICONMASK) {
    case MB_ICONHAND: return LoadIconA(NULL, (LPCSTR)IDI_HAND);
    case MB_ICONQUESTION: return LoadIconA(NULL, (LPCSTR)IDI_QUESTION);
    case MB_ICONEXCLAMATION: return LoadIconA(NULL, (LPCSTR)IDI_EXCLAMATION);
    case MB_ICONASTERISK: return LoadIconA(NULL, (LPCSTR)IDI_ASTERISK);
    case MB_USERICON:
        if (!user_icon)
            return NULL;
        return user_w ? LoadIconW(inst, (LPCWSTR)user_icon) : LoadIconA(inst, user_icon);
    }
    return NULL;
}

/* ------------------------------------------------------------------ layout */
static int label_width(HDC dc, const char *s)
{
    char b[64];
    int n = 0;
    for (; *s && n < (int)sizeof b - 1; s++)
        if (*s != '&')
            b[n++] = *s;
    SIZE sz;
    if (!n || !GetTextExtentPoint32A(dc, b, n, &sz))
        return 0;
    return sz.cx;
}

static void layout(HWND dlg, MBOX *mb)
{
    HWND text = GetDlgItem(dlg, MB_TEXT_ID);
    HFONT font = (HFONT)SendMessageA(dlg, WM_GETFONT, 0, 0);
    RECT wa;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0);
    int maxw = GetSystemMetrics(SM_CXSCREEN) * 5 / 8;
    int iconw = mb->icon ? MB_ICON + MB_ICON_GAP : 0;
    int limit = maxw - 2 * MB_MARGIN - iconw;
    if (limit < 80)
        limit = 80;
    int tw = 0, th = 0, bw = MB_BTN_W, capw = 0;

    HDC dc = GetDC(dlg);
    if (dc) {
        HGDIOBJ old = font ? SelectObject(dc, font) : NULL;
        RECT tr = { 0, 0, limit, 0 };
        UINT fmt = DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_EXPANDTABS | ((mb->style & MB_RIGHT) ? DT_RIGHT : 0);
        DrawTextA(dc, mb->text[0] ? mb->text : " ", -1, &tr, fmt);
        tw = rect_w(&tr);
        th = rect_h(&tr);
        TEXTMETRICA tm;
        if (th <= 0 && GetTextMetricsA(dc, &tm))
            th = tm.tmHeight;
        for (int i = 0; i < mb->nbtn; i++) {
            int w = label_width(dc, btn_label(mb->ids[i])) + 16;
            if (w > bw)
                bw = w;
        }
        /* wide enough for the caption and its close box */
        SelectObject(dc, user_font(1));
        SIZE sz;
        if (GetTextExtentPoint32A(dc, mb->caption, lstrlenA(mb->caption), &sz))
            capw = sz.cx + 2 * GetSystemMetrics(SM_CXSIZE) + 16;
        if (old)
            SelectObject(dc, old);
        ReleaseDC(dlg, dc);
    }
    if (tw > limit)
        tw = limit;
    if (th < 8)
        th = 13;

    int btns = mb->nbtn * bw + (mb->nbtn - 1) * MB_BTN_GAP;
    int cw = imax(MB_MARGIN + iconw + tw + MB_MARGIN, btns + 2 * MB_MARGIN);
    cw = imax(cw, imin(capw, maxw));
    int body = imax(th, mb->icon ? MB_ICON : 0);
    int ty = MB_MARGIN + ((mb->icon && th < MB_ICON) ? (MB_ICON - th) / 2 : 0);
    int by = MB_MARGIN + body + MB_BTN_TOP;
    int ch = by + MB_BTN_H + MB_BOTTOM;
    mb->iconx = MB_MARGIN;
    mb->icony = MB_MARGIN;

    /* the static keeps the measured width so it wraps exactly as measured */
    int tx = (mb->style & MB_RIGHT) ? cw - MB_MARGIN - tw : MB_MARGIN + iconw;
    if (text) {
        SetWindowTextA(text, mb->text);
        MoveWindow(text, tx, ty, tw, th, FALSE);
    }
    int x = (cw - btns) / 2;
    for (int i = 0; i < mb->nbtn; i++, x += bw + MB_BTN_GAP) {
        HWND b = GetDlgItem(dlg, mb->ids[i]);
        if (b)
            MoveWindow(b, x, by, bw, MB_BTN_H, FALSE);
    }

    RECT wr = { 0, 0, cw, ch };
    AdjustWindowRectEx(&wr, GetWindowLongA(dlg, GWL_STYLE), FALSE, GetWindowLongA(dlg, GWL_EXSTYLE));
    int ww = rect_w(&wr), wh = rect_h(&wr);
    int px = wa.left + (rect_w(&wa) - ww) / 2, py = wa.top + (rect_h(&wa) - wh) / 2;
    if (px < wa.left)
        px = wa.left;
    if (py < wa.top)
        py = wa.top;
    SetWindowPos(dlg, NULL, px, py, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
}

/* ------------------------------------------------------------------ help, copy */
static void send_help(HWND dlg, MBOX *mb)
{
    HELPINFO hi;
    memset(&hi, 0, sizeof hi);
    hi.cbSize = sizeof hi;
    hi.iContextType = HELPINFO_WINDOW;
    hi.iCtrlId = 0;
    hi.hItemHandle = dlg;
    hi.dwContextId = mb->help_ctx;
    GetCursorPos(&hi.MousePos);
    if (mb->cb)
        mb->cb(&hi);
    else if (mb->owner && IsWindow(mb->owner))
        SendMessageA(mb->owner, WM_HELP, 0, (LPARAM)&hi);
}

static char *put(char *d, const char *s)
{
    while (*s)
        *d++ = *s++;
    return d;
}

static void copy_to_clipboard(HWND dlg, MBOX *mb)
{
    static const char rule[] = "---------------------------\r\n";
    int n = 4 * (sizeof rule - 1) + lstrlenA(mb->caption) + lstrlenA(mb->text) + 8;
    for (int i = 0; i < mb->nbtn; i++)
        n += lstrlenA(btn_label(mb->ids[i])) + 3;
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, n + 1);
    if (!g)
        return;
    char *s = GlobalLock(g);
    if (!s) {
        GlobalFree(g);
        return;
    }
    char *d = s;
    d = put(d, rule);
    d = put(d, mb->caption);
    d = put(d, "\r\n");
    d = put(d, rule);
    d = put(d, mb->text);
    d = put(d, "\r\n");
    d = put(d, rule);
    for (int i = 0; i < mb->nbtn; i++) {
        for (const char *l = btn_label(mb->ids[i]); *l; l++)
            if (*l != '&')
                *d++ = *l;
        d = put(d, "   ");
    }
    d = put(d, "\r\n");
    d = put(d, rule);
    *d = 0;
    GlobalUnlock(g);
    if (OpenClipboard(dlg)) {
        EmptyClipboard();
        if (!SetClipboardData(CF_TEXT, g))
            GlobalFree(g);
        CloseClipboard();
    } else
        GlobalFree(g);
}

static MBOX *box_of(HWND h)
{
    MBOX *mb = h ? (MBOX *)GetPropA(h, MB_PROP) : NULL;
    return mb && mb->magic == MB_MAGIC ? mb : NULL;
}

static LRESULT CALLBACK copy_filter(int code, WPARAM wp, LPARAM lp)
{
    MSG *m = (MSG *)lp;
    if (code == MSGF_DIALOGBOX && m && m->hwnd && m->message == WM_KEYDOWN &&
        (m->wParam == 'C' || m->wParam == VK_INSERT) && GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0) {
        HWND root = GetAncestor(m->hwnd, GA_ROOT);
        MBOX *mb = box_of(root);
        if (mb) {
            copy_to_clipboard(root, mb);
            return TRUE;
        }
    }
    return CallNextHookEx(NULL, code, wp, lp);
}

/* ------------------------------------------------------------------ dialog procedure */
static INT_PTR CALLBACK box_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    MBOX *mb = box_of(dlg);
    switch (msg) {
    case WM_INITDIALOG: {
        mb = (MBOX *)lp;
        SetPropA(dlg, MB_PROP, (HANDLE)mb);
        layout(dlg, mb);
        if (!mb->can_cancel) {
            HMENU sys = GetSystemMenu(dlg, FALSE);
            if (sys)
                EnableMenuItem(sys, SC_CLOSE, MF_BYCOMMAND | MF_GRAYED);
        }
        MessageBeep(mb->style & MB_ICONMASK);
        if (mb->style & MB_SETFOREGROUND)
            SetForegroundWindow(dlg);
        WORD defid = mb->ids[mb->def];
        SendMessageA(dlg, DM_SETDEFID, defid, 0);
        HWND b = GetDlgItem(dlg, defid);
        if (b && !(mb->style & MB_NOFOCUS))
            SetFocus(b);
        return FALSE;
    }
    case WM_COMMAND: {
        if (!mb)
            return FALSE;
        WORD id = LOWORD(wp);
        if (id == IDHELP && has_button(mb, IDHELP)) {
            send_help(dlg, mb);
            return TRUE;
        }
        if (id == IDCANCEL && !has_button(mb, IDCANCEL)) {
            if (mb->can_cancel)
                EndDialog(dlg, mb->cancel_id);
            return TRUE;
        }
        if (has_button(mb, id)) {
            EndDialog(dlg, id);
            return TRUE;
        }
        return FALSE;
    }
    case WM_HELP:
        if (mb)
            send_help(dlg, mb);
        return TRUE;
    case WM_PAINT:
        if (mb && mb->icon) {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(dlg, &ps);
            if (dc)
                DrawIcon(dc, mb->iconx, mb->icony, mb->icon);
            EndPaint(dlg, &ps);
            return TRUE;
        }
        return FALSE;
    case WM_DESTROY:
        RemovePropA(dlg, MB_PROP);
        return FALSE;
    }
    return FALSE;
}

/* ------------------------------------------------------------------ running a box */
typedef struct WLIST {
    HWND *h;
    int n, cap;
} WLIST;

static BOOL CALLBACK collect_enabled(HWND h, LPARAM lp)
{
    WLIST *l = (WLIST *)lp;
    if (!IsWindowEnabled(h))
        return TRUE;
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 16;
        HWND *nh = l->h ? HeapReAlloc(heap(), 0, l->h, nc * sizeof(HWND)) : HeapAlloc(heap(), 0, nc * sizeof(HWND));
        if (!nh)
            return FALSE;
        l->h = nh;
        l->cap = nc;
    }
    l->h[l->n++] = h;
    return TRUE;
}

static int run_box(HWND owner, const char *text, const char *caption, UINT style, HICON icon, DWORD help,
                   MSGBOXCALLBACK cb)
{
    MBOX mb;
    memset(&mb, 0, sizeof mb);
    mb.magic = MB_MAGIC;
    if (!choose_buttons(style, &mb)) {
        SetLastError(ERROR_INVALID_MSGBOX_STYLE);
        return 0;
    }
    if (owner && (!IsWindow(owner) || owner == GetDesktopWindow()))
        owner = NULL;
    mb.text = text ? text : "";
    mb.caption = caption ? caption : "Error";
    mb.style = style;
    mb.icon = icon;
    mb.owner = owner;
    mb.help_ctx = help;
    mb.cb = cb;

    DWORD ex = (style & (MB_TOPMOST | MB_SYSTEMMODAL)) ? WS_EX_TOPMOST : 0;
    void *t = dlgtpl_begin(WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT | DS_3DLOOK, ex, 0, 0, 0,
                           0, mb.caption, 0x7FFF, "");
    BOOL ok = t != NULL;
    if (ok)
        ok = dlgtpl_item(t, WS_CHILD | WS_VISIBLE | WS_GROUP | SS_NOPREFIX | ((style & MB_RIGHT) ? SS_RIGHT : SS_LEFT),
                         0, 0, 0, 0, 0, MB_TEXT_ID, MAKEINTRESOURCEA(0x82), "");
    for (int i = 0; ok && i < mb.nbtn; i++)
        ok = dlgtpl_item(t,
                         WS_CHILD | WS_VISIBLE | WS_TABSTOP | (i == 0 ? WS_GROUP : 0) |
                             (i == mb.def ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON),
                         0, 0, 0, 0, 0, mb.ids[i], MAKEINTRESOURCEA(0x80), btn_label(mb.ids[i]));
    const void *data = ok ? dlgtpl_data(t) : NULL;
    if (!data) {
        dlgtpl_free(t);
        user_log("MessageBox (out of memory): %s: %s", mb.caption, mb.text);
        return 0;
    }

    /* task modal without an owner: the thread's windows wait */
    WLIST dis;
    memset(&dis, 0, sizeof dis);
    if (!owner && (style & MB_MODEMASK) == MB_TASKMODAL) {
        EnumThreadWindows(GetCurrentThreadId(), collect_enabled, (LPARAM)&dis);
        for (int i = 0; i < dis.n; i++)
            EnableWindow(dis.h[i], FALSE);
    }
    HHOOK hook = SetWindowsHookExA(WH_MSGFILTER, copy_filter, user_inst, GetCurrentThreadId());
    INT_PTR r = DialogBoxIndirectParamA(user_inst, (LPCDLGTEMPLATEA)data, owner, box_proc, (LPARAM)&mb);
    if (hook)
        UnhookWindowsHookEx(hook);
    for (int i = 0; i < dis.n; i++)
        if (IsWindow(dis.h[i]))
            EnableWindow(dis.h[i], TRUE);
    if (dis.h)
        HeapFree(heap(), 0, dis.h);
    dlgtpl_free(t);
    if (r == -1 || r == 0) {
        if (r == -1)
            user_log("MessageBox could not be shown: %s: %s", mb.caption, mb.text);
        return 0;
    }
    return (int)r;
}

static char *dup_w2a(LPCWSTR w)
{
    if (!w)
        return NULL;
    int n = lstrlenW(w);
    char *a = HeapAlloc(heap(), 0, n * 2 + 1);
    if (a)
        user_w2a_buf(w, n, a, n * 2 + 1);
    return a;
}

/* ------------------------------------------------------------------ API */
int WINAPI MessageBoxExA(HWND owner, LPCSTR text, LPCSTR caption, UINT type, WORD lang)
{
    return run_box(owner, text, caption, type, choose_icon(type, NULL, NULL, FALSE), 0, NULL);
}

int WINAPI MessageBoxA(HWND owner, LPCSTR text, LPCSTR caption, UINT type)
{
    return MessageBoxExA(owner, text, caption, type, 0);
}

int WINAPI MessageBoxExW(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type, WORD lang)
{
    char *t = dup_w2a(text), *c = dup_w2a(caption);
    int r = run_box(owner, t, c, type, choose_icon(type, NULL, NULL, FALSE), 0, NULL);
    if (t)
        HeapFree(heap(), 0, t);
    if (c)
        HeapFree(heap(), 0, c);
    return r;
}

int WINAPI MessageBoxW(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type)
{
    return MessageBoxExW(owner, text, caption, type, 0);
}

int WINAPI MessageBoxIndirectA(const MSGBOXPARAMSA *p)
{
    if (!p) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    char tbuf[1024], cbuf[256];
    LPCSTR text = p->lpszText, caption = p->lpszCaption;
    if (text && is_intresource(text)) {
        if (LoadStringA(p->hInstance, LOWORD((ULONG_PTR)text), tbuf, sizeof tbuf) <= 0)
            tbuf[0] = 0;
        text = tbuf;
    }
    if (caption && is_intresource(caption)) {
        if (LoadStringA(p->hInstance, LOWORD((ULONG_PTR)caption), cbuf, sizeof cbuf) <= 0)
            cbuf[0] = 0;
        caption = cbuf;
    }
    HICON icon = choose_icon(p->dwStyle, p->hInstance, p->lpszIcon, FALSE);
    return run_box(p->hwndOwner, text, caption, p->dwStyle, icon, p->dwContextHelpId, p->lpfnMsgBoxCallback);
}

int WINAPI MessageBoxIndirectW(const MSGBOXPARAMSW *p)
{
    if (!p) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    WCHAR tbuf[1024], cbuf[256];
    LPCWSTR text = p->lpszText, caption = p->lpszCaption;
    if (text && is_intresource((LPCSTR)text)) {
        if (LoadStringW(p->hInstance, LOWORD((ULONG_PTR)text), tbuf, 1024) <= 0)
            tbuf[0] = 0;
        text = tbuf;
    }
    if (caption && is_intresource((LPCSTR)caption)) {
        if (LoadStringW(p->hInstance, LOWORD((ULONG_PTR)caption), cbuf, 256) <= 0)
            cbuf[0] = 0;
        caption = cbuf;
    }
    char *t = dup_w2a(text), *c = dup_w2a(caption);
    HICON icon = choose_icon(p->dwStyle, p->hInstance, (LPCSTR)p->lpszIcon, TRUE);
    int r = run_box(p->hwndOwner, t, c, p->dwStyle, icon, p->dwContextHelpId, p->lpfnMsgBoxCallback);
    if (t)
        HeapFree(heap(), 0, t);
    if (c)
        HeapFree(heap(), 0, c);
    return r;
}
