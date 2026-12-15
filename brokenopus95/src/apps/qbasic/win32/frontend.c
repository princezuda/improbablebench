/* The Win32 window of Infinity BASIC: renders the IDE or the program's
 * output screen into a DIB, translates keyboard and mouse input, and runs
 * the interpreter on a worker thread (polled by a timer, so the worker never
 * touches USER32). Built with QB_IDE for QBASIC.EXE and without it for the
 * QBRUN.EXE runtime stub. */
#include <windows.h>
#include "../core/qb.h"
#include "../core/vmint.h"
#ifdef QB_IDE
#include "../core/ide.h"
#endif
#include "plat_win32.h"

#ifndef WM_MOUSEWHEEL
#define WM_MOUSEWHEEL 0x020A
#endif

static HWND g_hwnd;
static Screen *g_scr;
#ifdef QB_IDE
static Ide *g_ide;
#endif
static VM *g_vm;
static HANDLE g_thread;
static volatile int g_vm_status = -1;
static uint32_t *g_pix;
static int g_pw, g_ph;
static int g_blink = 1, g_ticks;
static int g_runtime;           /* 1: QBRUN / "QBASIC /RUN" mode */
static int g_end_wait;          /* runtime: waiting for a key before closing */
static int g_pause_at_end = 1;
static int g_exit_code;
static int g_alt_down, g_alt_used;
static int g_need_paint = 1;
static int g_last_dirty = -1;
static int g_close_pending;
static char g_title[300];
static BITMAPINFO g_bmi;

/* ------------------------------------------------------------ clipboard */
int plat_clipboard_set(const char *text, int n)
{
    if (!OpenClipboard(g_hwnd))
        return 0;
    EmptyClipboard();
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, n + 1);
    if (h) {
        char *p = GlobalLock(h);
        memcpy(p, text, n);
        p[n] = 0;
        GlobalUnlock(h);
        SetClipboardData(CF_TEXT, h);
    }
    CloseClipboard();
    return h != 0;
}

char *plat_clipboard_get(void)
{
    if (!OpenClipboard(g_hwnd))
        return 0;
    char *r = 0;
    HANDLE h = GetClipboardData(CF_TEXT);
    if (h) {
        const char *p = GlobalLock(h);
        if (p) {
            r = qb_strdup(p);
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return r;
}

/* ------------------------------------------------------------ worker */
static DWORD WINAPI vm_thread(LPVOID arg)
{
    VM *vm = (VM *)arg;
    int st = vm_run(vm);
    g_vm_status = st;
    return 0;
}

static void start_vm(VM *vm)
{
    DWORD id;
    g_plat.break_flag = 0;
    g_vm = vm;
    g_vm_status = -1;
    g_thread = CreateThread(NULL, 0, vm_thread, vm, 0, &id);
    if (!g_thread)
        g_vm_status = VM_ERROR;
}

static void banner(Screen *s, const char *msg)
{
    plat_screen_lock();
    int row = s->rows;
    int attr = s->mode == 0 ? 7 : (s->ncolors >= 16 ? 15 : s->ncolors - 1);
    for (int c = 1; c <= s->cols; c++)
        scr_put_cell(s, row, c, ' ', s->mode == 0 ? 7 : 0);
    int n = (int)strlen(msg);
    int start = (s->cols - n) / 2 + 1;
    if (start < 1)
        start = 1;
    for (int i = 0; i < n && start + i <= s->cols; i++)
        scr_put_cell(s, row, start + i, (unsigned char)msg[i], attr);
    plat_screen_unlock();
}

/* the worker finished: decide what happens next */
static void worker_done(void)
{
    WaitForSingleObject(g_thread, INFINITE);
    CloseHandle(g_thread);
    g_thread = 0;
    int st = g_vm_status;
    g_vm_status = -1;
    if (g_close_pending) {
        DestroyWindow(g_hwnd);
        return;
    }
#ifdef QB_IDE
    if (!g_runtime) {
        ide_run_done(g_ide, st);
        g_need_paint = 1;
        return;
    }
#endif
    if (st == VM_END && (g_vm->exit_system || !g_pause_at_end)) {
        DestroyWindow(g_hwnd);
        return;
    }
    if (st == VM_ERROR) {
        char msg[120];
        qb_snprintf(msg, sizeof msg, "%s (error %d, line %d)", g_vm->errmsg, g_vm->errnum, g_vm->errline + 1);
        banner(g_scr, msg);
        g_exit_code = 1;
    } else if (st == VM_BREAK || st == VM_STOPPED || st == VM_PAUSED) {
        banner(g_scr, st == VM_STOPPED ? "Program stopped - press any key" : "Break - press any key");
    } else
        banner(g_scr, "Press any key to continue");
    g_end_wait = 1;
    g_need_paint = 1;
}

/* ------------------------------------------------------------ rendering */
static int showing_program(void)
{
#ifdef QB_IDE
    if (!g_runtime)
        return ide_shows_program(g_ide);
#endif
    return 1;
}

static void render(void)
{
    int w, h;
#ifdef QB_IDE
    if (!g_runtime) {
        ide_render(g_ide, g_pix, &w, &h, g_blink);
    } else
#endif
    {
        plat_screen_lock();
        scr_render(g_scr, g_pix, &w, &h, g_blink, g_scr->cursor_on);
        plat_screen_unlock();
    }
    if (w != g_pw || h != g_ph) {
        g_pw = w;
        g_ph = h;
        /* resize the window to a pleasant multiple of the picture */
        if (!IsZoomed(g_hwnd)) {
            int cw = w < 400 ? w * 2 : w, ch = h < 300 ? h * 2 : h;
            RECT r = { 0, 0, cw, ch };
            AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
            SetWindowPos(g_hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
        }
    }
    g_bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    g_bmi.bmiHeader.biWidth = g_pw;
    g_bmi.bmiHeader.biHeight = -g_ph;
    g_bmi.bmiHeader.biPlanes = 1;
    g_bmi.bmiHeader.biBitCount = 32;
    g_bmi.bmiHeader.biCompression = BI_RGB;
    InvalidateRect(g_hwnd, NULL, FALSE);
}

static void paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT r;
    GetClientRect(hwnd, &r);
    if (g_pw && g_ph)
        StretchDIBits(dc, 0, 0, r.right, r.bottom, 0, 0, g_pw, g_ph, g_pix, &g_bmi, DIB_RGB_COLORS, SRCCOPY);
    EndPaint(hwnd, &ps);
}

static void update_title(void)
{
    const char *t = g_title;
#ifdef QB_IDE
    if (!g_runtime)
        t = ide_title(g_ide);
#endif
    char cur[300];
    GetWindowTextA(g_hwnd, cur, sizeof cur);
    if (lstrcmpA(cur, t))
        SetWindowTextA(g_hwnd, t);
}

static void on_timer(void)
{
    if (g_thread && g_vm_status != -1)
        worker_done();
    if (!g_hwnd || !IsWindow(g_hwnd))
        return;
#ifdef QB_IDE
    if (!g_runtime) {
        if (!g_thread && g_ide->run_pending) {
            g_ide->run_pending = 0;
            plat_clear_keys();
            start_vm(ide_active_vm(g_ide));
            g_need_paint = 1;
        }
        if (g_ide->state == IDE_QUIT) {
            DestroyWindow(g_hwnd);
            return;
        }
    }
#endif
    if (++g_ticks % 16 == 0) {
        g_blink = !g_blink;
        g_need_paint = 1;
    }
    if (showing_program() && g_scr->dirty != g_last_dirty) {
        g_last_dirty = g_scr->dirty;
        g_need_paint = 1;
    }
    if (g_need_paint) {
        g_need_paint = 0;
        render();
    }
    update_title();
}

/* ------------------------------------------------------------ keyboard */
static int mods_now(void)
{
    int m = 0;
    if (GetKeyState(VK_SHIFT) & 0x8000)
        m |= 1;
    if (GetKeyState(VK_CONTROL) & 0x8000)
        m |= 2;
    if (GetKeyState(VK_MENU) & 0x8000)
        m |= 4;
    return m;
}

static void update_shift_state(void)
{
    int s = 0;
    if (GetKeyState(VK_RSHIFT) & 0x8000) s |= 1;
    if (GetKeyState(VK_LSHIFT) & 0x8000) s |= 2;
    if (GetKeyState(VK_SHIFT) & 0x8000) s |= 2;
    if (GetKeyState(VK_CONTROL) & 0x8000) s |= 4;
    if (GetKeyState(VK_MENU) & 0x8000) s |= 8;
    if (GetKeyState(VK_SCROLL) & 1) s |= 16;
    if (GetKeyState(VK_NUMLOCK) & 1) s |= 32;
    if (GetKeyState(VK_CAPITAL) & 1) s |= 64;
    if (GetKeyState(VK_INSERT) & 1) s |= 128;
    g_plat.shift_state = s;
}

static int map_vk(int vk, int m)
{
    int shift = m & 1, ctrl = m & 2, alt = m & 4, sc = 0;
    switch (vk) {
    case VK_UP: sc = ctrl ? 141 : 72; break;
    case VK_DOWN: sc = ctrl ? 145 : 80; break;
    case VK_LEFT: sc = ctrl ? 115 : 75; break;
    case VK_RIGHT: sc = ctrl ? 116 : 77; break;
    case VK_HOME: sc = ctrl ? 119 : 71; break;
    case VK_END: sc = ctrl ? 117 : 79; break;
    case VK_PRIOR: sc = ctrl ? 132 : 73; break;
    case VK_NEXT: sc = ctrl ? 118 : 81; break;
    case VK_INSERT: sc = ctrl ? 146 : 82; break;
    case VK_DELETE: sc = ctrl ? 147 : 83; break;
    case VK_F11: sc = shift ? 135 : ctrl ? 137 : alt ? 139 : 133; break;
    case VK_F12: sc = shift ? 136 : ctrl ? 138 : alt ? 140 : 134; break;
    default:
        if (vk >= VK_F1 && vk <= VK_F10) {
            int n = vk - VK_F1;
            sc = alt ? 104 + n : ctrl ? 94 + n : shift ? 84 + n : 59 + n;
        }
    }
    return sc ? KEY_EXT(sc) : 0;
}

static void deliver(int code, int mods)
{
    if (g_runtime) {
        if (g_end_wait) {
            DestroyWindow(g_hwnd);
            return;
        }
        plat_push_key(code);
        return;
    }
#ifdef QB_IDE
    if (g_thread) {
        plat_push_key(code);
        return;
    }
    /* the IDE distinguishes shifted cursor keys through the modifier flags */
    if (code >= 0x100) {
        int sc = code & 0xFF;
        if (sc >= 84 && sc <= 93 && sc != 88 && sc != 84) {
            /* Shift+Fn other than F1/F5 behave like Fn */
            code = KEY_EXT(sc - 25);
        }
    }
    ide_key(g_ide, code, mods);
    g_need_paint = 1;
#endif
}

static LRESULT key_down(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    int vk = (int)wp;
    int scan = (int)((lp >> 16) & 0xFF);
    g_plat.last_scan = scan;
    update_shift_state();
    if (vk == VK_MENU) {
        if (!(lp & 0x40000000)) {
            g_alt_down = 1;
            g_alt_used = 0;
        }
        return 0;
    }
    if (vk == VK_SHIFT || vk == VK_CONTROL)
        return 0;
    if (g_alt_down)
        g_alt_used = 1;
    int m = mods_now();
    if (vk == VK_CANCEL || (vk == VK_PAUSE && (m & 2))) {
        if (g_thread)
            g_plat.break_flag = 1;
        return 0;
    }
    if (vk == VK_TAB && (m & 1)) {
        if (g_runtime || g_thread)
            deliver(KEY_EXT(15), m);
        else
            deliver(9, m);
        return 0;
    }
    int code = map_vk(vk, m);
    if (code) {
        deliver(code, m);
        return 0;
    }
    if ((m & 4) && ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9'))) {
        deliver(KEY_EXT(scan), m);
        return 0;
    }
    if (msg == WM_SYSKEYDOWN)
        return 0;
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static void to_cell(LPARAM lp, int *col, int *row)
{
    RECT r;
    GetClientRect(g_hwnd, &r);
    int x = (short)(lp & 0xFFFF), y = (short)((lp >> 16) & 0xFFFF);
    int w = r.right > 0 ? r.right : 1, h = r.bottom > 0 ? r.bottom : 1;
    *col = x * 80 / w;
    *row = y * 25 / h;
}

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_TIMER:
        on_timer();
        return 0;
    case WM_PAINT:
        paint(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_SIZE:
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        return key_down(hwnd, msg, wp, lp);
    case WM_KEYUP:
    case WM_SYSKEYUP:
        g_plat.last_scan = (int)(((lp >> 16) & 0xFF) | 0x80);
        update_shift_state();
        if (wp == VK_MENU && g_alt_down && !g_alt_used) {
            g_alt_down = 0;
#ifdef QB_IDE
            if (!g_runtime && !g_thread) {
                ide_key(g_ide, IDE_KEY_ALT, 0);
                g_need_paint = 1;
            }
#endif
            return 0;
        }
        if (wp == VK_MENU)
            g_alt_down = 0;
        return msg == WM_SYSKEYUP ? 0 : DefWindowProcA(hwnd, msg, wp, lp);
    case WM_CHAR: {
        int ch = (int)(wp & 0xFF);
        if (ch >= 128)
            ch = '?';
        if (ch == 3 && g_thread && (GetKeyState(VK_CANCEL) & 0x8000))
            return 0;
        deliver(ch, mods_now());
        return 0;
    }
    case WM_SYSCHAR:
        return 0;
#ifdef QB_IDE
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_MOUSEMOVE: case WM_LBUTTONDBLCLK: {
        if (g_runtime)
            break;
        if (g_thread) {
            break;
        }
        int col, row;
        to_cell(lp, &col, &row);
        int ev = msg == WM_LBUTTONDOWN ? MOUSE_DOWN : msg == WM_LBUTTONUP ? MOUSE_UP
               : msg == WM_LBUTTONDBLCLK ? MOUSE_DBLCLK : MOUSE_MOVE;
        if (ev == MOUSE_MOVE && !(wp & MK_LBUTTON))
            return 0;
        if (ev == MOUSE_DOWN)
            SetCapture(hwnd);
        if (ev == MOUSE_UP)
            ReleaseCapture();
        ide_mouse(g_ide, col, row, ev);
        g_need_paint = 1;
        return 0;
    }
    case WM_MOUSEWHEEL:
        if (!g_runtime && !g_thread) {
            short d = (short)(wp >> 16);
            ide_mouse(g_ide, 0, 0, d > 0 ? MOUSE_WHEEL_UP : MOUSE_WHEEL_DOWN);
            g_need_paint = 1;
        }
        return 0;
#endif
    case WM_CLOSE:
        if (g_thread) {
            g_close_pending = 1;
            g_plat.quit_flag = 1;
            g_plat.break_flag = 1;
            SetEvent(g_plat.keyevent);
            return 0;
        }
#ifdef QB_IDE
        if (!g_runtime && g_ide->modified && g_ide->state != IDE_QUIT) {
            /* go through File/Exit so the user can save */
            ide_key(g_ide, KEY_EXT(33), IM_ALT);   /* Alt+F */
            ide_key(g_ide, 'x', 0);
            g_need_paint = 1;
            if (g_ide->state != IDE_QUIT)
                return 0;
        }
#endif
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        PostQuitMessage(g_exit_code);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static int create_window(HINSTANCE inst, const char *title, int show)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    wc.hIcon = LoadIconA(NULL, (LPCSTR)IDI_APPLICATION);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = "InfinityBasicWindow";
    RegisterClassA(&wc);
    RECT r = { 0, 0, 640, 400 };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    g_hwnd = CreateWindowExA(0, "InfinityBasicWindow", title, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                             r.right - r.left, r.bottom - r.top, NULL, NULL, inst, NULL);
    if (!g_hwnd)
        return 0;
    g_pix = qb_alloc(sizeof(uint32_t) * 720 * 480);
    ShowWindow(g_hwnd, show);
    UpdateWindow(g_hwnd);
    SetTimer(g_hwnd, 1, 15, NULL);
    return 1;
}

static int message_loop(void)
{
    MSG m;
    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    return (int)m.wParam;
}

#ifdef QB_IDE
int fe_run_ide(HINSTANCE inst, const char *file, int show)
{
    g_scr = scr_new();
    g_ide = ide_new(g_scr);
    if (file && *file)
        ide_load(g_ide, file);
    if (!create_window(inst, ide_title(g_ide), show))
        return 1;
    render();
    return message_loop();
}
#endif

int fe_run_program(HINSTANCE inst, Prog *p, const char *title, int show, int pause_at_end)
{
    g_runtime = 1;
    g_pause_at_end = pause_at_end;
    qb_strlcpy(g_title, title, sizeof g_title);
    g_scr = scr_new();
    VM *vm = vm_new(p, g_scr);
    if (!create_window(inst, title, show))
        return 1;
    render();
    start_vm(vm);
    return message_loop();
}
