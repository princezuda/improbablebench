/*
 * CONHOST.EXE <console id>: the window of a console.
 *
 * The kernel owns the console (cells, cursor, input queue, line editing);
 * this program only shows it and types into it. It attaches as the host,
 * waits on the change event the kernel gave it (together with its message
 * queue), and repaints from CON_HOST_SNAPSHOT. Keys become CON_HOST_KEY
 * events with the virtual key, scan code, code page 437 character and the
 * control key state. The glyphs are the machine's own 8x16 ROM font, drawn
 * into a DIB with the 16 colour text-mode palette.
 *
 * The system menu carries Edit > Mark / Copy / Paste / Select All and
 * Scroll; Alt+Enter toggles a maximised "full screen" view. Closing the
 * window sends CTRL_CLOSE_EVENT to every process on the console, and the
 * window goes away by itself once the last process has left.
 */
#include <windows.h>
#undef MB_RIGHT
#undef MOD_SHIFT
#undef MOD_ALT
#include "infsys.h"

typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
size_t strlen(const char *s);
void *memcpy(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);

#define CW 8                    /* cell size in pixels */
#define CH 16
#define ID_MARK   0x1001
#define ID_COPY   0x1002
#define ID_PASTE  0x1003
#define ID_SELALL 0x1004
#define ID_SCROLL 0x1005
#define TIMER_BLINK 1

static u32 sys(u32 n, u32 a0, u32 a1, u32 a2, u32 a3, u32 a4)
{
    u32 args[12] = { a0, a1, a2, a3, a4 };
    u32 r;
    __asm__ volatile("int $0x2e" : "=a"(r) : "a"(n), "d"(args) : "memory", "ecx");
    return r;
}
static int same_str(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

#define CTL(op, a, b, c, d) sys(SYS_CONSOLE_CTL, (op), (a), (b), (c), (d))

static const u32 palette[16] = {
    0x000000, 0x000080, 0x008000, 0x008080, 0x800000, 0x800080, 0x808000, 0xC0C0C0,
    0x808080, 0x0000FF, 0x00FF00, 0x00FFFF, 0xFF0000, 0xFF00FF, 0xFFFF00, 0xFFFFFF,
};

static u32 con_id;
static HWND hwnd;
static HANDLE change_ev;
static u8 font[4096];
static struct inf_consnap snap;
static u16 *cells;
static u32 ncells;
static int view_top;            /* first buffer row shown */
static int view_cols = 80, view_rows = 25;
static int blink_on = 1;
static u32 last_bell;
static int marking, selecting, have_sel;
static int sel_x0, sel_y0, sel_x1, sel_y1;
static int fullscreen;
static RECT saved_rect;
static char last_title[128];

/* ------------------------------------------------------------------ console state */
static void refresh(void)
{
    u32 want = 0;
    struct inf_consnap s;
    u32 r = CTL(CON_HOST_SNAPSHOT, con_id, (u32)&s, 0, 0);
    if ((int)r < 0)
        return;
    want = (u32)s.cols * s.rows;
    if (want != ncells) {
        HeapFree(GetProcessHeap(), 0, cells);
        cells = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, want * 2 + 2);
        ncells = want;
    }
    CTL(CON_HOST_SNAPSHOT, con_id, (u32)&snap, (u32)cells, ncells);
    if (!marking) {
        view_top = snap.win_top;
    }
    if (snap.bell != last_bell) {
        last_bell = snap.bell;
        MessageBeep(0);
    }
    if (!same_str(last_title, snap.title)) {
        char ansi[160];
        memcpy(last_title, snap.title, sizeof last_title);
        OemToCharA(snap.title, ansi);
        SetWindowTextA(hwnd, ansi);
    }
    SCROLLINFO si;
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin = 0;
    si.nMax = snap.rows - 1;
    si.nPage = view_rows;
    si.nPos = view_top;
    SetScrollInfo(hwnd, SB_VERT, &si, TRUE);
    InvalidateRect(hwnd, NULL, FALSE);
}

/* ------------------------------------------------------------------ drawing */
static int in_sel(int x, int y)
{
    if (!have_sel && !selecting)
        return 0;
    int l = sel_x0 < sel_x1 ? sel_x0 : sel_x1, r = sel_x0 < sel_x1 ? sel_x1 : sel_x0;
    int t = sel_y0 < sel_y1 ? sel_y0 : sel_y1, b = sel_y0 < sel_y1 ? sel_y1 : sel_y0;
    return x >= l && x <= r && y >= t && y <= b;
}

static void paint(HDC dc)
{
    RECT cr;
    GetClientRect(hwnd, &cr);
    int pw = view_cols * CW, ph = view_rows * CH;
    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof bmi);
    bmi.bmiHeader.biSize = sizeof bmi.bmiHeader;
    bmi.bmiHeader.biWidth = pw;
    bmi.bmiHeader.biHeight = -ph;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HBITMAP bm = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bm)
        return;
    u32 *px = bits;
    for (int row = 0; row < view_rows; row++) {
        int y = view_top + row;
        for (int col = 0; col < view_cols; col++) {
            int x = snap.win_left + col;
            u16 v = (y < snap.rows && x < snap.cols && cells) ? cells[y * snap.cols + x] : 0x0720;
            u8 ch = v & 0xFF, at = v >> 8;
            u32 fg = palette[at & 15], bg = palette[(at >> 4) & 15];
            if (in_sel(x, y)) {
                u32 t = fg;
                fg = bg ^ 0xFFFFFF;
                bg = t ^ 0xFFFFFF;
            }
            const u8 *g = font + ch * 16;
            for (int gy = 0; gy < CH; gy++) {
                u32 *p = px + (row * CH + gy) * pw + col * CW;
                u8 b = g[gy];
                for (int gx = 0; gx < CW; gx++)
                    p[gx] = (b & (0x80 >> gx)) ? fg : bg;
            }
        }
    }
    /* the cursor: the bottom part of the cell, cursor_size percent high */
    int cy = snap.cy - view_top, cx = snap.cx - snap.win_left;
    if (snap.cursor_visible && blink_on && !marking && cy >= 0 && cy < view_rows && cx >= 0 && cx < view_cols) {
        int h = snap.cursor_size * CH / 100;
        if (h < 2)
            h = 2;
        u16 v = cells ? cells[snap.cy * snap.cols + snap.cx] : 0x0700;
        u32 fg = palette[(v >> 8) & 15];
        for (int gy = CH - h; gy < CH; gy++)
            for (int gx = 0; gx < CW; gx++)
                px[(cy * CH + gy) * pw + cx * CW + gx] = fg;
    }
    HDC mem = CreateCompatibleDC(dc);
    HGDIOBJ old = SelectObject(mem, bm);
    int ox = fullscreen ? ((cr.right - pw) / 2 > 0 ? (cr.right - pw) / 2 : 0) : 0;
    int oy = fullscreen ? ((cr.bottom - ph) / 2 > 0 ? (cr.bottom - ph) / 2 : 0) : 0;
    if (ox || oy || cr.right > pw || cr.bottom > ph) {
        HBRUSH black = (HBRUSH)GetStockObject(BLACK_BRUSH);
        RECT r;
        SetRect(&r, 0, 0, cr.right, oy);
        FillRect(dc, &r, black);
        SetRect(&r, 0, oy + ph, cr.right, cr.bottom);
        FillRect(dc, &r, black);
        SetRect(&r, 0, oy, ox, oy + ph);
        FillRect(dc, &r, black);
        SetRect(&r, ox + pw, oy, cr.right, oy + ph);
        FillRect(dc, &r, black);
    }
    BitBlt(dc, ox, oy, pw, ph, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteDC(mem);
    DeleteObject(bm);
}

/* ------------------------------------------------------------------ keyboard */
static u32 key_state(void)
{
    u32 s = 0;
    if (GetKeyState(VK_LMENU) & 0x8000) s |= LEFT_ALT_PRESSED;
    if (GetKeyState(VK_RMENU) & 0x8000) s |= RIGHT_ALT_PRESSED;
    if (GetKeyState(VK_LCONTROL) & 0x8000) s |= LEFT_CTRL_PRESSED;
    if (GetKeyState(VK_RCONTROL) & 0x8000) s |= RIGHT_CTRL_PRESSED;
    if (!(s & (LEFT_ALT_PRESSED | RIGHT_ALT_PRESSED)) && (GetKeyState(VK_MENU) & 0x8000)) s |= LEFT_ALT_PRESSED;
    if (!(s & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) && (GetKeyState(VK_CONTROL) & 0x8000)) s |= LEFT_CTRL_PRESSED;
    if (GetKeyState(VK_SHIFT) & 0x8000) s |= SHIFT_PRESSED;
    if (GetKeyState(VK_NUMLOCK) & 1) s |= NUMLOCK_ON;
    if (GetKeyState(VK_SCROLL) & 1) s |= SCROLLLOCK_ON;
    if (GetKeyState(VK_CAPITAL) & 1) s |= CAPSLOCK_ON;
    return s;
}

static void send_key(WPARAM vk, LPARAM lp, int down)
{
    struct inf_conevent e;
    memset(&e, 0, sizeof e);
    e.type = CONEV_KEY;
    e.down = down;
    e.vk = (u16)vk;
    e.scan = (u16)((lp >> 16) & 0xFF);
    e.repeat = (u16)(lp & 0xFFFF) ? (u16)(lp & 0xFFFF) : 1;
    e.ctrl = key_state() | ((lp & (1 << 24)) ? ENHANCED_KEY : 0);
    BYTE ks[256];
    WORD ch = 0;
    if (GetKeyboardState(ks) && ToAscii((UINT)vk, e.scan, ks, &ch, 0) == 1) {
        char a = (char)ch, o = a;
        if ((u8)a >= 0x80)
            CharToOemBuffA(&a, &o, 1);
        e.ch = (u8)o;
    }
    CTL(CON_HOST_KEY, con_id, (u32)&e, 0, 0);
}

static void type_text(const char *s)
{
    for (; *s; s++) {
        if (*s == '\n')
            continue;
        struct inf_conevent e;
        memset(&e, 0, sizeof e);
        e.type = CONEV_KEY;
        e.repeat = 1;
        e.ch = (u8)*s;
        e.vk = *s == '\r' ? VK_RETURN : (u16)(VkKeyScanA(*s) & 0xFF);
        e.down = 1;
        CTL(CON_HOST_KEY, con_id, (u32)&e, 0, 0);
        e.down = 0;
        CTL(CON_HOST_KEY, con_id, (u32)&e, 0, 0);
    }
}

/* ------------------------------------------------------------------ clipboard */
static void copy_selection(void)
{
    if (!have_sel || !cells)
        return;
    int l = sel_x0 < sel_x1 ? sel_x0 : sel_x1, r = sel_x0 < sel_x1 ? sel_x1 : sel_x0;
    int t = sel_y0 < sel_y1 ? sel_y0 : sel_y1, b = sel_y0 < sel_y1 ? sel_y1 : sel_y0;
    int w = r - l + 1, h = b - t + 1;
    HGLOBAL oem = GlobalAlloc(GMEM_MOVEABLE, (w + 2) * h + 1);
    HGLOBAL ansi = GlobalAlloc(GMEM_MOVEABLE, (w + 2) * h + 1);
    if (!oem || !ansi)
        return;
    char *p = GlobalLock(oem);
    int k = 0;
    for (int y = t; y <= b; y++) {
        int line_start = k;
        for (int x = l; x <= r; x++)
            p[k++] = (char)(cells[y * snap.cols + x] & 0xFF);
        while (k > line_start && p[k - 1] == ' ')
            k--;
        if (y < b) {
            p[k++] = '\r';
            p[k++] = '\n';
        }
    }
    p[k] = 0;
    char *q = GlobalLock(ansi);
    OemToCharA(p, q);
    GlobalUnlock(ansi);
    GlobalUnlock(oem);
    if (OpenClipboard(hwnd)) {
        EmptyClipboard();
        SetClipboardData(CF_OEMTEXT, oem);
        SetClipboardData(CF_TEXT, ansi);
        CloseClipboard();
    }
}

static void paste(void)
{
    if (!OpenClipboard(hwnd))
        return;
    HANDLE h = GetClipboardData(CF_TEXT);
    if (h) {
        const char *t = GlobalLock(h);
        if (t) {
            int n = (int)strlen(t);
            char *o = HeapAlloc(GetProcessHeap(), 0, n + 1);
            if (o) {
                CharToOemA(t, o);
                type_text(o);
                HeapFree(GetProcessHeap(), 0, o);
            }
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
}

static void end_mark(void)
{
    marking = selecting = have_sel = 0;
    last_title[0] = 0;      /* the title comes back on the next refresh */
    refresh();
}

/* ------------------------------------------------------------------ window */
static void fit_window(void)
{
    RECT r = { 0, 0, view_cols * CW, view_rows * CH };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW | WS_VSCROLL, FALSE);
    SetWindowPos(hwnd, NULL, 0, 0, r.right - r.left + GetSystemMetrics(SM_CXVSCROLL), r.bottom - r.top,
                 SWP_NOMOVE | SWP_NOZORDER);
}

static void toggle_fullscreen(void)
{
    if (!fullscreen) {
        GetWindowRect(hwnd, &saved_rect);
        SetWindowLongA(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(hwnd, HWND_TOP, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN),
                     SWP_FRAMECHANGED);
        fullscreen = 1;
    } else {
        SetWindowLongA(hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VSCROLL | WS_VISIBLE);
        SetWindowPos(hwnd, NULL, saved_rect.left, saved_rect.top, saved_rect.right - saved_rect.left,
                     saved_rect.bottom - saved_rect.top, SWP_FRAMECHANGED | SWP_NOZORDER);
        fullscreen = 0;
    }
    InvalidateRect(hwnd, NULL, TRUE);
}

static void mouse_cell(LPARAM lp, int *x, int *y)
{
    *x = (short)LOWORD(lp) / CW + snap.win_left;
    *y = (short)HIWORD(lp) / CH + view_top;
    if (*x < 0) *x = 0;
    if (*y < 0) *y = 0;
    if (*x >= snap.cols) *x = snap.cols - 1;
    if (*y >= snap.rows) *y = snap.rows - 1;
}

static void send_mouse(LPARAM lp, u32 flags)
{
    if (!(snap.in_mode & ENABLE_MOUSE_INPUT) || marking)
        return;
    struct inf_conevent e;
    memset(&e, 0, sizeof e);
    int x, y;
    mouse_cell(lp, &x, &y);
    e.type = CONEV_MOUSE;
    e.x = (short)x;
    e.y = (short)y;
    e.buttons = ((GetKeyState(VK_LBUTTON) & 0x8000) ? FROM_LEFT_1ST_BUTTON_PRESSED : 0) |
                ((GetKeyState(VK_RBUTTON) & 0x8000) ? RIGHTMOST_BUTTON_PRESSED : 0);
    e.ctrl = key_state();
    e.flags = flags;
    CTL(CON_HOST_KEY, con_id, (u32)&e, 0, 0);
}

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paint(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_TIMER:
        blink_on = !blink_on;
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_SYSKEYDOWN:
        if (wp == VK_RETURN) {
            toggle_fullscreen();
            return 0;
        }
        if (wp == VK_F4)
            break;
        /* fall through: Alt+key goes to the console */
    case WM_KEYDOWN:
        if (marking) {
            if (wp == VK_RETURN) {
                copy_selection();
                end_mark();
            } else if (wp == VK_ESCAPE)
                end_mark();
            return 0;
        }
        send_key(wp, lp, 1);
        blink_on = 1;
        return 0;
    case WM_SYSKEYUP:
    case WM_KEYUP:
        if (!marking)
            send_key(wp, lp, 0);
        return msg == WM_SYSKEYUP && wp != VK_MENU ? DefWindowProcA(h, msg, wp, lp) : 0;
    case WM_CHAR:
    case WM_SYSCHAR:
        return 0;       /* characters travel with the key events */
    case WM_LBUTTONDOWN:
        if (marking) {
            mouse_cell(lp, &sel_x0, &sel_y0);
            sel_x1 = sel_x0;
            sel_y1 = sel_y0;
            selecting = 1;
            have_sel = 0;
            SetCapture(h);
            InvalidateRect(h, NULL, FALSE);
            return 0;
        }
        send_mouse(lp, 0);
        return 0;
    case WM_MOUSEMOVE:
        if (selecting) {
            mouse_cell(lp, &sel_x1, &sel_y1);
            InvalidateRect(h, NULL, FALSE);
            return 0;
        }
        send_mouse(lp, MOUSE_MOVED);
        return 0;
    case WM_LBUTTONUP:
        if (selecting) {
            selecting = 0;
            have_sel = 1;
            ReleaseCapture();
            return 0;
        }
        send_mouse(lp, 0);
        return 0;
    case WM_RBUTTONDOWN:
        if (marking && have_sel) {
            copy_selection();
            end_mark();
            return 0;
        }
        send_mouse(lp, 0);
        return 0;
    case WM_LBUTTONDBLCLK:
        send_mouse(lp, DOUBLE_CLICK);
        return 0;
    case WM_VSCROLL: {
        int top = view_top;
        switch (LOWORD(wp)) {
        case SB_LINEUP: top--; break;
        case SB_LINEDOWN: top++; break;
        case SB_PAGEUP: top -= view_rows; break;
        case SB_PAGEDOWN: top += view_rows; break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: top = HIWORD(wp); break;
        case SB_TOP: top = 0; break;
        case SB_BOTTOM: top = snap.rows - view_rows; break;
        }
        if (top > snap.rows - view_rows)
            top = snap.rows - view_rows;
        if (top < 0)
            top = 0;
        CTL(CON_HOST_SCROLL, con_id, (u32)top, 0, 0);
        refresh();
        return 0;
    }
    case WM_SIZE: {
        int c = LOWORD(lp) / CW, r = HIWORD(lp) / CH;
        if (c < 1 || r < 1 || fullscreen)
            return 0;
        if (c != view_cols || r != view_rows) {
            view_cols = c;
            view_rows = r;
            CTL(CON_HOST_RESIZE, con_id, (u32)c, (u32)r, 0);
            refresh();
            view_cols = snap.win_cols ? snap.win_cols : c;
            view_rows = snap.win_rows ? snap.win_rows : r;
        }
        return 0;
    }
    case WM_SYSCOMMAND:
        switch (wp) {
        case ID_MARK:
            marking = 1;
            have_sel = selecting = 0;
            SetWindowTextA(h, "Mark");
            InvalidateRect(h, NULL, FALSE);
            return 0;
        case ID_COPY:
            copy_selection();
            end_mark();
            return 0;
        case ID_PASTE:
            paste();
            return 0;
        case ID_SELALL:
            marking = have_sel = 1;
            sel_x0 = 0;
            sel_y0 = 0;
            sel_x1 = snap.cols - 1;
            sel_y1 = snap.rows - 1;
            InvalidateRect(h, NULL, FALSE);
            return 0;
        case ID_SCROLL:
            return 0;
        }
        break;
    case WM_CLOSE:
        /* every process on the console gets CTRL_CLOSE_EVENT; the window goes when they do */
        CTL(CON_HOST_CLOSE, con_id, 0, 0, 0);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    const char *p = cmd;
    while (*p == ' ')
        p++;
    while (*p >= '0' && *p <= '9')
        con_id = con_id * 10 + (*p++ - '0');
    if (!con_id)
        return 1;
    sys(SYS_GET_FONT, 0, (u32)font, sizeof font, 0, 0);

    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hIcon = LoadIconA(NULL, IDI_APPLICATION);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = "InfinityConsoleWindow";
    RegisterClassA(&wc);
    /* create at the final size: WM_SIZE arrives during creation and sets the view */
    RECT fr = { 0, 0, view_cols * CW, view_rows * CH };
    AdjustWindowRect(&fr, WS_OVERLAPPEDWINDOW | WS_VSCROLL, FALSE);
    hwnd = CreateWindowA("InfinityConsoleWindow", "Console", WS_OVERLAPPEDWINDOW | WS_VSCROLL, CW_USEDEFAULT,
                         CW_USEDEFAULT, fr.right - fr.left + GetSystemMetrics(SM_CXVSCROLL), fr.bottom - fr.top, NULL,
                         NULL, inst, NULL);
    if (!hwnd)
        return 1;
    fit_window();

    HMENU sysm = GetSystemMenu(hwnd, FALSE);
    HMENU edit = CreatePopupMenu();
    AppendMenuA(edit, MF_STRING, ID_MARK, "Mar&k");
    AppendMenuA(edit, MF_STRING, ID_COPY, "Cop&y\tEnter");
    AppendMenuA(edit, MF_STRING, ID_PASTE, "&Paste");
    AppendMenuA(edit, MF_STRING, ID_SELALL, "&Select All");
    AppendMenuA(edit, MF_STRING, ID_SCROLL, "Sc&roll");
    AppendMenuA(sysm, MF_SEPARATOR, 0, NULL);
    AppendMenuA(sysm, MF_POPUP, (UINT_PTR)edit, "&Edit");

    u32 ev = CTL(CON_HOST_ATTACH, con_id, (u32)hwnd, 0, 0);
    if ((int)ev < 0) {
        DestroyWindow(hwnd);
        return 1;
    }
    change_ev = (HANDLE)ev;
    refresh();
    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);
    SetTimer(hwnd, TIMER_BLINK, 530, NULL);

    for (;;) {
        DWORD r = MsgWaitForMultipleObjects(1, &change_ev, FALSE, INFINITE, QS_ALLINPUT);
        if (r == WAIT_OBJECT_0) {
            refresh();
            if (!snap.alive) {
                DestroyWindow(hwnd);
            }
        }
        MSG m;
        while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT)
                return 0;
            TranslateMessage(&m);
            DispatchMessageA(&m);
        }
    }
}
