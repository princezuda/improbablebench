/* The desktop window (background colour or wallpaper), the thread that owns
 * it, the Alt+Tab switcher and the notifications USER sends the shell. The
 * desktop has its own thread in the shell's process, so a busy or hung
 * shell never stops the background from repainting. */
#include "user.h"

#define WM_INF_ALTTAB (WM_INF_FIRST + 9)
#define WM_INF_WALLPAPER (WM_INF_FIRST + 10)

static HBITMAP wallpaper;
static char wallpaper_path[MAX_PATH];
static int wallpaper_mode;      /* 0 centre, 1 tile, 2 stretch */

/* ------------------------------------------------------------------ painting */
void desktop_paint(HDC dc, const RECT *r)
{
    FillRect(dc, r, GetSysColorBrush(COLOR_BACKGROUND));
    if (!wallpaper)
        return;
    BITMAP bm;
    if (!GetObjectA(wallpaper, sizeof bm, &bm))
        return;
    HDC mem = CreateCompatibleDC(dc);
    HGDIOBJ o = SelectObject(mem, wallpaper);
    int W = sys_metrics[SM_CXSCREEN], H = sys_metrics[SM_CYSCREEN];
    if (wallpaper_mode == 2) {
        SetStretchBltMode(dc, COLORONCOLOR);
        StretchBlt(dc, 0, 0, W, H, mem, 0, 0, bm.bmWidth, bm.bmHeight, SRCCOPY);
    } else if (wallpaper_mode == 1) {
        for (int y = (r->top / bm.bmHeight) * bm.bmHeight; y < r->bottom; y += bm.bmHeight)
            for (int x = (r->left / bm.bmWidth) * bm.bmWidth; x < r->right; x += bm.bmWidth)
                BitBlt(dc, x, y, bm.bmWidth, bm.bmHeight, mem, 0, 0, SRCCOPY);
    } else
        BitBlt(dc, (W - bm.bmWidth) / 2, (H - bm.bmHeight) / 2, bm.bmWidth, bm.bmHeight, mem, 0, 0, SRCCOPY);
    SelectObject(mem, o);
    DeleteDC(mem);
}

static void load_wallpaper(void)
{
    if (wallpaper) {
        DeleteObject(wallpaper);
        wallpaper = NULL;
    }
    if (wallpaper_path[0]) {
        wallpaper = LoadImageA(NULL, wallpaper_path, IMAGE_BITMAP, 0, 0, LR_LOADFROMFILE);
        if (wallpaper)
            InfGdiSetOwner(wallpaper, 0);
        else
            user_log("desktop: cannot load wallpaper %s", wallpaper_path);
    }
    InvalidateRect(desktop_hwnd, NULL, TRUE);
}

void desktop_set_wallpaper(const char *path)
{
    lstrcpynA(wallpaper_path, path ? path : "", MAX_PATH);
    if (desktop_hwnd)
        PostMessageA(desktop_hwnd, WM_INF_WALLPAPER, 0, 0);
}

void WINAPI InfSetWallpaperMode(int mode)
{
    wallpaper_mode = mode;
    InvalidateRect(desktop_hwnd, NULL, TRUE);
}

/* ------------------------------------------------------------------ Alt+Tab */
#define MAX_SWITCH 32
static HWND sw_list[MAX_SWITCH];
static int sw_count, sw_sel;
static HWND sw_window;

/* Windows' rule: visible, not a tool window, unowned (or WS_EX_APPWINDOW).
 * A caption is not needed: a full-screen game is a bare WS_POPUP, and once
 * Alt+Tab has minimised it, this list is the only way back to it. */
static BOOL switchable(WND *w)
{
    if (!(w->style & WS_VISIBLE) || (w->exstyle & WS_EX_TOOLWINDOW))
        return FALSE;
    if (w->owner && !(w->exstyle & WS_EX_APPWINDOW))
        return FALSE;
    if (w->self == shell_hwnd || w->self == taskbar_hwnd)
        return FALSE;
    return TRUE;
}

/* most recently used first, as Windows orders it: the active window, the
 * others front to back, then the minimised ones (a full-screen game that
 * Alt+Tab minimised is still above the window switched to in z-order, and
 * one more Alt+Tab has to bring it back) */
static void switch_collect(void)
{
    sw_count = 0;
    HWND fg = GetForegroundWindow();
    LOCK();
    WND *f = wnd_get(fg);
    while (f && f->parent && f->parent != desktop_wnd)
        f = f->parent;
    if (f && f->parent == desktop_wnd && switchable(f))
        sw_list[sw_count++] = f->self;
    for (int pass = 0; pass < 2; pass++)
        for (WND *w = desktop_wnd->child; w && sw_count < MAX_SWITCH; w = w->next)
            if (w != f && switchable(w) && ((w->style & WS_MINIMIZE) != 0) == pass)
                sw_list[sw_count++] = w->self;
    UNLOCK();
}

LRESULT WINAPI SwitchWndProcA(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        FillRect(dc, &r, GetSysColorBrush(COLOR_3DFACE));
        DrawEdge(dc, &r, EDGE_RAISED, BF_RECT);
        int cell = 43;
        int cols = imin(sw_count, 7);
        int x0 = (r.right - cols * cell) / 2;
        for (int i = 0; i < sw_count; i++) {
            int col = i % 7, row = i / 7;
            int x = x0 + col * cell, y = 12 + row * cell;
            if (i == sw_sel) {
                RECT s = { x - 2, y - 2, x + 38, y + 38 };
                FrameRect(dc, &s, GetSysColorBrush(COLOR_HIGHLIGHT));
                InflateRect(&s, -1, -1);
                FrameRect(dc, &s, GetSysColorBrush(COLOR_HIGHLIGHT));
            }
            HICON ic = NULL;
            InfGetWindowInfo(sw_list[i], NULL, NULL, NULL, &ic);
            LOCK();
            WND *w = wnd_get(sw_list[i]);
            if (w)
                ic = w->icon ? w->icon : w->cls->icon ? w->cls->icon : ic;
            UNLOCK();
            if (!ic)
                ic = LoadIconA(NULL, (LPCSTR)IDI_APPLICATION);
            DrawIconEx(dc, x + 2, y + 2, ic, 32, 32, 0, NULL, DI_NORMAL);
        }
        if (sw_sel < sw_count) {
            char t[128];
            GetWindowTextA(sw_list[sw_sel], t, sizeof t);
            RECT tr = { 8, r.bottom - 26, r.right - 8, r.bottom - 8 };
            DrawEdge(dc, &tr, BDR_SUNKENOUTER, BF_RECT);
            SetBkMode(dc, TRANSPARENT);
            HGDIOBJ of = SelectObject(dc, font_gui_h);
            DrawTextA(dc, t, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            SelectObject(dc, of);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

static void switch_show(void)
{
    int cols = imin(imax(sw_count, 1), 7), rows = (sw_count + 6) / 7;
    int w = cols * 43 + 40, hgt = rows * 43 + 50;
    if (w < 240)
        w = 240;
    int x = (sys_metrics[SM_CXSCREEN] - w) / 2, y = (sys_metrics[SM_CYSCREEN] - hgt) / 2;
    if (!sw_window)
        sw_window = CreateWindowExA(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, "#32771", "", WS_POPUP, x, y, w, hgt, NULL, NULL,
                                    user_inst, NULL);
    else
        SetWindowPos(sw_window, HWND_TOPMOST, x, y, w, hgt, SWP_NOACTIVATE);
    ShowWindow(sw_window, SW_SHOWNA);
    InvalidateRect(sw_window, NULL, TRUE);
}

static void switch_step(BOOL backwards, BOOL start)
{
    if (start) {
        switch_collect();
        if (sw_count < 2 && !sw_count)
            return;
        sw_sel = 0;
    }
    if (!sw_count)
        return;
    sw_sel = (sw_sel + (backwards ? sw_count - 1 : 1)) % sw_count;
    switch_show();
}

static void switch_finish(void)
{
    if (sw_window)
        ShowWindow(sw_window, SW_HIDE);
    if (sw_sel < sw_count && IsWindow(sw_list[sw_sel])) {
        HWND t = sw_list[sw_sel];
        if (IsIconic(t))
            ShowWindowAsync(t, SW_RESTORE);
        SetForegroundWindow(t);
    }
    sw_count = 0;
}

void alt_tab_step(BOOL shift, BOOL start)
{
    if (desktop_hwnd)
        PostMessageA(desktop_hwnd, WM_INF_ALTTAB, shift ? 1 : 0, start);
}

void alt_tab_finish(void)
{
    if (desktop_hwnd)
        PostMessageA(desktop_hwnd, WM_INF_ALTTAB, 2, 0);
}

/* ------------------------------------------------------------------ shell notifications */
void shell_notify(UINT code, HWND h)
{
    LOCK();
    WND *s = wnd_get(shell_hwnd);
    if (s && s->q)
        queue_post(s->q, shell_hwnd, WM_INF_SHELLHOOK, code, (LPARAM)h);
    UNLOCK();
}

/* ------------------------------------------------------------------ the desktop window */
LRESULT WINAPI DesktopWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_ERASEBKGND: {
        RECT r;
        if (GetClipBox((HDC)wp, &r) == ERROR)
            GetClientRect(h, &r);
        desktop_paint((HDC)wp, &r);
        return 1;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_NCHITTEST:
        return HTCLIENT;
    case WM_NCCALCSIZE:
    case WM_NCPAINT:
        return 0;
    case WM_CLOSE:
        return 0;
    case WM_SYSCOLORCHANGE:
    case WM_SETTINGCHANGE:
    case WM_DISPLAYCHANGE:
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_INF_WALLPAPER:
        load_wallpaper();
        return 0;
    case WM_INF_ALTTAB:
        if (wp == 2)
            switch_finish();
        else
            switch_step(wp == 1, (BOOL)lp);
        return 0;
    case WM_SYSCOMMAND:
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

static DWORD WINAPI desktop_thread(LPVOID p)
{
    QUEUE *q = queue_current();
    HANDLE ready = (HANDLE)p;
    LOCK();
    desktop_wnd->tid = GetCurrentThreadId();
    desktop_wnd->pid = GetCurrentProcessId();
    desktop_wnd->q = q;
    RECT r = { 0, 0, sys_metrics[SM_CXSCREEN], sys_metrics[SM_CYSCREEN] };
    desktop_wnd->rw = r;
    desktop_wnd->rc = r;
    win_invalidate(desktop_wnd, NULL, RDW_INVALIDATE | RDW_ERASE);
    UNLOCK();
    SetEvent(ready);
    MSG m;
    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    return 0;
}

void desktop_thread_start(void)
{
    HANDLE ready = CreateEventA(NULL, TRUE, FALSE, NULL);
    HANDLE t = CreateThread(NULL, 0, desktop_thread, ready, 0, NULL);
    if (t) {
        WaitForSingleObject(ready, 5000);
        CloseHandle(t);
    }
    CloseHandle(ready);
}

HWND WINAPI GetShellWindow(void) { return shell_hwnd; }
BOOL WINAPI SetShellWindow(HWND h)
{
    shell_hwnd = h;
    return TRUE;
}
