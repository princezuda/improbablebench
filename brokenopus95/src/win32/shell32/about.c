/* ShellAbout (the "About Infinity 95" box with the infinity mark) and the Run dialog. */
#include "sh.h"

typedef struct {
    char title[256], line1[256], other[512];
    HICON icon;
    volatile BOOL done;
    HWND edit;
    int result;
} ABOUT;

static LRESULT CALLBACK about_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    ABOUT *a = (ABOUT *)GetWindowLongPtrA(h, GWLP_USERDATA);
    switch (m) {
    case WM_CREATE:
        SetWindowLongPtrA(h, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTA *)lp)->lpCreateParams);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        /* banner */
        RECT b = { 0, 0, r.right, 70 };
        HBRUSH navy = CreateSolidBrush(RGB(0, 0, 96));
        FillRect(dc, &b, navy);
        DeleteObject(navy);
        ui_draw_infinity(dc, 14, 12, 84, 46);
        SetBkMode(dc, TRANSPARENT);
        LOGFONTA lf;
        memset(&lf, 0, sizeof lf);
        lf.lfHeight = -26;
        lf.lfWeight = FW_BOLD;
        lstrcpyA(lf.lfFaceName, "Arial");
        HFONT big = CreateFontIndirectA(&lf);
        HGDIOBJ of = SelectObject(dc, big);
        SetTextColor(dc, RGB(255, 255, 255));
        TextOutA(dc, 112, 12, "Infinity", 8);
        SIZE sz;
        GetTextExtentPoint32A(dc, "Infinity ", 9, &sz);
        SetTextColor(dc, RGB(255, 200, 40));
        TextOutA(dc, 112 + sz.cx, 12, "95", 2);
        SelectObject(dc, ui_font());
        SetTextColor(dc, RGB(200, 210, 255));
        TextOutA(dc, 114, 46, "Version 4.00.950", 16);
        SelectObject(dc, of);
        DeleteObject(big);
        if (a) {
            SelectObject(dc, ui_font());
            SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
            if (a->icon)
                DrawIconEx(dc, 16, 84, a->icon, 32, 32, 0, NULL, DI_NORMAL);
            else
                ui_draw_infinity(dc, 14, 90, 36, 20);
            RECT t = { 64, 84, r.right - 16, 200 };
            char text[1400];
            MEMORYSTATUS ms;
            ms.dwLength = sizeof ms;
            GlobalMemoryStatus(&ms);
            char owner[128] = "Infinity User";
            lr_get_string(HKEY_LOCAL_MACHINE, "Software\\Microsoft\\Windows\\CurrentVersion", "RegisteredOwner", owner,
                          sizeof owner);
            sh_fmt(text, sizeof text,
                   "%s\nCopyright \xA9 Infinity 95 authors\n\nThis product is licensed to:\n%s\n%s%s"
                   "\nPhysical memory available to Infinity 95:  %u KB\nSystem resources:  %u%% free",
                   a->line1, owner, a->other[0] ? "\n" : "", a->other, (unsigned)(ms.dwTotalPhys / 1024),
                   (unsigned)(100 - ms.dwMemoryLoad));
            DrawTextA(dc, text, -1, &t, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
            /* etched separator above the button */
            RECT e = { 12, r.bottom - 48, r.right - 12, r.bottom - 46 };
            DrawEdge(dc, &e, EDGE_ETCHED, BF_TOP);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL) {
            if (a)
                a->done = TRUE;
            DestroyWindow(h);
        }
        return 0;
    case WM_CLOSE:
        if (a)
            a->done = TRUE;
        DestroyWindow(h);
        return 0;
    }
    return DefWindowProcA(h, m, wp, lp);
}

static void register_class(const char *name, WNDPROC proc)
{
    WNDCLASSA wc;
    if (GetClassInfoA(sh_inst, name, &wc))
        return;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = proc;
    wc.hInstance = sh_inst;
    wc.hbrBackground = (HBRUSH)(COLOR_3DFACE + 1);
    wc.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    wc.lpszClassName = name;
    RegisterClassA(&wc);
}

INT WINAPI ShellAboutA(HWND owner, LPCSTR app, LPCSTR other, HICON icon)
{
    ABOUT a;
    memset(&a, 0, sizeof a);
    /* "Title#First line": the part before # goes into the title bar */
    char tmp[256];
    lstrcpynA(tmp, app ? app : "Infinity 95", sizeof tmp);
    char *hash = StrChrA(tmp, '#');
    if (hash) {
        *hash = 0;
        sh_fmt(a.title, sizeof a.title, "About %s", tmp);
        lstrcpynA(a.line1, hash + 1, sizeof a.line1);
    } else {
        sh_fmt(a.title, sizeof a.title, "About %s", tmp);
        lstrcpynA(a.line1, tmp, sizeof a.line1);
    }
    if (other)
        lstrcpynA(a.other, other, sizeof a.other);
    a.icon = icon;
    register_class("InfShAbout", about_proc);
    HWND h = CreateWindowExA(WS_EX_DLGMODALFRAME, "InfShAbout", a.title, WS_POPUP | WS_CAPTION | WS_SYSMENU, 0, 0, 420,
                             330, owner, NULL, sh_inst, &a);
    if (!h)
        return FALSE;
    RECT r;
    GetClientRect(h, &r);
    HWND ok = CreateWindowExA(0, "Button", "OK", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                              r.right - 96, r.bottom - 36, 80, 24, h, (HMENU)IDOK, sh_inst, NULL);
    SendMessageA(ok, WM_SETFONT, (WPARAM)ui_font(), 0);
    ui_center(h, owner);
    SetFocus(ok);
    ui_modal_loop(h, owner, &a.done);
    return TRUE;
}

INT WINAPI ShellAboutW(HWND owner, LPCWSTR app, LPCWSTR other, HICON icon)
{
    char a[256], o[512];
    return ShellAboutA(owner, sh_w2a(app, a, sizeof a), sh_w2a(other, o, sizeof o), icon);
}


/* ------------------------------------------------------------------ Run... */
typedef struct {
    volatile BOOL done;
    HWND edit;
    char dir[MAX_PATH];
} RUNDLG;

static LRESULT CALLBACK run_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    RUNDLG *d = (RUNDLG *)GetWindowLongPtrA(h, GWLP_USERDATA);
    switch (m) {
    case WM_CREATE:
        SetWindowLongPtrA(h, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTA *)lp)->lpCreateParams);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        DrawIconEx(dc, 14, 14, shell_icon(SI_RUN, 32), 32, 32, 0, NULL, DI_NORMAL);
        SetBkMode(dc, TRANSPARENT);
        SelectObject(dc, ui_font());
        RECT t = { 60, 14, 330, 50 };
        DrawTextA(dc, "Type the name of a program, folder, or document, and Infinity 95 will open it for you.", -1,
                  &t, DT_WORDBREAK);
        TextOutA(dc, 14, 62, "Open:", 5);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_COMMAND:
        if (!d)
            break;
        if (LOWORD(wp) == IDOK) {
            char cmd[MAX_PATH * 2], file[MAX_PATH];
            GetWindowTextA(d->edit, cmd, sizeof cmd);
            if (!cmd[0])
                return 0;
            /* split "program args" */
            lstrcpynA(file, cmd, MAX_PATH);
            char *args = PathGetArgsA(file);
            if (*args)
                args[-1] = 0;
            PathUnquoteSpacesA(file);
            SHELLEXECUTEINFOA sei;
            memset(&sei, 0, sizeof sei);
            sei.cbSize = sizeof sei;
            sei.hwnd = h;
            sei.lpFile = file;
            sei.lpParameters = *PathGetArgsA(cmd) ? PathGetArgsA(cmd) : NULL;
            sei.lpDirectory = d->dir[0] ? d->dir : NULL;
            sei.nShow = SW_SHOWNORMAL;
            if (ShellExecuteExA(&sei)) {
                d->done = TRUE;
                DestroyWindow(h);
            }
            return 0;
        }
        if (LOWORD(wp) == IDCANCEL) {
            d->done = TRUE;
            DestroyWindow(h);
            return 0;
        }
        break;
    case WM_CLOSE:
        if (d)
            d->done = TRUE;
        DestroyWindow(h);
        return 0;
    }
    return DefWindowProcA(h, m, wp, lp);
}

void WINAPI RunFileDlg(HWND owner, HICON icon, LPCSTR dir, LPCSTR title, LPCSTR prompt, UINT flags)
{
    RUNDLG d;
    memset(&d, 0, sizeof d);
    if (dir)
        lstrcpynA(d.dir, dir, MAX_PATH);
    register_class("InfShRun", run_proc);
    HWND h = CreateWindowExA(WS_EX_DLGMODALFRAME, "InfShRun", title ? title : "Run",
                             WS_POPUP | WS_CAPTION | WS_SYSMENU, 0, 0, 350, 170, owner, NULL, sh_inst, &d);
    if (!h)
        return;
    d.edit = CreateWindowExA(WS_EX_CLIENTEDGE, "Edit", "", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 56,
                             58, 270, 22, h, (HMENU)100, sh_inst, NULL);
    HWND ok = CreateWindowExA(0, "Button", "OK", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 158, 96, 80,
                              24, h, (HMENU)IDOK, sh_inst, NULL);
    HWND cancel = CreateWindowExA(0, "Button", "Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 246, 96, 80, 24, h,
                                  (HMENU)IDCANCEL, sh_inst, NULL);
    SendMessageA(d.edit, WM_SETFONT, (WPARAM)ui_font(), 0);
    SendMessageA(ok, WM_SETFONT, (WPARAM)ui_font(), 0);
    SendMessageA(cancel, WM_SETFONT, (WPARAM)ui_font(), 0);
    ui_center(h, owner);
    SetFocus(d.edit);
    ui_modal_loop(h, owner, &d.done);
}
