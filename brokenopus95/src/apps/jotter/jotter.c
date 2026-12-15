/* Jotter (JOTTER.EXE): the Infinity 95 text editor.
 *
 * A multi-line Edit control fills the window (both scroll bars, or word
 * wrap from the Format menu). File New / Open / Save / Save As with a
 * modified prompt, Edit Undo / Cut / Copy / Paste / Delete / Select All /
 * Time-Date, Search Find / Find Next / Replace / Go To, a fixed or
 * proportional font, and a status bar with the line and column. Files of
 * any size load: the edit limit is lifted (EM_LIMITTEXT 0) and LF-only text
 * is converted to CR LF for the control.
 *
 * Command line: JOTTER.EXE [file]
 */
#include "../../win32/infimg/appkit/kit.h"

#define APP "Jotter"
enum {
    ID_EDIT = 10,
    CM_NEW = 100, CM_OPEN, CM_SAVE, CM_SAVEAS, CM_PAGESETUP, CM_PRINT, CM_EXIT,
    CM_UNDO = 120, CM_CUT, CM_COPY, CM_PASTE, CM_DELETE, CM_FIND, CM_FINDNEXT, CM_REPLACE, CM_GOTO, CM_SELALL, CM_TIMEDATE,
    CM_WRAP = 140, CM_FONT, CM_STATUS,
    CM_ABOUT = 160,
};

static HWND mainw, edit;
static HMENU menubar;
static char path[MAX_PATH];
static BOOL wrap, fixed_font = TRUE, show_status = TRUE;
static HFONT prop_font;
static char find_text[256], repl_text[256];
static BOOL find_case, find_up;
static char status_text[64];
#define STATUS_H 20

static const char *filter = "Text Documents (*.txt)|*.txt|All Files (*.*)|*.*";

/* ------------------------------------------------------------------ helpers */
static void update_title(void)
{
    char t[MAX_PATH + 32];
    kit_fmt(t, sizeof t, "%s - %s", path[0] ? kit_path_name(path) : "Untitled", APP);
    SetWindowTextA(mainw, t);
}

static void layout(void)
{
    RECT r;
    kit_client_rect(mainw, &r);
    int h = r.bottom - r.top - (show_status ? STATUS_H : 0);
    MoveWindow(edit, r.left, r.top, r.right - r.left, h > 0 ? h : 0, TRUE);
    InvalidateRect(mainw, NULL, FALSE);
}

static void update_status(void)
{
    if (!show_status)
        return;
    DWORD s = 0, e = 0;
    SendMessageA(edit, EM_GETSEL, (WPARAM)&s, (LPARAM)&e);
    int line = (int)SendMessageA(edit, EM_LINEFROMCHAR, e, 0);
    int start = (int)SendMessageA(edit, EM_LINEINDEX, line, 0);
    char t[64];
    kit_fmt(t, sizeof t, "Ln %d, Col %d", line + 1, (int)e - start + 1);
    if (lstrcmpA(t, status_text)) {
        lstrcpyA(status_text, t);
        RECT r;
        GetClientRect(mainw, &r);
        r.top = r.bottom - STATUS_H;
        InvalidateRect(mainw, &r, FALSE);
    }
}

static HWND make_edit(const char *text)
{
    DWORD st = WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_NOHIDESEL | ES_WANTRETURN;
    if (!wrap)
        st |= WS_HSCROLL | ES_AUTOHSCROLL;
    HWND e = CreateWindowExA(WS_EX_CLIENTEDGE, "Edit", "", st, 0, 0, 10, 10, mainw, (HMENU)ID_EDIT, kit_inst, NULL);
    SendMessageA(e, EM_LIMITTEXT, 0, 0);
    SendMessageA(e, WM_SETFONT, (WPARAM)(fixed_font ? kit_font_fixed : prop_font), FALSE);
    if (text)
        SetWindowTextA(e, text);
    return e;
}

/* the edit's text without copying when EM_GETHANDLE works */
static char *get_text(int *len, BOOL *owned)
{
    int n = GetWindowTextLengthA(edit);
    *len = n;
    *owned = TRUE;
    char *b = kit_alloc(n + 1);
    if (b)
        GetWindowTextA(edit, b, n + 1);
    return b;
}

static BOOL modified(void) { return SendMessageA(edit, EM_GETMODIFY, 0, 0) != 0; }

static BOOL save_to(const char *p)
{
    int n;
    BOOL owned;
    char *t = get_text(&n, &owned);
    if (!t) {
        kit_msgbox(mainw, "There is not enough memory to save the file.", APP, MB_OK | MB_ICONEXCLAMATION);
        return FALSE;
    }
    HANDLE f = CreateFileA(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        kit_error(mainw, APP, "Cannot create the file %s.", p);
        kit_free(t);
        return FALSE;
    }
    DWORD put = 0;
    BOOL ok = WriteFile(f, t, n, &put, NULL) && (int)put == n;
    DWORD err = GetLastError();
    CloseHandle(f);
    kit_free(t);
    if (!ok) {
        SetLastError(err);
        kit_error(mainw, APP, "Cannot write the file %s. It may be incomplete.", p);
        return FALSE;
    }
    SendMessageA(edit, EM_SETMODIFY, FALSE, 0);
    kit_log("saved %s (%d bytes)", p, n);
    return TRUE;
}

static BOOL save_as(void)
{
    char p[MAX_PATH];
    lstrcpynA(p, path[0] ? path : "C:\\*.txt", sizeof p);
    if (!path[0])
        lstrcpyA(p, "C:\\");
    if (!kit_file_dialog(mainw, TRUE, "Save As", filter, "txt", p, sizeof p))
        return FALSE;
    if (!save_to(p))
        return FALSE;
    lstrcpynA(path, p, sizeof path);
    update_title();
    return TRUE;
}

static BOOL save(void)
{
    if (!path[0])
        return save_as();
    return save_to(path);
}

/* returns FALSE when the user cancels */
static BOOL confirm_discard(void)
{
    if (!modified())
        return TRUE;
    char m[MAX_PATH + 80];
    kit_fmt(m, sizeof m, "The text in the %s file has changed.\n\nDo you want to save the changes?",
            path[0] ? path : "Untitled");
    int r = kit_msgbox(mainw, m, APP, MB_YESNOCANCEL | MB_ICONEXCLAMATION);
    if (r == IDCANCEL)
        return FALSE;
    if (r == IDYES)
        return save();
    return TRUE;
}

static BOOL load(const char *p)
{
    HANDLE f = CreateFileA(p, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        kit_error(mainw, APP, "Cannot open the file %s.", p);
        return FALSE;
    }
    DWORD hi = 0, size = GetFileSize(f, &hi);
    if (hi || size > 64u * 1024 * 1024) {
        CloseHandle(f);
        kit_msgbox(mainw, "This file is too large for Jotter (the limit is 64 MB).", APP, MB_OK | MB_ICONEXCLAMATION);
        return FALSE;
    }
    char *raw = kit_alloc(size + 1);
    if (!raw) {
        CloseHandle(f);
        kit_msgbox(mainw, "There is not enough memory to open this file.", APP, MB_OK | MB_ICONEXCLAMATION);
        return FALSE;
    }
    DWORD got = 0, total = 0;
    while (total < size && ReadFile(f, raw + total, size - total, &got, NULL) && got)
        total += got;
    CloseHandle(f);
    /* LF -> CR LF, NUL -> space */
    DWORD lfs = 0;
    for (DWORD i = 0; i < total; i++)
        if (raw[i] == '\n' && (i == 0 || raw[i - 1] != '\r'))
            lfs++;
    char *t = raw;
    if (lfs) {
        t = kit_alloc(total + lfs + 1);
        if (!t) {
            kit_free(raw);
            kit_msgbox(mainw, "There is not enough memory to open this file.", APP, MB_OK | MB_ICONEXCLAMATION);
            return FALSE;
        }
        DWORD o = 0;
        for (DWORD i = 0; i < total; i++) {
            if (raw[i] == '\n' && (i == 0 || raw[i - 1] != '\r'))
                t[o++] = '\r';
            t[o++] = raw[i];
        }
        t[o] = 0;
        total = o;
        kit_free(raw);
    }
    for (DWORD i = 0; i < total; i++)
        if (!t[i])
            t[i] = ' ';
    t[total] = 0;
    HCURSOR old = SetCursor(LoadCursorA(NULL, IDC_WAIT));
    DWORD t0 = GetTickCount();
    SendMessageA(edit, EM_LIMITTEXT, 0, 0);
    SetWindowTextA(edit, t);
    SendMessageA(edit, EM_SETSEL, 0, 0);
    SendMessageA(edit, EM_SCROLLCARET, 0, 0);
    SendMessageA(edit, EM_SETMODIFY, FALSE, 0);
    SendMessageA(edit, EM_EMPTYUNDOBUFFER, 0, 0);
    SetCursor(old);
    kit_free(t);
    lstrcpynA(path, p, sizeof path);
    update_title();
    kit_log("opened %s: %u bytes, %d lines in %u ms", p, total, (int)SendMessageA(edit, EM_GETLINECOUNT, 0, 0),
            GetTickCount() - t0);
    return TRUE;
}

/* ------------------------------------------------------------------ search */
static int lowerc(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static BOOL find_next(HWND owner, BOOL quiet)
{
    if (!find_text[0])
        return FALSE;
    int n;
    BOOL owned;
    char *t = get_text(&n, &owned);
    if (!t)
        return FALSE;
    DWORD s = 0, e = 0;
    SendMessageA(edit, EM_GETSEL, (WPARAM)&s, (LPARAM)&e);
    int fl = lstrlenA(find_text), hit = -1;
    if (!find_up) {
        for (int i = (int)e; i + fl <= n; i++) {
            int k = 0;
            while (k < fl && (find_case ? t[i + k] == find_text[k] : lowerc((BYTE)t[i + k]) == lowerc((BYTE)find_text[k])))
                k++;
            if (k == fl) {
                hit = i;
                break;
            }
        }
    } else {
        for (int i = (int)s - 1; i >= 0; i--) {
            if (i + fl > n)
                continue;
            int k = 0;
            while (k < fl && (find_case ? t[i + k] == find_text[k] : lowerc((BYTE)t[i + k]) == lowerc((BYTE)find_text[k])))
                k++;
            if (k == fl) {
                hit = i;
                break;
            }
        }
    }
    kit_free(t);
    if (hit < 0) {
        if (!quiet) {
            char m[300];
            kit_fmt(m, sizeof m, "Cannot find \"%s\"", find_text);
            kit_msgbox(owner, m, APP, MB_OK | MB_ICONINFORMATION);
        }
        return FALSE;
    }
    SendMessageA(edit, EM_SETSEL, hit, hit + fl);
    SendMessageA(edit, EM_SCROLLCARET, 0, 0);
    update_status();
    return TRUE;
}

static BOOL sel_matches(void)
{
    DWORD s = 0, e = 0;
    SendMessageA(edit, EM_GETSEL, (WPARAM)&s, (LPARAM)&e);
    int fl = lstrlenA(find_text);
    if ((int)(e - s) != fl || !fl)
        return FALSE;
    int n;
    BOOL owned;
    char *t = get_text(&n, &owned);
    BOOL m = t && (find_case ? !memcmp(t + s, find_text, fl) : !kit_strnicmp(t + s, find_text, fl));
    kit_free(t);
    return m;
}

enum { F_WHAT = 200, F_WITH, F_CASE, F_UP, F_DOWN, F_NEXT, F_REPL, F_ALL };

static void read_find_fields(HWND d)
{
    kit_dlg_gettext(d, F_WHAT, find_text, sizeof find_text);
    if (GetDlgItem(d, F_WITH))
        kit_dlg_gettext(d, F_WITH, repl_text, sizeof repl_text);
    find_case = kit_dlg_checked(d, F_CASE);
    if (GetDlgItem(d, F_UP))
        find_up = kit_dlg_checked(d, F_UP);
}

static INT_PTR find_proc(HWND d, UINT m, WPARAM w, LPARAM l, void *ctx)
{
    BOOL replace = ctx != NULL;
    if (m == WM_INITDIALOG) {
        kit_dlg_settext(d, F_WHAT, find_text);
        if (replace)
            kit_dlg_settext(d, F_WITH, repl_text);
        kit_dlg_check(d, F_CASE, find_case);
        if (!replace) {
            kit_dlg_check(d, F_UP, find_up);
            kit_dlg_check(d, F_DOWN, !find_up);
        }
        return TRUE;
    }
    if (m != WM_COMMAND)
        return FALSE;
    switch (LOWORD(w)) {
    case IDOK:
    case F_NEXT:
        read_find_fields(d);
        if (!replace)
            find_up = kit_dlg_checked(d, F_UP);
        else
            find_up = FALSE;
        find_next(d, FALSE);
        return TRUE;
    case F_REPL:
        read_find_fields(d);
        find_up = FALSE;
        if (sel_matches()) {
            SendMessageA(edit, EM_REPLACESEL, TRUE, (LPARAM)repl_text);
        }
        find_next(d, FALSE);
        return TRUE;
    case F_ALL: {
        read_find_fields(d);
        find_up = FALSE;
        if (!find_text[0])
            return TRUE;
        SendMessageA(edit, EM_SETSEL, 0, 0);
        int count = 0;
        SendMessageA(edit, WM_SETREDRAW, FALSE, 0);
        while (find_next(d, TRUE)) {
            SendMessageA(edit, EM_REPLACESEL, TRUE, (LPARAM)repl_text);
            if (++count > 100000)
                break;
        }
        SendMessageA(edit, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(edit, NULL, TRUE);
        char msg[80];
        kit_fmt(msg, sizeof msg, "Replaced %d occurrence(s).", count);
        kit_msgbox(d, msg, APP, MB_OK | MB_ICONINFORMATION);
        return TRUE;
    }
    }
    return FALSE;
}

static void find_dialog(BOOL replace)
{
    /* seed with the selection when it is one short line */
    DWORD s = 0, e = 0;
    SendMessageA(edit, EM_GETSEL, (WPARAM)&s, (LPARAM)&e);
    if (e > s && e - s < sizeof find_text) {
        int n;
        BOOL owned;
        char *t = get_text(&n, &owned);
        if (t) {
            BOOL line = TRUE;
            for (DWORD i = s; i < e; i++)
                if (t[i] == '\r' || t[i] == '\n')
                    line = FALSE;
            if (line) {
                memcpy(find_text, t + s, e - s);
                find_text[e - s] = 0;
            }
            kit_free(t);
        }
    }
    HWND d = kit_dlg_begin(mainw, replace ? "Replace" : "Find", 360, replace ? 130 : 110);
    kit_dlg_item(d, "Static", "Fi&nd what:", WS_VISIBLE, 10, 14, 80, 16, 0);
    kit_dlg_item(d, "Edit", "", WS_VISIBLE | ES_AUTOHSCROLL, 90, 10, 170, 22, F_WHAT);
    int y = 40;
    if (replace) {
        kit_dlg_item(d, "Static", "Re&place with:", WS_VISIBLE, 10, y + 4, 80, 16, 0);
        kit_dlg_item(d, "Edit", "", WS_VISIBLE | ES_AUTOHSCROLL, 90, y, 170, 22, F_WITH);
        y += 32;
    }
    kit_dlg_item(d, "Button", "Match &case", WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 10, y + 20, 100, 18, F_CASE);
    if (!replace) {
        kit_dlg_item(d, "Button", "Direction", WS_VISIBLE | BS_GROUPBOX, 130, y - 4, 130, 44, 0);
        kit_dlg_item(d, "Button", "&Up", WS_VISIBLE | WS_TABSTOP | BS_AUTORADIOBUTTON | WS_GROUP, 140, y + 14, 50, 18, F_UP);
        kit_dlg_item(d, "Button", "&Down", WS_VISIBLE | BS_AUTORADIOBUTTON, 195, y + 14, 60, 18, F_DOWN);
    }
    kit_dlg_item(d, "Button", "&Find Next", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 272, 10, 80, 23, F_NEXT);
    if (replace) {
        kit_dlg_item(d, "Button", "&Replace", WS_VISIBLE | WS_TABSTOP, 272, 38, 80, 23, F_REPL);
        kit_dlg_item(d, "Button", "Replace &All", WS_VISIBLE | WS_TABSTOP, 272, 66, 80, 23, F_ALL);
        kit_dlg_item(d, "Button", "Cancel", WS_VISIBLE | WS_TABSTOP, 272, 94, 80, 23, IDCANCEL);
    } else
        kit_dlg_item(d, "Button", "Cancel", WS_VISIBLE | WS_TABSTOP, 272, 38, 80, 23, IDCANCEL);
    kit_dlg_run(d, find_proc, replace ? (void *)1 : NULL);
    SetFocus(edit);
}

static void go_to(void)
{
    char b[16];
    DWORD s = 0, e = 0;
    SendMessageA(edit, EM_GETSEL, (WPARAM)&s, (LPARAM)&e);
    kit_fmt(b, sizeof b, "%d", (int)SendMessageA(edit, EM_LINEFROMCHAR, e, 0) + 1);
    if (!kit_input(mainw, "Go To Line", "&Line number:", b, sizeof b))
        return;
    int n = 0, any = 0;
    for (char *p = b; *p >= '0' && *p <= '9'; p++, any = 1)
        n = n * 10 + (*p - '0');
    int lines = (int)SendMessageA(edit, EM_GETLINECOUNT, 0, 0);
    if (!any || n < 1 || n > lines) {
        kit_msgbox(mainw, "The line number is beyond the total number of lines.", "Jotter - Goto Line",
                   MB_OK | MB_ICONEXCLAMATION);
        return;
    }
    int idx = (int)SendMessageA(edit, EM_LINEINDEX, n - 1, 0);
    SendMessageA(edit, EM_SETSEL, idx, idx);
    SendMessageA(edit, EM_SCROLLCARET, 0, 0);
    update_status();
}

/* ------------------------------------------------------------------ commands */
static void set_wrap(BOOL on)
{
    if (on == wrap)
        return;
    int n;
    BOOL owned;
    char *t = get_text(&n, &owned);
    DWORD s = 0, e = 0;
    SendMessageA(edit, EM_GETSEL, (WPARAM)&s, (LPARAM)&e);
    BOOL mod = modified();
    wrap = on;
    HWND old = edit;
    edit = make_edit(t);
    DestroyWindow(old);
    kit_free(t);
    SendMessageA(edit, EM_SETSEL, s, e);
    SendMessageA(edit, EM_SCROLLCARET, 0, 0);
    SendMessageA(edit, EM_SETMODIFY, mod, 0);
    layout();
    SetFocus(edit);
    kit_set_setting("Jotter", "WordWrap", wrap);
}

static void update_menus(void)
{
    DWORD s = 0, e = 0;
    SendMessageA(edit, EM_GETSEL, (WPARAM)&s, (LPARAM)&e);
    kit_menu_enable(menubar, CM_UNDO, SendMessageA(edit, EM_CANUNDO, 0, 0) != 0);
    kit_menu_enable(menubar, CM_CUT, e > s);
    kit_menu_enable(menubar, CM_COPY, e > s);
    kit_menu_enable(menubar, CM_DELETE, e > s);
    kit_menu_enable(menubar, CM_PASTE, IsClipboardFormatAvailable(CF_TEXT));
    kit_menu_enable(menubar, CM_FINDNEXT, find_text[0] != 0);
    kit_menu_check(menubar, CM_WRAP, wrap);
    kit_menu_check(menubar, CM_FONT, fixed_font);
    kit_menu_check(menubar, CM_STATUS, show_status);
    kit_menu_enable(menubar, CM_PRINT, FALSE);
    kit_menu_enable(menubar, CM_PAGESETUP, FALSE);
}

static void command(int id)
{
    switch (id) {
    case CM_NEW:
        if (!confirm_discard())
            break;
        SetWindowTextA(edit, "");
        SendMessageA(edit, EM_SETMODIFY, FALSE, 0);
        path[0] = 0;
        update_title();
        break;
    case CM_OPEN: {
        if (!confirm_discard())
            break;
        char p[MAX_PATH];
        lstrcpynA(p, path[0] ? path : "C:\\", sizeof p);
        if (kit_file_dialog(mainw, FALSE, "Open", filter, NULL, p, sizeof p))
            load(p);
        break;
    }
    case CM_SAVE: save(); break;
    case CM_SAVEAS: save_as(); break;
    case CM_EXIT: SendMessageA(mainw, WM_CLOSE, 0, 0); break;
    case CM_UNDO: SendMessageA(edit, EM_UNDO, 0, 0); break;
    case CM_CUT: SendMessageA(edit, WM_CUT, 0, 0); break;
    case CM_COPY: SendMessageA(edit, WM_COPY, 0, 0); break;
    case CM_PASTE: SendMessageA(edit, WM_PASTE, 0, 0); break;
    case CM_DELETE: SendMessageA(edit, WM_CLEAR, 0, 0); break;
    case CM_SELALL: SendMessageA(edit, EM_SETSEL, 0, -1); break;
    case CM_TIMEDATE: {
        SYSTEMTIME st;
        GetLocalTime(&st);
        int h = st.wHour % 12;
        char t[64];
        kit_fmt(t, sizeof t, "%d:%02d %s %d/%d/%04d", h ? h : 12, st.wMinute, st.wHour < 12 ? "AM" : "PM", st.wMonth,
                st.wDay, st.wYear);
        SendMessageA(edit, EM_REPLACESEL, TRUE, (LPARAM)t);
        break;
    }
    case CM_FIND: find_dialog(FALSE); break;
    case CM_FINDNEXT:
        if (find_text[0])
            find_next(mainw, FALSE);
        else
            find_dialog(FALSE);
        break;
    case CM_REPLACE: find_dialog(TRUE); break;
    case CM_GOTO: go_to(); break;
    case CM_WRAP: set_wrap(!wrap); break;
    case CM_FONT:
        fixed_font = !fixed_font;
        SendMessageA(edit, WM_SETFONT, (WPARAM)(fixed_font ? kit_font_fixed : prop_font), TRUE);
        kit_set_setting("Jotter", "FixedFont", fixed_font);
        break;
    case CM_STATUS:
        show_status = !show_status;
        layout();
        kit_set_setting("Jotter", "StatusBar", show_status);
        break;
    case CM_ABOUT:
        kit_msgbox(mainw, "Jotter\nThe Infinity 95 text editor.", "About Jotter", MB_OK | MB_ICONINFORMATION);
        break;
    }
    SetFocus(edit);
    update_status();
}

static void build_menus(void)
{
    menubar = kit_menu_bar();
    HMENU f = kit_menu_popup(), e = kit_menu_popup(), s = kit_menu_popup(), o = kit_menu_popup(), v = kit_menu_popup(),
          h = kit_menu_popup();
    kit_menu_add(f, CM_NEW, "&New\tCtrl+N");
    kit_menu_add(f, CM_OPEN, "&Open...\tCtrl+O");
    kit_menu_add(f, CM_SAVE, "&Save\tCtrl+S");
    kit_menu_add(f, CM_SAVEAS, "Save &As...");
    kit_menu_sep(f);
    kit_menu_add(f, CM_PAGESETUP, "Page Se&tup...");
    kit_menu_add(f, CM_PRINT, "&Print\tCtrl+P");
    kit_menu_sep(f);
    kit_menu_add(f, CM_EXIT, "E&xit");
    kit_menu_add(e, CM_UNDO, "&Undo\tCtrl+Z");
    kit_menu_sep(e);
    kit_menu_add(e, CM_CUT, "Cu&t\tCtrl+X");
    kit_menu_add(e, CM_COPY, "&Copy\tCtrl+C");
    kit_menu_add(e, CM_PASTE, "&Paste\tCtrl+V");
    kit_menu_add(e, CM_DELETE, "De&lete\tDel");
    kit_menu_sep(e);
    kit_menu_add(e, CM_SELALL, "Select &All\tCtrl+A");
    kit_menu_add(e, CM_TIMEDATE, "Time/&Date\tF5");
    kit_menu_add(s, CM_FIND, "&Find...\tCtrl+F");
    kit_menu_add(s, CM_FINDNEXT, "Find &Next\tF3");
    kit_menu_add(s, CM_REPLACE, "&Replace...\tCtrl+H");
    kit_menu_add(s, CM_GOTO, "&Go To...\tCtrl+G");
    kit_menu_add(o, CM_WRAP, "&Word Wrap");
    kit_menu_add(o, CM_FONT, "&Fixed-width Font");
    kit_menu_add(v, CM_STATUS, "&Status Bar");
    kit_menu_add(h, CM_ABOUT, "&About Jotter");
    kit_menu_sub(menubar, f, "&File");
    kit_menu_sub(menubar, e, "&Edit");
    kit_menu_sub(menubar, s, "&Search");
    kit_menu_sub(menubar, o, "F&ormat");
    kit_menu_sub(menubar, v, "&View");
    kit_menu_sub(menubar, h, "&Help");
}

static LRESULT CALLBACK main_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_SIZE:
        if (edit)
            layout();
        return 0;
    case WM_SETFOCUS:
        if (edit)
            SetFocus(edit);
        return 0;
    case WM_INITMENUPOPUP:
        update_menus();
        return 0;
    case WM_TIMER:
        update_status();
        return 0;
    case WM_COMMAND:
        if (LOWORD(w) == ID_EDIT) {
            if (HIWORD(w) == EN_ERRSPACE || HIWORD(w) == EN_MAXTEXT)
                kit_msgbox(h, "There is not enough memory to complete this operation.", APP, MB_OK | MB_ICONEXCLAMATION);
            return 0;
        }
        if (LOWORD(w) >= CM_NEW)
            command(LOWORD(w));
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (show_status) {
            RECT r;
            GetClientRect(h, &r);
            RECT st = { 0, r.bottom - STATUS_H, r.right, r.bottom };
            FillRect(dc, &st, GetSysColorBrush(COLOR_BTNFACE));
            RECT pane = { r.right - 150, st.top + 2, r.right - 2, st.bottom - 1 };
            RECT pane0 = { 2, st.top + 2, r.right - 154, st.bottom - 1 };
            DrawEdge(dc, &pane0, BDR_SUNKENOUTER, BF_RECT);
            DrawEdge(dc, &pane, BDR_SUNKENOUTER, BF_RECT);
            HGDIOBJ of = SelectObject(dc, kit_font);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
            RECT tx = { pane.left + 6, pane.top, pane.right, pane.bottom };
            DrawTextA(dc, status_text, -1, &tx, DT_SINGLELINE | DT_VCENTER);
            SelectObject(dc, of);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CLOSE:
        if (confirm_discard())
            DestroyWindow(h);
        return 0;
    case WM_QUERYENDSESSION:
        return confirm_discard();
    case WM_DESTROY: {
        RECT wr;
        GetWindowRect(h, &wr);
        if (!IsIconic(h)) {
            kit_set_setting("Jotter", "X", wr.left);
            kit_set_setting("Jotter", "Y", wr.top);
            kit_set_setting("Jotter", "W", wr.right - wr.left);
            kit_set_setting("Jotter", "H", wr.bottom - wr.top);
        }
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcA(h, m, w, l);
}

static const kit_accel accels[] = {
    { 1, 0, 0, 'N', CM_NEW }, { 1, 0, 0, 'O', CM_OPEN }, { 1, 0, 0, 'S', CM_SAVE }, { 1, 0, 0, 'F', CM_FIND },
    { 0, 0, 0, VK_F3, CM_FINDNEXT }, { 1, 0, 0, 'H', CM_REPLACE }, { 1, 0, 0, 'G', CM_GOTO },
    { 0, 0, 0, VK_F5, CM_TIMEDATE }, { 1, 0, 0, 'A', CM_SELALL },
};

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    kit_init(inst);
    LOGFONTA lf;
    memset(&lf, 0, sizeof lf);
    lf.lfHeight = 13;
    lstrcpyA(lf.lfFaceName, "MS Sans Serif");
    prop_font = CreateFontIndirectA(&lf);
    if (!prop_font)
        prop_font = kit_font;
    wrap = kit_get_setting("Jotter", "WordWrap", 0) != 0;
    fixed_font = kit_get_setting("Jotter", "FixedFont", 1) != 0;
    show_status = kit_get_setting("Jotter", "StatusBar", 1) != 0;
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = main_proc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconA(inst, MAKEINTRESOURCEA(1));
    if (!wc.hIcon)
        wc.hIcon = LoadIconA(NULL, IDI_APPLICATION);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "JotterMain";
    RegisterClassA(&wc);
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int x = (int)kit_get_setting("Jotter", "X", 80), y = (int)kit_get_setting("Jotter", "Y", 60);
    int w = (int)kit_get_setting("Jotter", "W", 640), hh = (int)kit_get_setting("Jotter", "H", 460);
    if (w < 200 || w > sw) w = 640 < sw ? 640 : sw;
    if (hh < 150 || hh > sh) hh = 460 < sh ? 460 : sh;
    if (x < 0 || x > sw - 80) x = 80;
    if (y < 0 || y > sh - 80) y = 60;
    mainw = CreateWindowExA(0, "JotterMain", APP, WS_OVERLAPPEDWINDOW, x, y, w, hh, NULL, NULL, inst, NULL);
    if (!mainw)
        return 1;
    edit = make_edit(NULL);
    build_menus();
    kit_menu_set(mainw, menubar);
    layout();
    update_title();
    ShowWindow(mainw, show);
    UpdateWindow(mainw);
    SetTimer(mainw, 1, 200, NULL);
    /* command line: one file name, quoted or not */
    char p[MAX_PATH];
    const char *c = cmd;
    while (*c == ' ')
        c++;
    int k = 0;
    if (*c == '"') {
        c++;
        while (*c && *c != '"' && k < MAX_PATH - 1)
            p[k++] = *c++;
    } else
        while (*c && k < MAX_PATH - 1)
            p[k++] = *c++;
    p[k] = 0;
    while (k && p[k - 1] == ' ')
        p[--k] = 0;
    if (p[0]) {
        char full[MAX_PATH];
        if (!GetFullPathNameA(p, sizeof full, full, NULL))
            lstrcpynA(full, p, sizeof full);
        if (kit_exists(full))
            load(full);
        else {
            char m[MAX_PATH + 100];
            kit_fmt(m, sizeof m, "Cannot find the %s file.\n\nDo you want to create a new file?", full);
            if (kit_msgbox(mainw, m, APP, MB_YESNOCANCEL | MB_ICONEXCLAMATION) == IDYES) {
                HANDLE f = CreateFileA(full, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
                if (f != INVALID_HANDLE_VALUE) {
                    CloseHandle(f);
                    lstrcpynA(path, full, sizeof path);
                    update_title();
                } else
                    kit_error(mainw, APP, "Cannot create the file %s.", full);
            }
        }
    }
    SetFocus(edit);
    return kit_run(mainw, accels, KIT_ARRAY(accels));
}
