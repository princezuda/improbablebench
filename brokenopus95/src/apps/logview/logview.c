/* Log Viewer (LOGVIEW.EXE): the always-on system logs.
 *
 * One tab per log in C:\INFINITY\LOGS (SYSTEM, FAULT, DOS, NET, APP, DRIVER),
 * each line split into time, channel and message. The view follows new
 * lines as they are written (auto-refresh every two seconds, appending only
 * what is new), searches with Find Next or filters to matching lines, and
 * copies the selected lines. When a log file is missing it reads the
 * kernel's in-memory copy instead (SYS_LOG_READ).
 *
 * Command line: LOGVIEW.EXE [SYSTEM|FAULT|DOS|NET|APP|DRIVER]
 */
#include "../../win32/infimg/appkit/kit.h"
#include "sys.h"

#define APP "Log Viewer"
enum { ID_LIST = 10, ID_FIND, ID_NEXT, ID_FILTER, ID_AUTO,
       CM_REFRESH = 100, CM_COPY, CM_SELALL, CM_FIND, CM_NEXT, CM_AUTO, CM_CLEARVIEW, CM_OPENJOT, CM_EXIT, CM_ABOUT,
       CM_TAB0 = 150 };

#define NLOG 6
static const char *log_names[NLOG] = { "SYSTEM", "FAULT", "DOS", "NET", "APP", "DRIVER" };
static const int log_chan[NLOG] = { -1, 1, 2, 3, 4, 5 };   /* SYS_LOG_READ channel; -1 = all */

static HWND mainw, list, findbox, nextbtn, filterchk, autochk;
static HMENU menubar;
static int cur_tab;
static DWORD read_pos;          /* bytes of the file already shown */
static DWORD file_size;
static BOOL from_memory;
static char pending[1024];      /* a partial last line */
static int npending;
static BOOL auto_refresh = TRUE, filtering;
static char status[200];
static int tab_x[NLOG + 1];

#define TAB_H 24
#define BAR_H 30
#define STATUS_H 20

static void log_path(int t, char *p, int n) { kit_fmt(p, n, "C:\\INFINITY\\LOGS\\%s.LOG", log_names[t]); }

static void set_status(const char *s)
{
    lstrcpynA(status, s, sizeof status);
    RECT r;
    GetClientRect(mainw, &r);
    r.top = r.bottom - STATUS_H;
    InvalidateRect(mainw, &r, FALSE);
}

static void show_counts(void)
{
    char s[200];
    kit_fmt(s, sizeof s, "%s.LOG: %d line(s)%s, %u bytes%s%s", log_names[cur_tab], kitlist_count(list),
            filtering ? " matching" : "", file_size, from_memory ? " (from memory; the file is not there)" : "",
            auto_refresh ? "    Auto-refresh on" : "");
    set_status(s);
}

static BOOL line_matches(const char *line)
{
    if (!filtering)
        return TRUE;
    char pat[128];
    GetWindowTextA(findbox, pat, sizeof pat);
    return !pat[0] || kit_stristr(line, pat) != NULL;
}

/* "[   12.345] SYS   message" */
static void add_line(const char *line, int len)
{
    char buf[1100];
    if (len > (int)sizeof buf - 1)
        len = sizeof buf - 1;
    memcpy(buf, line, len);
    buf[len] = 0;
    while (len && (buf[len - 1] == '\r' || buf[len - 1] == '\n'))
        buf[--len] = 0;
    if (!len)
        return;
    if (!line_matches(buf))
        return;
    char tm[24] = "", ch[12] = "";
    const char *msg = buf;
    if (buf[0] == '[') {
        const char *e = buf + 1;
        while (*e && *e != ']')
            e++;
        if (*e == ']') {
            int n = (int)(e - buf - 1);
            const char *s = buf + 1;
            while (*s == ' ' && n > 0) {
                s++;
                n--;
            }
            if (n > (int)sizeof tm - 1)
                n = sizeof tm - 1;
            memcpy(tm, s, n);
            tm[n] = 0;
            e++;
            while (*e == ' ')
                e++;
            int k = 0;
            while (e[k] && e[k] != ' ' && k < (int)sizeof ch - 1) {
                ch[k] = e[k];
                k++;
            }
            ch[k] = 0;
            e += k;
            while (*e == ' ')
                e++;
            msg = e;
        }
    }
    int icon = KI_LOG;
    if (!lstrcmpA(ch, "FAULT") || kit_stristr(msg, "error") || kit_stristr(msg, "fail") || kit_stristr(msg, "cannot"))
        icon = KI_SYSFILE;
    int i = kitlist_add(list, tm, icon, 0);
    kitlist_set_text(list, i, 1, ch);
    kitlist_set_text(list, i, 2, msg);
}

static void add_text(const char *t, DWORD n)
{
    DWORD s = 0;
    for (DWORD i = 0; i < n; i++) {
        if (t[i] == '\n') {
            if (npending) {
                int take = (int)(i - s);
                if (npending + take > (int)sizeof pending - 1)
                    take = sizeof pending - 1 - npending;
                memcpy(pending + npending, t + s, take);
                npending += take;
                add_line(pending, npending);
                npending = 0;
            } else
                add_line(t + s, (int)(i - s));
            s = i + 1;
        }
    }
    int rest = (int)(n - s);
    if (rest > 0) {
        if (npending + rest > (int)sizeof pending - 1)
            rest = sizeof pending - 1 - npending;
        memcpy(pending + npending, t + s, rest);
        npending += rest;
    }
}

static BOOL at_bottom(void)
{
    int n = kitlist_count(list);
    if (!n)
        return TRUE;
    SCROLLINFO si;
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SIF_ALL;
    if (!GetScrollInfo(list, SB_VERT, &si))
        return TRUE;
    return si.nPos + (int)si.nPage >= si.nMax - 20;
}

/* read what is new; full = start again */
static void load(BOOL full)
{
    char p[MAX_PATH];
    log_path(cur_tab, p, sizeof p);
    BOOL follow = full || at_bottom();
    if (full) {
        kitlist_clear(list);
        read_pos = 0;
        npending = 0;
    }
    HANDLE f = CreateFileA(p, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        /* the kernel keeps the recent part of every log in memory */
        if (!full && from_memory)
            return;
        from_memory = TRUE;
        static char buf[256 * 1024 + 1];
        u32 n = SYSCALL(SYS_LOG_READ, (u32)log_chan[cur_tab], (u32)buf,
                        sizeof buf - 1);
        if (SYSERR(n))
            n = 0;
        kitlist_clear(list);
        npending = 0;
        add_text(buf, n);
        file_size = n;
    } else {
        from_memory = FALSE;
        DWORD size = GetFileSize(f, NULL);
        if (size < read_pos) {
            /* the file was rotated: start over */
            kitlist_clear(list);
            read_pos = 0;
            npending = 0;
            follow = TRUE;
        }
        if (size > read_pos) {
            SetFilePointer(f, (LONG)read_pos, NULL, FILE_BEGIN);
            DWORD want = size - read_pos;
            char *buf = kit_alloc(want + 1);
            DWORD got = 0;
            if (buf && ReadFile(f, buf, want, &got, NULL)) {
                add_text(buf, got);
                read_pos += got;
            }
            kit_free(buf);
        }
        file_size = size;
        CloseHandle(f);
    }
    kitlist_redraw(list);
    if (follow && kitlist_count(list))
        kitlist_ensure_visible(list, kitlist_count(list) - 1);
    show_counts();
}

static void select_tab(int t)
{
    if (t < 0 || t >= NLOG)
        return;
    cur_tab = t;
    load(TRUE);
    RECT r;
    kit_client_rect(mainw, &r);
    r.bottom = r.top + TAB_H + 2;
    InvalidateRect(mainw, &r, FALSE);
    char title[64];
    kit_fmt(title, sizeof title, "%s.LOG - %s", log_names[t], APP);
    SetWindowTextA(mainw, title);
    for (int i = 0; i < NLOG; i++)
        kit_menu_check(menubar, CM_TAB0 + i, i == t);
}

static void find_next(void)
{
    char pat[128];
    GetWindowTextA(findbox, pat, sizeof pat);
    if (!pat[0]) {
        SetFocus(findbox);
        return;
    }
    int n = kitlist_count(list), start = kitlist_focus(list) + 1;
    for (int k = 0; k < n; k++) {
        int i = (start + k) % n;
        kl_item *it = kitlist_item(list, i);
        for (int c = 0; c < 3; c++)
            if (it->text[c] && kit_stristr(it->text[c], pat)) {
                kitlist_set_focus(list, i);
                SetFocus(list);
                char s[200];
                kit_fmt(s, sizeof s, "Found \"%s\" on line %d%s", pat, i + 1, i < start - 1 ? " (search wrapped)" : "");
                set_status(s);
                return;
            }
    }
    char m[200];
    kit_fmt(m, sizeof m, "Cannot find \"%s\" in %s.LOG.", pat, log_names[cur_tab]);
    kit_msgbox(mainw, m, APP, MB_OK | MB_ICONINFORMATION);
}

static void copy_selected(void)
{
    int n = kitlist_count(list), size = 1, sel = kitlist_sel_count(list);
    if (!sel) {
        MessageBeep(0);
        return;
    }
    for (int i = kitlist_next_sel(list, -1); i >= 0; i = kitlist_next_sel(list, i)) {
        kl_item *it = kitlist_item(list, i);
        for (int c = 0; c < 3; c++)
            size += (it->text[c] ? lstrlenA(it->text[c]) : 0) + 2;
        size += 4;
    }
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!g)
        return;
    char *p = GlobalLock(g);
    p[0] = 0;
    for (int i = kitlist_next_sel(list, -1); i >= 0; i = kitlist_next_sel(list, i)) {
        kl_item *it = kitlist_item(list, i);
        char line[1200];
        kit_fmt(line, sizeof line, "[%s] %-5s %s\r\n", it->text[0] ? it->text[0] : "", it->text[1] ? it->text[1] : "",
                it->text[2] ? it->text[2] : "");
        lstrcatA(p, line);
    }
    GlobalUnlock(g);
    if (OpenClipboard(mainw)) {
        EmptyClipboard();
        SetClipboardData(CF_TEXT, g);
        CloseClipboard();
        char s[80];
        kit_fmt(s, sizeof s, "%d line(s) copied to the clipboard", sel);
        set_status(s);
    } else
        GlobalFree(g);
    (void)n;
}

static void command(int id)
{
    if (id >= CM_TAB0 && id < CM_TAB0 + NLOG) {
        select_tab(id - CM_TAB0);
        return;
    }
    switch (id) {
    case CM_REFRESH: load(TRUE); break;
    case CM_COPY: copy_selected(); break;
    case CM_SELALL: kitlist_select_all(list, TRUE); break;
    case CM_FIND: SetFocus(findbox); SendMessageA(findbox, EM_SETSEL, 0, -1); break;
    case ID_NEXT:
    case CM_NEXT: find_next(); break;
    case ID_FILTER:
        filtering = SendMessageA(filterchk, BM_GETCHECK, 0, 0) == BST_CHECKED;
        load(TRUE);
        break;
    case ID_AUTO:
    case CM_AUTO:
        auto_refresh = !auto_refresh;
        SendMessageA(autochk, BM_SETCHECK, auto_refresh ? BST_CHECKED : 0, 0);
        kit_menu_check(menubar, CM_AUTO, auto_refresh);
        show_counts();
        break;
    case CM_OPENJOT: {
        char p[MAX_PATH], args[MAX_PATH + 4];
        log_path(cur_tab, p, sizeof p);
        kit_fmt(args, sizeof args, "\"%s\"", p);
        kit_run_program(mainw, "C:\\INFINITY\\JOTTER.EXE", args, "C:\\INFINITY\\LOGS");
        break;
    }
    case CM_EXIT: DestroyWindow(mainw); break;
    case CM_ABOUT:
        kit_msgbox(mainw, "Log Viewer\nShows the Infinity 95 system logs as they are written.", "About Log Viewer",
                   MB_OK | MB_ICONINFORMATION);
        break;
    }
}

static void layout(void)
{
    RECT r;
    kit_client_rect(mainw, &r);
    int y = r.top + TAB_H + 4;
    MoveWindow(findbox, 50, y + 3, 200, 22, TRUE);
    MoveWindow(nextbtn, 254, y + 3, 76, 22, TRUE);
    MoveWindow(filterchk, 340, y + 5, 150, 18, TRUE);
    MoveWindow(autochk, 494, y + 5, 110, 18, TRUE);
    int ly = y + BAR_H;
    MoveWindow(list, 4, ly, r.right - 8, r.bottom - ly - STATUS_H - 2, TRUE);
}

static void paint(HDC dc)
{
    RECT r;
    kit_client_rect(mainw, &r);
    RECT full;
    GetClientRect(mainw, &full);
    HGDIOBJ of = SelectObject(dc, kit_font);
    SetBkMode(dc, TRANSPARENT);
    RECT top = { 0, r.top, full.right, r.top + TAB_H + 4 + BAR_H };
    FillRect(dc, &top, GetSysColorBrush(COLOR_BTNFACE));
    int x = 4;
    for (int i = 0; i < NLOG; i++) {
        SIZE sz;
        GetTextExtentPoint32A(dc, log_names[i], lstrlenA(log_names[i]), &sz);
        int w = sz.cx + 20;
        tab_x[i] = x;
        BOOL sel = i == cur_tab;
        RECT t = { x, r.top + (sel ? 2 : 4), x + w, r.top + TAB_H + 4 };
        DrawEdge(dc, &t, EDGE_RAISED, BF_LEFT | BF_TOP | BF_RIGHT);
        RECT tx = t;
        SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
        DrawTextA(dc, log_names[i], -1, &tx, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        x += w;
    }
    tab_x[NLOG] = x;
    RECT line = { 0, r.top + TAB_H + 3, full.right, r.top + TAB_H + 5 };
    DrawEdge(dc, &line, EDGE_ETCHED, BF_TOP);
    RECT fl = { 8, r.top + TAB_H + 4, 48, r.top + TAB_H + 4 + BAR_H };
    DrawTextA(dc, "Find:", -1, &fl, DT_SINGLELINE | DT_VCENTER);
    RECT st = { 0, full.bottom - STATUS_H, full.right, full.bottom };
    FillRect(dc, &st, GetSysColorBrush(COLOR_BTNFACE));
    RECT pane = { 2, st.top + 2, full.right - 2, st.bottom - 1 };
    DrawEdge(dc, &pane, BDR_SUNKENOUTER, BF_RECT);
    RECT tx = { pane.left + 4, pane.top, pane.right - 4, pane.bottom };
    DrawTextA(dc, status, -1, &tx, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, of);
}

static LRESULT CALLBACK main_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_SIZE:
        if (list)
            layout();
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paint(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        RECT r;
        kit_client_rect(h, &r);
        int x = (short)LOWORD(l), y = (short)HIWORD(l);
        if (y >= r.top && y < r.top + TAB_H + 4)
            for (int i = 0; i < NLOG; i++)
                if (x >= tab_x[i] && x < tab_x[i + 1]) {
                    select_tab(i);
                    break;
                }
        return 0;
    }
    case WM_TIMER:
        if (auto_refresh)
            load(FALSE);
        return 0;
    case WM_SETFOCUS:
        if (list)
            SetFocus(list);
        return 0;
    case WM_COMMAND:
        if (LOWORD(w) == ID_FIND) {
            if (HIWORD(w) == KITEN_RETURN)
                find_next();
            else if (HIWORD(w) == EN_CHANGE && filtering)
                load(TRUE);
            return 0;
        }
        command(LOWORD(w));
        return 0;
    case WM_NOTIFY: {
        kl_notify *n = (kl_notify *)l;
        if (n->hdr.idFrom == ID_LIST && n->hdr.code == KLN_KEYDOWN) {
            BOOL ctrl = GetKeyState(VK_CONTROL) < 0;
            if (ctrl && n->key == 'C')
                copy_selected();
            else if (ctrl && n->key == 'A')
                kitlist_select_all(list, TRUE);
            else if (n->key == VK_F3)
                find_next();
            else if (n->key == VK_F5)
                load(TRUE);
            else if (n->key == VK_TAB)
                SetFocus(findbox);
        } else if (n->hdr.idFrom == ID_LIST && n->hdr.code == KLN_RCLICK) {
            HMENU pm = kit_menu_popup();
            kit_menu_add(pm, CM_COPY, "&Copy");
            kit_menu_add(pm, CM_SELALL, "Select &All");
            kit_menu_sep(pm);
            kit_menu_add(pm, CM_REFRESH, "&Refresh");
            UINT id = kit_menu_track(pm, h, n->pt.x, n->pt.y);
            if (id)
                command(id);
        } else if (n->hdr.idFrom == ID_LIST && n->hdr.code == KLN_ACTIVATE) {
            kl_item *it = kitlist_item(list, n->item);
            if (it) {
                char t[1200];
                kit_fmt(t, sizeof t, "Time: %s\nChannel: %s\n\n%s", it->text[0] ? it->text[0] : "",
                        it->text[1] ? it->text[1] : "", it->text[2] ? it->text[2] : "");
                kit_msgbox(h, t, "Log Entry", MB_OK);
            }
        }
        return 0;
    }
    case WM_DESTROY:
        kit_set_setting("LogView", "Tab", cur_tab);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

static const kit_accel accels[] = { { 0, 0, 0, VK_F5, CM_REFRESH }, { 0, 0, 0, VK_F3, CM_NEXT }, { 1, 0, 0, 'F', CM_FIND } };

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    kit_init(inst);
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = main_proc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconA(inst, MAKEINTRESOURCEA(1));
    if (!wc.hIcon)
        wc.hIcon = LoadIconA(NULL, IDI_APPLICATION);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "InfLogView";
    RegisterClassA(&wc);
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    mainw = CreateWindowExA(0, "InfLogView", APP, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, 40, 40, sw > 800 ? 760 : sw - 20,
                            sh > 600 ? 520 : sh - 40, NULL, NULL, inst, NULL);
    if (!mainw)
        return 1;
    list = kitlist_create(mainw, ID_LIST, 0);
    kitlist_add_column(list, "Time", 80, TRUE);
    kitlist_add_column(list, "Channel", 60, FALSE);
    kitlist_add_column(list, "Message", 1200, FALSE);
    kitlist_set_view(list, KL_DETAILS);
    kitlist_set_empty_text(list, "This log is empty.");
    findbox = CreateWindowExA(WS_EX_CLIENTEDGE, kit_edit_class(), "", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0,
                              10, 10, mainw, (HMENU)ID_FIND, inst, NULL);
    SendMessageA(findbox, WM_SETFONT, (WPARAM)kit_font, 0);
    kit_edit_keys(findbox);
    nextbtn = CreateWindowExA(0, "Button", "Find &Next", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0, 0, 10, 10, mainw,
                              (HMENU)ID_NEXT, inst, NULL);
    filterchk = CreateWindowExA(0, "Button", "Only &matching lines", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 0,
                                0, 10, 10, mainw, (HMENU)ID_FILTER, inst, NULL);
    autochk = CreateWindowExA(0, "Button", "A&uto-refresh", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_CHECKBOX, 0, 0, 10, 10,
                              mainw, (HMENU)ID_AUTO, inst, NULL);
    SendMessageA(nextbtn, WM_SETFONT, (WPARAM)kit_font, 0);
    SendMessageA(filterchk, WM_SETFONT, (WPARAM)kit_font, 0);
    SendMessageA(autochk, WM_SETFONT, (WPARAM)kit_font, 0);
    SendMessageA(autochk, BM_SETCHECK, BST_CHECKED, 0);
    menubar = kit_menu_bar();
    HMENU f = kit_menu_popup(), e = kit_menu_popup(), v = kit_menu_popup(), hp = kit_menu_popup();
    kit_menu_add(f, CM_OPENJOT, "Open in &Jotter");
    kit_menu_sep(f);
    kit_menu_add(f, CM_EXIT, "E&xit");
    kit_menu_add(e, CM_COPY, "&Copy\tCtrl+C");
    kit_menu_add(e, CM_SELALL, "Select &All\tCtrl+A");
    kit_menu_sep(e);
    kit_menu_add(e, CM_FIND, "&Find...\tCtrl+F");
    kit_menu_add(e, CM_NEXT, "Find &Next\tF3");
    for (int i = 0; i < NLOG; i++) {
        char t[32];
        kit_fmt(t, sizeof t, "&%d  %s.LOG", i + 1, log_names[i]);
        kit_menu_add(v, CM_TAB0 + i, t);
    }
    kit_menu_sep(v);
    kit_menu_add(v, CM_REFRESH, "&Refresh\tF5");
    kit_menu_add(v, CM_AUTO, "&Auto-refresh");
    kit_menu_check(v, CM_AUTO, TRUE);
    kit_menu_add(hp, CM_ABOUT, "&About Log Viewer");
    kit_menu_sub(menubar, f, "&File");
    kit_menu_sub(menubar, e, "&Edit");
    kit_menu_sub(menubar, v, "&View");
    kit_menu_sub(menubar, hp, "&Help");
    kit_menu_set(mainw, menubar);
    layout();
    int tab = (int)kit_get_setting("LogView", "Tab", 0);
    for (int i = 0; i < NLOG; i++) {
        const char *c = cmd;
        while (*c == ' ')
            c++;
        if (*c && !kit_strnicmp(c, log_names[i], lstrlenA(log_names[i])))
            tab = i;
    }
    ShowWindow(mainw, show);
    UpdateWindow(mainw);
    select_tab(tab >= 0 && tab < NLOG ? tab : 0);
    SetTimer(mainw, 1, 2000, NULL);
    SetFocus(list);
    return kit_run(mainw, accels, KIT_ARRAY(accels));
}
