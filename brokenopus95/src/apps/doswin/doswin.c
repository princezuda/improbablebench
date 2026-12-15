/*
 * DOSWIN.EXE: the window a DOS program runs in.
 *
 *     DOSWIN.EXE [/NOSOUND] [/KEEP] [/SCALE:n] [/MAX] [/EXCLUSIVE] program [arguments]
 *
 * The program (a .COM or .EXE, quoted if its path has spaces; the extension
 * may be left out) runs in a DOS virtual machine made with SYS_VM_CREATE in
 * the current directory. Everything after the program name is its DOS
 * command tail. The kernel renders the virtual screen into a shared status
 * block; this window shows it scaled by a whole number horizontally and to
 * the 4:3 shape of a monitor vertically (by repeating rows, so pixels stay
 * sharp; text modes are shown 1:1 or at whole multiples). Keys go to the VM
 * as the set-1 scancodes the window messages carry. When the program uses
 * the mouse, the pointer over the window is the program's (its position on
 * the virtual screen follows the host pointer and the buttons go to it, as
 * in a Windows 95 DOS window without exclusive mode); Ctrl+Alt+M switches to
 * exclusive mode, where a click captures the mouse and its relative motion
 * moves the program's pointer, which games steering by the mouse need
 * (Ctrl+Alt releases it). Alt+Enter toggles a maximised window, closing the
 * window ends the program, and DOSWIN's exit code is the DOS program's.
 *   /NOSOUND   no Sound Blaster, AdLib or speaker output
 *   /KEEP      keep the window open, titled "Finished", after the program ends
 *   /SCALE:n   start at n times the frame width (1-4)
 *   /MAX       start maximised (full screen), as Alt+Enter does
 *   /EXCLUSIVE start with the mouse in exclusive mode
 */
#include <windows.h>
#include "sys.h"

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);

#define WM_VMFRAME (WM_APP + 1)

static u32 g_vm;                        /* VM handle */
static const struct vm_shared *g_sh;
static HWND g_wnd;
static char g_name[64];
static int g_scale = 0;                 /* 0 = choose from the frame size */
static BOOL g_keep, g_finished, g_maximised, g_start_max, g_exclusive;
static volatile LONG g_frame_posted;
static unsigned g_last_seq;

/* the scaled image, drawn 1:1 into the client area */
static u32 *g_img;
static int g_img_w, g_img_h, g_img_cap;
static int g_frame_w, g_frame_h;        /* size of the frame last shown */
static BOOL g_frame_text;

/* keyboard: which scancodes we sent as held, to release them on focus loss */
static unsigned char g_down[256];       /* bit 0: plain, bit 1: E0-prefixed */

/* mouse capture */
static BOOL g_captured;
static POINT g_centre;
static unsigned g_buttons;

/* ------------------------------------------------------------------ sizing */
static void display_size(int fw, int fh, BOOL text, int scale, int *dw, int *dh)
{
    if (text) {
        *dw = fw * scale;
        *dh = fh * scale;
        return;
    }
    *dw = fw * scale;
    *dh = (fw * scale * 3 + 2) / 4;     /* the monitor's 4:3 */
    if (*dh < fh)
        *dh = fh;                       /* never drop lines of a tall mode */
}

static int auto_scale(int fw, int fh, BOOL text)
{
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN) - 60;
    if (sw <= 0)
        sw = 1024;
    if (sh <= 0)
        sh = 700;
    int best = 1;
    for (int s = 2; s <= 4; s++) {
        int w, h;
        display_size(fw, fh, text, s, &w, &h);
        if (w <= sw && h <= sh && (text ? w <= 800 : w <= 1280))
            best = s;
    }
    if (!text && fw < 400 && best < 2) {
        int w, h;
        display_size(fw, fh, text, 2, &w, &h);
        if (w <= sw)
            best = 2;
    }
    return best;
}

/* the frame size the window was last fitted to: kept apart from g_frame_w,
 * which the drawing updates - a WM_SIZE or WM_PAINT that draws a frame of a
 * new mode before new_frame sees it must not make the mode change look done */
static int g_fit_w, g_fit_h;
static BOOL g_fit_text;

/* resize the window so its client area fits the frame at the chosen scale */
static void fit_window(int fw, int fh, BOOL text)
{
    g_fit_w = fw;
    g_fit_h = fh;
    g_fit_text = text;
    if (g_maximised || IsIconic(g_wnd))
        return;
    int s = g_scale ? g_scale : auto_scale(fw, fh, text);
    int w, h;
    display_size(fw, fh, text, s, &w, &h);
    RECT r = { 0, 0, w, h };
    DWORD style = GetWindowLongA(g_wnd, GWL_STYLE), ex = GetWindowLongA(g_wnd, GWL_EXSTYLE);
    AdjustWindowRectEx(&r, style, FALSE, ex);
    SetWindowPos(g_wnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

/* ------------------------------------------------------------------ drawing */
/* The previous frame is kept so that only the rows that changed are scaled
 * and drawn: the window may be most of the screen, and a DOS program that
 * changes a progress bar must not cost a full-screen copy 70 times a second. */
static u32 *g_prev;                     /* the source frame last scaled */
static int g_prev_cap, g_prev_w, g_prev_h, g_prev_cw, g_prev_ch;
static BOOL g_prev_text, g_prev_ok;
static unsigned char g_rowchg[2048];
static int g_band0, g_band1;            /* rows of g_img changed by the last build */
static int g_ox, g_oy, g_dw, g_dh;      /* where the frame sits in the client area */

static void build_image(BOOL full)
{
    g_band0 = g_band1 = 0;
    RECT cr;
    GetClientRect(g_wnd, &cr);
    int cw = cr.right, ch = cr.bottom;
    if (cw <= 0 || ch <= 0 || !g_sh)
        return;
    if (cw * ch > g_img_cap) {
        if (g_img)
            VirtualFree(g_img, 0, MEM_RELEASE);
        g_img = VirtualAlloc(NULL, (SIZE_T)cw * ch * 4, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        g_img_cap = g_img ? cw * ch : 0;
        g_prev_ok = FALSE;
        if (!g_img)
            return;
    }
    g_img_w = cw;
    g_img_h = ch;
    unsigned front = g_sh->front & 1;
    int fw = g_sh->width, fh = g_sh->height, stride = g_sh->stride;
    BOOL text = g_sh->text != 0;
    if (fw <= 0 || fh <= 0 || fw > (int)g_sh->fb_max_w || fh > (int)g_sh->fb_max_h || fh > (int)sizeof g_rowchg) {
        memset(g_img, 0, (size_t)cw * ch * 4);
        g_prev_ok = FALSE;
        g_band0 = 0;
        g_band1 = ch;
        return;
    }
    const u32 *src = (const u32 *)((const char *)g_sh + g_sh->fb_offset[front]);
    if (fw * fh > g_prev_cap) {
        if (g_prev)
            VirtualFree(g_prev, 0, MEM_RELEASE);
        g_prev = VirtualAlloc(NULL, (SIZE_T)fw * fh * 4, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        g_prev_cap = g_prev ? fw * fh : 0;
        g_prev_ok = FALSE;
    }
    if (!g_prev_ok || fw != g_prev_w || fh != g_prev_h || text != g_prev_text || cw != g_prev_cw || ch != g_prev_ch)
        full = TRUE;
    /* which source rows changed (all of them on a full build) */
    for (int y = 0; y < fh; y++) {
        const u32 *sr = src + (size_t)y * stride;
        u32 *pr = g_prev ? g_prev + (size_t)y * fw : NULL;
        BOOL c = full || !pr || memcmp(sr, pr, (size_t)fw * 4) != 0;
        g_rowchg[y] = (unsigned char)c;
        if (c && pr)
            memcpy(pr, sr, (size_t)fw * 4);
    }
    g_prev_ok = g_prev != NULL;
    g_prev_w = fw;
    g_prev_h = fh;
    g_prev_text = text;
    g_prev_cw = cw;
    g_prev_ch = ch;
    /* the largest whole-number scale that fits, centred */
    int s = 1;
    for (int t = 2; t <= 8; t++) {
        int w, h;
        display_size(fw, fh, text, t, &w, &h);
        if (w > cw || h > ch)
            break;
        s = t;
    }
    int dw, dh;
    display_size(fw, fh, text, s, &dw, &dh);
    if (dw > cw || dh > ch) {           /* window smaller than 1x: squeeze */
        dw = dw < cw ? dw : cw;
        dh = dh < ch ? dh : ch;
    }
    int ox = (cw - dw) / 2, oy = (ch - dh) / 2;
    g_ox = ox;
    g_oy = oy;
    g_dw = dw;
    g_dh = dh;
    if (full) {
        memset(g_img, 0, (size_t)cw * ch * 4);
        g_band0 = 0;
        g_band1 = ch;
    } else {
        g_band0 = ch;
        g_band1 = 0;
    }
    for (int y = 0; y < dh; y++) {
        int sy = y * fh / dh;
        if (!g_rowchg[sy])
            continue;
        if (oy + y < g_band0)
            g_band0 = oy + y;
        if (oy + y + 1 > g_band1)
            g_band1 = oy + y + 1;
        const u32 *sr = src + (size_t)sy * stride;
        u32 *d = g_img + (size_t)(oy + y) * cw + ox;
        if (dw == fw * s) {
            if (s == 1) {
                memcpy(d, sr, (size_t)fw * 4);
            } else {
                for (int x = 0; x < fw; x++) {
                    u32 p = sr[x];
                    for (int k = 0; k < s; k++)
                        *d++ = p;
                }
            }
        } else {
            for (int x = 0; x < dw; x++)
                d[x] = sr[x * fw / dw];
        }
    }
    if (g_band1 < g_band0)
        g_band0 = g_band1 = 0;
    g_frame_w = fw;
    g_frame_h = fh;
    g_frame_text = text;
}

/* draw rows y0..y1 of the image */
static void blit_rows(HDC dc, int y0, int y1)
{
    if (!g_img || !g_img_w || y1 <= y0)
        return;
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = g_img_w;
    bi.bmiHeader.biHeight = -(y1 - y0);         /* top-down */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    SetDIBitsToDevice(dc, 0, y0, g_img_w, y1 - y0, 0, 0, 0, y1 - y0, g_img + (size_t)y0 * g_img_w, &bi,
                      DIB_RGB_COLORS);
}

static void blit(HDC dc)
{
    blit_rows(dc, 0, g_img_h);
}

static void set_title(void)
{
    char t[160];
    if (g_finished)
        rtl_snprintf(t, sizeof t, "Finished - %s", g_name);
    else if (g_captured)
        rtl_snprintf(t, sizeof t, "%s - press Ctrl+Alt to release the mouse", g_name);
    else
        rtl_snprintf(t, sizeof t, "%s", g_name);
    SetWindowTextA(g_wnd, t);
}

/* how long showing the last frame took, in ms (scaling and drawing it) */
static volatile LONG g_frame_cost;

static void new_frame(void)
{
    if (!g_sh)
        return;
    DWORD t0 = GetTickCount();
    g_last_seq = g_sh->seq;
    int fw = g_sh->width, fh = g_sh->height;
    BOOL text = g_sh->text != 0;
    if (fw > 0 && fh > 0 && (fw != g_fit_w || fh != g_fit_h || text != g_fit_text))
        fit_window(fw, fh, text);
    build_image(FALSE);
    if (g_band1 > g_band0) {
        HDC dc = GetDC(g_wnd);
        blit_rows(dc, g_band0, g_band1);
        ReleaseDC(g_wnd, dc);
    }
    InterlockedExchange(&g_frame_cost, (LONG)(GetTickCount() - t0));
}

/* waits for frames in the kernel and wakes the window thread */
static DWORD WINAPI frame_thread(void *arg)
{
    unsigned last = 0;
    for (;;) {
        unsigned seq = SYSCALL(SYS_VM_CONTROL, g_vm, VMC_WAIT_FRAME, last, 250);
        if (SYSERR(seq))
            break;
        if (g_sh && g_sh->state == VM_STATE_EXITED) {
            PostMessageA(g_wnd, WM_VMFRAME, 1, 0);
            break;
        }
        if (seq != last) {
            last = seq;
            if (!InterlockedExchange(&g_frame_posted, 1))
                PostMessageA(g_wnd, WM_VMFRAME, 0, 0);
            /* a big window costs the host more to draw than the program
             * gets to run: after a frame that took long, rest as long
             * again (and as long for the screen copy that follows), so the
             * program keeps most of the CPU and the window drops frames */
            LONG c = g_frame_cost;
            if (c > 4)
                Sleep((DWORD)(c > 100 ? 200 : 2 * c));
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ input */
static void send_key(unsigned sc, BOOL ext, BOOL up)
{
    if (!sc || sc > 0x7F || g_finished)
        return;
    SYSCALL(SYS_VM_KEY, g_vm, sc, (up ? VMK_UP : 0) | (ext ? VMK_EXT : 0));
    if (up)
        g_down[sc] &= ~(ext ? 2 : 1);
    else
        g_down[sc] |= ext ? 2 : 1;
}

static void release_keys(void)
{
    for (int i = 1; i < 128; i++) {
        if (g_down[i] & 1)
            send_key(i, FALSE, TRUE);
        if (g_down[i] & 2)
            send_key(i, TRUE, TRUE);
    }
}

/* scancode of a key when the message does not carry one */
static unsigned vk_scan(WPARAM vk, BOOL *ext)
{
    *ext = FALSE;
    switch (vk) {
    case VK_LEFT: *ext = TRUE; return 0x4B;
    case VK_RIGHT: *ext = TRUE; return 0x4D;
    case VK_UP: *ext = TRUE; return 0x48;
    case VK_DOWN: *ext = TRUE; return 0x50;
    case VK_HOME: *ext = TRUE; return 0x47;
    case VK_END: *ext = TRUE; return 0x4F;
    case VK_PRIOR: *ext = TRUE; return 0x49;
    case VK_NEXT: *ext = TRUE; return 0x51;
    case VK_INSERT: *ext = TRUE; return 0x52;
    case VK_DELETE: *ext = TRUE; return 0x53;
    case VK_DIVIDE: *ext = TRUE; return 0x35;
    }
    return MapVirtualKeyA((UINT)vk, 0) & 0x7F;
}

static void capture_mouse(BOOL on)
{
    if (on == g_captured)
        return;
    g_captured = on;
    if (on) {
        RECT r;
        GetClientRect(g_wnd, &r);
        POINT tl = { r.left, r.top }, br = { r.right, r.bottom };
        ClientToScreen(g_wnd, &tl);
        ClientToScreen(g_wnd, &br);
        RECT clip = { tl.x, tl.y, br.x, br.y };
        g_centre.x = (tl.x + br.x) / 2;
        g_centre.y = (tl.y + br.y) / 2;
        SetCapture(g_wnd);
        ClipCursor(&clip);
        ShowCursor(FALSE);
        SetCursorPos(g_centre.x, g_centre.y);
    } else {
        ClipCursor(NULL);
        ReleaseCapture();
        ShowCursor(TRUE);
        if (g_buttons) {
            g_buttons = 0;
            SYSCALL(SYS_VM_MOUSE, g_vm, 0, 0, 0, VMM_REL);
        }
    }
    set_title();
}

static unsigned mk_buttons(WPARAM w)
{
    return ((w & MK_LBUTTON) ? 1 : 0) | ((w & MK_RBUTTON) ? 2 : 0) | ((w & MK_MBUTTON) ? 4 : 0);
}

/* the pointer is the program's while it is over the frame: its position
 * there, in pixels of the frame, and the buttons */
static BOOL pointer_mapped(void)
{
    return !g_exclusive && !g_captured && !g_finished && g_sh && g_sh->mouse_used && g_dw > 0 && g_dh > 0;
}

static void host_mouse(UINT msg, WPARAM w, LPARAM l)
{
    if (pointer_mapped()) {
        int cx = (short)LOWORD(l), cy = (short)HIWORD(l);
        int fw = g_frame_w, fh = g_frame_h;
        if (fw <= 0 || fh <= 0)
            return;
        int x = (cx - g_ox) * fw / g_dw, y = (cy - g_oy) * fh / g_dh;
        x = x < 0 ? 0 : x >= fw ? fw - 1 : x;
        y = y < 0 ? 0 : y >= fh ? fh - 1 : y;
        unsigned b = mk_buttons(w);
        /* a button held across the window's edge still belongs to it */
        if (b && !g_buttons)
            SetCapture(g_wnd);
        else if (!b && g_buttons)
            ReleaseCapture();
        g_buttons = b;
        SYSCALL(SYS_VM_MOUSE, g_vm, (u32)x, (u32)y, b, VMM_ABS);
        return;
    }
    if (!g_captured) {
        if ((msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN) && g_sh && g_sh->mouse_used && !g_finished)
            capture_mouse(TRUE);
        return;
    }
    POINT p = { (short)LOWORD(l), (short)HIWORD(l) };
    ClientToScreen(g_wnd, &p);
    int dx = p.x - g_centre.x, dy = p.y - g_centre.y;
    unsigned b = mk_buttons(w);
    if (dx || dy || b != g_buttons) {
        g_buttons = b;
        SYSCALL(SYS_VM_MOUSE, g_vm, (u32)dx, (u32)dy, b, VMM_REL);
        if (dx || dy)
            SetCursorPos(g_centre.x, g_centre.y);
    }
}

static void toggle_maximise(void)
{
    g_maximised = !g_maximised;
    ShowWindow(g_wnd, g_maximised ? SW_MAXIMIZE : SW_RESTORE);
    if (!g_maximised && g_frame_w)
        fit_window(g_frame_w, g_frame_h, g_frame_text);
}

static void finish(void)
{
    if (g_finished)
        return;
    release_keys();
    capture_mouse(FALSE);
    if (!g_keep) {
        DestroyWindow(g_wnd);
        return;
    }
    g_finished = TRUE;
    new_frame();
    set_title();
}

static LRESULT CALLBACK wnd_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_VMFRAME:
        InterlockedExchange(&g_frame_posted, 0);
        if (g_sh && g_sh->seq != g_last_seq)
            new_frame();
        if (wp == 1 || (g_sh && g_sh->state == VM_STATE_EXITED))
            finish();
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        blit(dc);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_SIZE:
        if (wp == SIZE_MAXIMIZED)
            g_maximised = TRUE;
        else if (wp == SIZE_RESTORED && g_maximised && !IsZoomed(w))
            g_maximised = FALSE;
        build_image(TRUE);
        InvalidateRect(w, NULL, FALSE);
        if (g_captured)
            capture_mouse(FALSE);
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYUP: {
        BOOL up = msg == WM_KEYUP || msg == WM_SYSKEYUP;
        if (!up && wp == VK_RETURN && (lp & (1 << 29))) {
            if (!(lp & (1 << 30)))
                toggle_maximise();
            return 0;
        }
        if (!up && wp == VK_F4 && (lp & (1 << 29)) && g_finished) {
            PostMessageA(w, WM_CLOSE, 0, 0);
            return 0;
        }
        if (wp == VK_CANCEL) {                      /* Ctrl+Break */
            if (!up)
                SYSCALL(SYS_VM_CONTROL, g_vm, VMC_CTRL_BREAK, 0, 0);
            return 0;
        }
        if (wp == VK_PAUSE) {
            if (!up) {
                static const unsigned char seq[6] = { 0xE1, 0x1D, 0x45, 0xE1, 0x9D, 0xC5 };
                for (int i = 0; i < 6; i++)
                    SYSCALL(SYS_VM_KEY, g_vm, seq[i], VMK_RAW);
            }
            return 0;
        }
        unsigned sc = (lp >> 16) & 0xFF;
        BOOL ext = (lp >> 24) & 1;
        if (!sc)
            sc = vk_scan(wp, &ext);
        /* Ctrl+Alt+M: exclusive mode on or off */
        if (!up && wp == 'M' && (GetKeyState(VK_CONTROL) & 0x8000) && (GetKeyState(VK_MENU) & 0x8000)) {
            g_exclusive = !g_exclusive;
            if (!g_exclusive) {
                capture_mouse(FALSE);
            } else if (g_buttons) {
                g_buttons = 0;
                ReleaseCapture();
                SYSCALL(SYS_VM_MOUSE, g_vm, 0, 0, 0, VMM_REL);
            }
            set_title();
            return 0;
        }
        send_key(sc & 0x7F, ext, up);
        /* Ctrl+Alt together gives the mouse back */
        if (g_captured && !up && (GetKeyState(VK_CONTROL) & 0x8000) && (GetKeyState(VK_MENU) & 0x8000))
            capture_mouse(FALSE);
        return 0;
    }
    case WM_SYSCHAR:
    case WM_CHAR:
        return 0;
    case WM_KILLFOCUS:
        release_keys();
        capture_mouse(FALSE);
        if (g_buttons) {
            g_buttons = 0;
            ReleaseCapture();
            SYSCALL(SYS_VM_MOUSE, g_vm, 0, 0, 0, VMM_REL);
        }
        return 0;
    case WM_SETCURSOR:
        /* over the frame the program draws its own pointer */
        if (LOWORD(lp) == HTCLIENT && pointer_mapped()) {
            SetCursor(NULL);
            return TRUE;
        }
        break;
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
        host_mouse(msg, wp, lp);
        return 0;
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_KEYMENU)
            return 0;                               /* Alt belongs to the program */
        break;
    case WM_CLOSE:
        if (!g_finished && g_sh && g_sh->state != VM_STATE_EXITED) {
            SYSCALL(SYS_VM_CONTROL, g_vm, VMC_CLOSE, 0, 0);
            return 0;                               /* the frame thread reports the end */
        }
        DestroyWindow(w);
        return 0;
    case WM_DESTROY:
        capture_mouse(FALSE);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(w, msg, wp, lp);
}

/* ------------------------------------------------------------------ start */
static const char *skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t')
        p++;
    return p;
}

/* one word, quoted or not */
static const char *word(const char *p, char *out, int n)
{
    int k = 0;
    p = skip_ws(p);
    if (*p == '"') {
        p++;
        while (*p && *p != '"') {
            if (k < n - 1)
                out[k++] = *p;
            p++;
        }
        if (*p)
            p++;
    } else {
        while (*p && *p != ' ' && *p != '\t') {
            if (k < n - 1)
                out[k++] = *p;
            p++;
        }
    }
    out[k] = 0;
    return p;
}

static int upper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }

static BOOL is_switch(const char *w, const char *name)
{
    if (w[0] != '/' && w[0] != '-')
        return FALSE;
    w++;
    while (*name && upper(*w) == *name)
        w++, name++;
    return !*name && (!*w || *w == ':');
}

static void usage(const char *why)
{
    char msg[512];
    rtl_snprintf(msg, sizeof msg,
                 "%s\n\nDOSWIN.EXE [/NOSOUND] [/KEEP] [/SCALE:n] [/MAX] [/EXCLUSIVE] program [arguments]\n\n"
                 "Runs an MS-DOS program in a window.",
                 why);
    MessageBoxA(NULL, msg, "DOS program", MB_OK | MB_ICONSTOP);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show)
{
    const char *p = GetCommandLineA();
    char w[MAX_PATH];
    p = word(p, w, sizeof w);                       /* our own name */
    u32 flags = 0;
    char prog[MAX_PATH] = "";
    for (;;) {
        const char *q = word(p, w, sizeof w);
        if (!w[0])
            break;
        if (is_switch(w, "NOSOUND")) {
            flags |= VMF_NOSOUND;
        } else if (is_switch(w, "KEEP")) {
            g_keep = TRUE;
        } else if (is_switch(w, "EXCLUSIVE")) {
            g_exclusive = TRUE;
        } else if (is_switch(w, "MAX")) {
            g_start_max = TRUE;
        } else if (is_switch(w, "SCALE")) {
            const char *c = w;
            while (*c && *c != ':')
                c++;
            g_scale = *c ? c[1] - '0' : 0;
            if (g_scale < 1 || g_scale > 4)
                g_scale = 0;
        } else {
            lstrcpynA(prog, w, sizeof prog);
            p = q;
            break;
        }
        p = q;
    }
    if (!prog[0]) {
        usage("No program was given.");
        return 1;
    }
    const char *args = skip_ws(p);
    char cwd[MAX_PATH];
    if (!GetCurrentDirectoryA(sizeof cwd, cwd))
        cwd[0] = 0;
    /* window title: the program's name without directory or extension */
    const char *base = prog;
    for (const char *c = prog; *c; c++)
        if (*c == '\\' || *c == '/' || *c == ':')
            base = c + 1;
    int n = 0;
    while (base[n] && base[n] != '.' && n < (int)sizeof g_name - 1) {
        g_name[n] = (char)upper(base[n]);
        n++;
    }
    g_name[n] = 0;

    u32 h = SYSCALL(SYS_VM_CREATE, (u32)prog, (u32)args, (u32)(cwd[0] ? cwd : NULL), flags);
    if (SYSERR(h)) {
        char msg[400];
        int e = -(int)h;
        rtl_snprintf(msg, sizeof msg, "Cannot run %s: %s (error %d).", prog,
                     e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? "the file was not found"
                     : e == ERROR_NOT_ENOUGH_MEMORY                         ? "not enough memory"
                     : e == ERROR_BAD_FORMAT                                ? "it is not a DOS program"
                                                                            : "the DOS machine could not start",
                     e);
        usage(msg);
        return 1;
    }
    g_vm = h;
    u32 sh = SYSCALL(SYS_VM_INFO, h);
    if (!SYSERR(sh) && ((const struct vm_shared *)sh)->magic == VM_SHARED_MAGIC)
        g_sh = (const struct vm_shared *)sh;

    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hIcon = LoadIconA(NULL, IDI_APPLICATION);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = "Infinity95DosWindow";
    RegisterClassA(&wc);
    int fw = g_sh && g_sh->width ? g_sh->width : 720, fh = g_sh && g_sh->height ? g_sh->height : 400;
    BOOL text = g_sh ? g_sh->text != 0 : TRUE;
    int s = g_scale ? g_scale : auto_scale(fw, fh, text), cw, ch;
    display_size(fw, fh, text, s, &cw, &ch);
    RECT r = { 0, 0, cw, ch };
    DWORD style = WS_OVERLAPPEDWINDOW;
    AdjustWindowRectEx(&r, style, FALSE, 0);
    g_wnd = CreateWindowExA(0, wc.lpszClassName, g_name, style, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left,
                            r.bottom - r.top, NULL, NULL, inst, NULL);
    if (!g_wnd) {
        SYSCALL(SYS_VM_CONTROL, h, VMC_CLOSE, 255, 0);
        return 1;
    }
    set_title();
    if (g_start_max) {
        g_maximised = TRUE;
        ShowWindow(g_wnd, SW_MAXIMIZE);
    } else {
        ShowWindow(g_wnd, show ? show : SW_SHOWNORMAL);
    }
    UpdateWindow(g_wnd);
    if (g_sh)
        new_frame();
    /* created suspended: the thread may finish at once (the program may
     * already have ended), and must not do so before CreateThread returns */
    HANDLE ft = CreateThread(NULL, 0, frame_thread, NULL, CREATE_SUSPENDED, NULL);
    if (ft)
        ResumeThread(ft);
    MSG m;
    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    /* the window is gone: make sure the program is too, then report its code */
    if (!g_sh || g_sh->state != VM_STATE_EXITED)
        SYSCALL(SYS_VM_CONTROL, h, VMC_CLOSE, 0, 0);
    WaitForSingleObject((HANDLE)h, 5000);
    u32 code = 0;
    SYSCALL(SYS_VM_STATE, h, (u32)&code);
    if (ft) {
        WaitForSingleObject(ft, 1000);
        CloseHandle(ft);
    }
    CloseHandle((HANDLE)h);
    return (int)code;
}
