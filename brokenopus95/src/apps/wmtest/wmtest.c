/* Window-manager robustness test. Opens overlapping top-level windows and
 * child windows (clip-children / clip-siblings variations, captions,
 * resizable frames, scroll bars, a window region, a topmost tool window, a
 * parent laying out its child from WM_SIZE, an MDI frame with children),
 * two "games" drawing continuously into their client areas from their own
 * threads (GDI through GetDC, DirectDraw through a clipped primary) and a DOS
 * program in a DOSWIN window, then moves, resizes, raises, minimises,
 * restores, maximises and drags them (SetWindowPos and simulated mouse
 * input). After every step the screen is read back (BitBlt from the screen
 * DC, GetPixel spot checks) and compared with a map built from the window
 * tree:
 *   - every visible client area shows its window's own fill colour (a game
 *     only its own colours),
 *   - frames, captions and scroll bars are drawn (no fill or desktop colour
 *     there, and the caption bar carries the right active/inactive colour),
 *   - where no window is, the desktop colour shows (no stale pixels),
 *   - children stay clipped to their parents, games to their client areas.
 * A check waits for every thread to repaint (up to 4 s); an "immediate"
 * check reads the screen right after moving a window that was entirely
 * visible, when no repaint may be needed at all.
 * Run by the kernel when C:\INFINITY\WMTEST.CFG exists; results go to the
 * debug log as "wmtest: ..." lines, "wmtest: finished: N checks, M failed"
 * and "WMTEST DONE". The file may list phases to run (zorder, move, resize,
 * child, minmax, mdi, spdrag, mouse, dos, stress; comma separated), and
 * "shots" saves chosen screens as C:\INFINITY\LOGS\WMFAILn.BMP, which is
 * also where the screen of the first failures goes. */
#include <windows.h>
#include <ddraw.h>

BOOL WINAPI InfUserStartSystem(HWND shell);

#define rect_w(r) ((r)->right - (r)->left)
#define rect_h(r) ((r)->bottom - (r)->top)

static void logf(const char *fmt, ...)
{
    char b[400];
    va_list ap;
    va_start(ap, fmt);
    lstrcpyA(b, "wmtest: ");
    wvsprintfA(b + 8, fmt, ap);
    va_end(ap);
    OutputDebugStringA(b);
}

/* ------------------------------------------------------------------ the windows under test */
enum { K_PLAIN, K_GAME, K_DD, K_DOS };
#define MAXW 24
typedef struct {
    HWND h;
    const char *name;
    COLORREF fill;
    int kind;
    COLORREF allow[4];      /* games: the colours their client may show */
    int nallow;
} TW;
static TW tw[MAXW];
static int ntw;

#define DESK_COLOR RGB(23, 77, 131)
#define APPWS_COLOR RGB(67, 43, 97)
#define GAME_BG RGB(13, 13, 13)
#define GAME_1 RGB(250, 250, 3)
#define GAME_2 RGB(3, 250, 250)
#define DD_BG RGB(7, 9, 11)
#define DD_1 RGB(90, 20, 120)
#define DD_2 RGB(255, 128, 0)
#define DD_3 RGB(255, 0, 64)

static int idx_of(HWND h)
{
    for (int i = 0; i < ntw; i++)
        if (tw[i].h == h)
            return i;
    return -1;
}

static int add_tw(HWND h, const char *name, COLORREF fill, int kind)
{
    TW *t = &tw[ntw];
    t->h = h;
    t->name = name;
    t->fill = fill;
    t->kind = kind;
    if (kind == K_GAME) {
        t->allow[0] = GAME_BG, t->allow[1] = GAME_1, t->allow[2] = GAME_2;
        t->nallow = 3;
    } else if (kind == K_DD) {
        t->allow[0] = DD_BG, t->allow[1] = DD_1, t->allow[2] = DD_2, t->allow[3] = DD_3;
        t->nallow = 4;
    } else if (kind == K_DOS) {
        t->nallow = 0;      /* its colours are the program's */
    } else {
        t->allow[0] = fill;
        t->nallow = 1;
    }
    return ntw++;
}

static inline DWORD px_of(COLORREF c) { return (GetRValue(c) << 16) | (GetGValue(c) << 8) | GetBValue(c); }

/* ------------------------------------------------------------------ plain windows */
static LRESULT CALLBACK plain_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        /* windows without a class brush fill in WM_PAINT */
        if (!GetClassLongA(h, GCL_HBRBACKGROUND)) {
            HBRUSH b = CreateSolidBrush((COLORREF)GetWindowLongA(h, GWL_USERDATA));
            FillRect(dc, &ps.rcPaint, b);
            DeleteObject(b);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        if (!GetClassLongA(h, GCL_HBRBACKGROUND))
            return 0;
        break;
    case WM_CLOSE:
        return 0;           /* the test decides */
    }
    return DefWindowProcA(h, m, wp, lp);
}

static HWND make_plain(const char *name, COLORREF fill, BOOL brush, UINT cstyle, DWORD style, DWORD ex, int x, int y,
                       int w, int h, HWND parent)
{
    char cls[32];
    wsprintfA(cls, "WmT%d", ntw);
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = cstyle;
    wc.lpfnWndProc = plain_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = brush ? CreateSolidBrush(fill) : NULL;
    wc.lpszClassName = cls;
    RegisterClassA(&wc);
    HWND hw = CreateWindowExA(ex, cls, name, style, x, y, w, h, parent, NULL, wc.hInstance, NULL);
    SetWindowLongA(hw, GWL_USERDATA, (LONG)fill);
    add_tw(hw, name, fill, K_PLAIN);
    return hw;
}

/* a parent that keeps its child filling the client area (less a margin) from
 * WM_SIZE, the way most applications lay out their controls */
static HWND sizer_child;
static LRESULT CALLBACK sizer_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_SIZE && sizer_child && wp != SIZE_MINIMIZED)
        MoveWindow(sizer_child, 10, 10, LOWORD(lp) > 20 ? LOWORD(lp) - 20 : 0, HIWORD(lp) > 20 ? HIWORD(lp) - 20 : 0,
                   TRUE);
    return plain_proc(h, m, wp, lp);
}

static HWND mdi_client;
static LRESULT CALLBACK mdi_frame_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_CLOSE)
        return 0;
    return DefFrameProcA(h, mdi_client, m, wp, lp);
}

static LRESULT CALLBACK mdi_child_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_CLOSE)
        return 0;
    return DefMDIChildProcA(h, m, wp, lp);
}

/* ------------------------------------------------------------------ games */
static volatile LONG quit_games;
static volatile LONG gdi_frames, dd_frames, dd_fail;
static HWND volatile gdi_game_wnd, dd_game_wnd;
static volatile LONG dd_lock_check, dd_lock_bad, dd_lock_n;  /* the main thread asks for a primary Lock check */
static HWND volatile game_pokes;        /* a main-thread window the game thread moves during the stress phase */
static volatile LONG game_poke_count;

static LRESULT CALLBACK game_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        FillRect(dc, &ps.rcPaint, (HBRUSH)GetClassLongA(h, GCL_HBRBACKGROUND));
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_CLOSE)
        return 0;
    return DefWindowProcA(h, m, wp, lp);
}

static BOOL game_pump(void)
{
    MSG m;
    while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
        if (m.message == WM_QUIT)
            return FALSE;
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    return !quit_games;
}

/* a GDI game: the whole frame through SetDIBitsToDevice, deliberately
 * larger than the client area on every side, plus a PatBlt bar that runs
 * past both edges; the window DC must cut all of it at the client edge */
static DWORD img[900 * 700];
static DWORD WINAPI gdi_game(LPVOID arg)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = game_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(GAME_BG);
    wc.lpszClassName = "WmGame";
    RegisterClassA(&wc);
    HWND h = CreateWindowExA(0, "WmGame", "GDI game", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 110, 390, 320, 240, NULL, NULL,
                             wc.hInstance, NULL);
    gdi_game_wnd = h;
    HBRUSH bar = CreateSolidBrush(GAME_2);
    int t = 0;
    while (game_pump()) {
        RECT cr;
        GetClientRect(h, &cr);
        int W = cr.right + 80, H = cr.bottom + 80;
        if (W > 900)
            W = 900;
        if (H > 700)
            H = 700;
        if (W > 80 && H > 80 && !IsIconic(h)) {
            DWORD a = px_of(GAME_BG), b = px_of(GAME_1);
            for (int y = 0; y < H; y++) {
                DWORD *row = img + y * W;
                for (int x = 0; x < W; x++)
                    row[x] = (((x + t) >> 4) & 1) ^ (((y + t / 2) >> 4) & 1) ? b : a;
            }
            BITMAPINFO bi;
            memset(&bi, 0, sizeof bi);
            bi.bmiHeader.biSize = sizeof bi.bmiHeader;
            bi.bmiHeader.biWidth = W;
            bi.bmiHeader.biHeight = -H;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            HDC dc = GetDC(h);
            SetDIBitsToDevice(dc, -40, -40, W, H, 0, 0, 0, H, img, &bi, DIB_RGB_COLORS);
            HGDIOBJ o = SelectObject(dc, bar);
            PatBlt(dc, -30, (t * 3) % (cr.bottom > 8 ? cr.bottom : 8), cr.right + 60, 8, PATCOPY);
            SelectObject(dc, o);
            ReleaseDC(h, dc);
            InterlockedIncrement(&gdi_frames);
        }
        t += 3;
        HWND poke = game_pokes;
        if (poke && (t % 9) == 0) {
            /* cross-thread moves of a main-thread window while the main thread moves this one */
            RECT r;
            GetWindowRect(poke, &r);
            SetWindowPos(poke, 0, 200 + (t % 97), 150 + (t % 61), 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            InterlockedIncrement(&game_poke_count);
        }
        Sleep(8);
    }
    DeleteObject(bar);
    DestroyWindow(h);
    return 0;
}

/* a DirectDraw windowed game: a clipper on the window, an off-screen frame
 * with a moving box blitted to the client area, and a colour fill wider
 * than the client area straight to the primary */
static DWORD WINAPI dd_game(LPVOID arg)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = game_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(DD_BG);
    wc.lpszClassName = "WmDDGame";
    RegisterClassA(&wc);
    HWND h = CreateWindowExA(0, "WmDDGame", "DirectDraw game", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 570, 430, 300, 220,
                             NULL, NULL, wc.hInstance, NULL);
    dd_game_wnd = h;
    LPDIRECTDRAW dd = NULL;
    LPDIRECTDRAWSURFACE prim = NULL, frame = NULL;
    LPDIRECTDRAWCLIPPER clip = NULL;
    DDSURFACEDESC d;
    if (FAILED(DirectDrawCreate(NULL, &dd, NULL)) || FAILED(IDirectDraw_SetCooperativeLevel(dd, h, DDSCL_NORMAL))) {
        logf("FAIL DirectDraw setup");
        dd_fail = 1;
        goto pump_only;
    }
    memset(&d, 0, sizeof d);
    d.dwSize = sizeof d;
    d.dwFlags = DDSD_CAPS;
    d.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE;
    if (FAILED(IDirectDraw_CreateSurface(dd, &d, &prim, NULL)) || FAILED(IDirectDraw_CreateClipper(dd, 0, &clip, NULL)) ||
        FAILED(IDirectDrawClipper_SetHWnd(clip, 0, h)) || FAILED(IDirectDrawSurface_SetClipper(prim, clip))) {
        logf("FAIL DirectDraw primary/clipper");
        dd_fail = 1;
        goto pump_only;
    }
    memset(&d, 0, sizeof d);
    d.dwSize = sizeof d;
    d.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
    d.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY;
    d.dwWidth = 800;
    d.dwHeight = 600;
    if (FAILED(IDirectDraw_CreateSurface(dd, &d, &frame, NULL))) {
        logf("FAIL DirectDraw frame surface");
        dd_fail = 1;
        goto pump_only;
    }
    int t = 0;
    DDBLTFX fx;
    while (game_pump()) {
        RECT cr;
        GetClientRect(h, &cr);
        if (cr.right > 0 && cr.bottom > 0 && !IsIconic(h)) {
            int cw = cr.right < 800 ? cr.right : 800, ch = cr.bottom < 600 ? cr.bottom : 600;
            memset(&fx, 0, sizeof fx);
            fx.dwSize = sizeof fx;
            fx.dwFillColor = px_of(DD_1);
            RECT all = { 0, 0, cw, ch };
            IDirectDrawSurface_Blt(frame, &all, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
            int bx = (t * 4) % (cw > 40 ? cw - 40 : 1), by = (t * 3) % (ch > 40 ? ch - 40 : 1);
            RECT box = { bx, by, bx + 40, by + 40 };
            fx.dwFillColor = px_of(DD_2);
            IDirectDrawSurface_Blt(frame, &box, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
            POINT o = { 0, 0 };
            ClientToScreen(h, &o);
            RECT dst = { o.x, o.y, o.x + cw, o.y + ch };
            IDirectDrawSurface_Blt(prim, &dst, frame, &all, DDBLT_WAIT, NULL);
            RECT wide = { o.x - 60, o.y + 10 + (t % 50), o.x + cw + 60, o.y + 18 + (t % 50) };
            fx.dwFillColor = px_of(DD_3);
            IDirectDrawSurface_Blt(prim, &wide, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
            if (dd_lock_check == 1) {
                /* a locked windowed primary reads what the screen shows, and
                 * GDI on the primary leaves what it does not touch alone */
                Sleep(40);      /* the frame above is presented */
                DDSURFACEDESC ld;
                memset(&ld, 0, sizeof ld);
                ld.dwSize = sizeof ld;
                RECT lr = { o.x, o.y, o.x + cw, o.y + ch };
                int bad = 0, n = 0;
                if (SUCCEEDED(IDirectDrawSurface_Lock(prim, &lr, &ld, DDLOCK_READONLY | DDLOCK_WAIT, NULL))) {
                    HDC sdc = GetDC(NULL);
                    for (int k = 0; k < 64; k++) {
                        int x = (k * 37) % cw, y = (k * 23) % ch;
                        DWORD v = *(DWORD *)((BYTE *)ld.lpSurface + y * ld.lPitch + x * 4) & 0xFFFFFF;
                        n++;
                        bad += v != px_of(GetPixel(sdc, o.x + x, o.y + y));
                    }
                    ReleaseDC(NULL, sdc);
                    IDirectDrawSurface_Unlock(prim, NULL);
                } else
                    bad = n = 1;
                HDC pdc;
                if (SUCCEEDED(IDirectDrawSurface_GetDC(prim, &pdc))) {
                    HBRUSH b = CreateSolidBrush(DD_2);
                    RECT tiny = { o.x + 4, o.y + ch - 12, o.x + 12, o.y + ch - 4 };
                    FillRect(pdc, &tiny, b);
                    DeleteObject(b);
                    IDirectDrawSurface_ReleaseDC(prim, pdc);
                } else
                    bad++;
                dd_lock_bad = bad;
                dd_lock_n = n;
                dd_lock_check = 2;
            }
            InterlockedIncrement(&dd_frames);
        }
        t++;
        Sleep(10);
    }
    IDirectDrawSurface_Release(frame);
    IDirectDrawSurface_Release(prim);
    IDirectDrawClipper_Release(clip);
    IDirectDraw_Release(dd);
    DestroyWindow(h);
    return 0;
pump_only:
    while (game_pump())
        Sleep(10);
    DestroyWindow(h);
    return 0;
}

/* ------------------------------------------------------------------ reading the screen back */
static int SW, SH;
static HDC snap_dc;
static DWORD *snap;             /* SW*SH, 0x00RRGGBB */
static BYTE *lab;               /* expected: 0 desktop, 1 anything, 2+2i frame of i, 3+2i client of i */
#define L_DESK 0
#define L_ANY 1
#define L_FRAME(i) (2 + 2 * (i))
#define L_CLIENT(i) (3 + 2 * (i))

static void snapshot(void)
{
    HDC s = GetDC(NULL);
    BitBlt(snap_dc, 0, 0, SW, SH, s, 0, 0, SRCCOPY);
    ReleaseDC(NULL, s);
}

static void fill_lab(RECT r, const RECT *clip, BYTE v)
{
    if (clip && !IntersectRect(&r, &r, clip))
        return;
    if (r.left < 0) r.left = 0;
    if (r.top < 0) r.top = 0;
    if (r.right > SW) r.right = SW;
    if (r.bottom > SH) r.bottom = SH;
    for (int y = r.top; y < r.bottom; y++)
        memset(lab + y * SW + r.left, v, r.right - r.left > 0 ? r.right - r.left : 0);
}

static void client_screen(HWND h, RECT *r)
{
    POINT o = { 0, 0 };
    GetClientRect(h, r);
    ClientToScreen(h, &o);
    OffsetRect(r, o.x, o.y);
}

static void label_window(HWND h, const RECT *clip)
{
    RECT wr, cr;
    GetWindowRect(h, &wr);
    int i = idx_of(h);
    if (i < 0) {
        fill_lab(wr, clip, L_ANY);
        return;
    }
    client_screen(h, &cr);
    /* a window region limits both the frame and the client */
    static BYTE rgnbuf[8192];
    RECT parts[256];
    int n = 0;
    HRGN rg = CreateRectRgn(0, 0, 0, 0);
    if (GetWindowRgn(h, rg) != ERROR) {
        DWORD sz = GetRegionData(rg, sizeof rgnbuf, (RGNDATA *)rgnbuf);
        if (sz && sz <= sizeof rgnbuf) {
            RGNDATA *rd = (RGNDATA *)rgnbuf;
            RECT *rr = (RECT *)rd->Buffer;
            for (DWORD k = 0; k < rd->rdh.nCount && n < 256; k++) {
                parts[n] = rr[k];
                OffsetRect(&parts[n], wr.left, wr.top);
                if (IntersectRect(&parts[n], &parts[n], &wr))     /* the region never reaches past the window */
                    n++;
            }
        }
    } else
        parts[n++] = wr;
    DeleteObject(rg);
    for (int k = 0; k < n; k++) {
        RECT p = parts[k];
        if (clip && !IntersectRect(&p, &p, clip))
            continue;
        fill_lab(p, NULL, L_FRAME(i));
        fill_lab(p, &cr, L_CLIENT(i));
    }
    /* children, bottom first, clipped to this client area */
    RECT cc = cr;
    if (clip && !IntersectRect(&cc, &cc, clip))
        return;
    HWND kids[64];
    int nk = 0;
    for (HWND c = GetWindow(h, GW_CHILD); c && nk < 64; c = GetWindow(c, GW_HWNDNEXT))
        kids[nk++] = c;
    for (int k = nk - 1; k >= 0; k--)
        if (GetWindowLongA(kids[k], GWL_STYLE) & WS_VISIBLE)
            label_window(kids[k], &cc);
}

static void build_labels(void)
{
    memset(lab, L_DESK, SW * SH);
    HWND top[256];
    int n = 0;
    for (HWND h = GetTopWindow(NULL); h && n < 256; h = GetWindow(h, GW_HWNDNEXT))
        top[n++] = h;
    for (int k = n - 1; k >= 0; k--)
        if (IsWindowVisible(top[k]))
            label_window(top[k], NULL);
}

static BOOL forbidden_in_frame(DWORD p)
{
    if (p == px_of(DESK_COLOR))
        return TRUE;
    for (int i = 0; i < ntw; i++)
        for (int k = 0; k < tw[i].nallow; k++)
            if (p == px_of(tw[i].allow[k]))
                return TRUE;
    return FALSE;
}

static BOOL allowed_client(int i, DWORD p)
{
    for (int k = 0; k < tw[i].nallow; k++)
        if (p == px_of(tw[i].allow[k]))
            return TRUE;
    return FALSE;
}

typedef struct {
    int bad;
    int first_x, first_y, first_lab;
    DWORD first_px;
    RECT box;
    int per_win[MAXW + 1];      /* last slot: desktop */
    int caption_bad;
    char caption_what[120];
} VERDICT;

static const char *lab_name(int l, char *buf)
{
    if (l == L_DESK)
        return "desktop";
    if (l == L_ANY)
        return "any";
    int i = (l - 2) / 2;
    wsprintfA(buf, "%s %s", tw[i].name, (l & 1) ? "client" : "frame");
    return buf;
}

static BOOL is_caption_color(DWORD p, BOOL active)
{
    return p == px_of(GetSysColor(active ? COLOR_ACTIVECAPTION : COLOR_INACTIVECAPTION));
}

/* the caption bar: its middle row must be mostly the caption colour, and
 * the right one (a top-level window is active exactly when it is the
 * foreground window) */
static void check_caption(int i, VERDICT *v)
{
    HWND h = tw[i].h;
    DWORD st = GetWindowLongA(h, GWL_STYLE), ex = GetWindowLongA(h, GWL_EXSTYLE);
    if ((st & WS_CAPTION) != WS_CAPTION || !IsWindowVisible(h) || IsIconic(h))
        return;
    RECT wr;
    GetWindowRect(h, &wr);
    int f = (st & WS_THICKFRAME) ? GetSystemMetrics(SM_CXFRAME)
                                 : (st & WS_DLGFRAME) ? GetSystemMetrics(SM_CXDLGFRAME) : 1;
    int ch = (ex & WS_EX_TOOLWINDOW) ? GetSystemMetrics(SM_CYSMCAPTION) : GetSystemMetrics(SM_CYCAPTION);
    int y = wr.top + f + ch / 2;
    if (y < 0 || y >= SH)
        return;
    BOOL child = (st & WS_CHILD) != 0;
    BOOL want_active = GetForegroundWindow() == h;
    int vis = 0, act = 0, inact = 0;
    for (int x = wr.left + f + 24; x < wr.right - f - 64; x++) {
        if (x < 0 || x >= SW || lab[y * SW + x] != L_FRAME(i))
            continue;
        vis++;
        DWORD p = snap[y * SW + x];
        act += is_caption_color(p, TRUE);
        inact += is_caption_color(p, FALSE);
    }
    if (vis < 20)
        return;
    int good = child ? (act > inact ? act : inact) : (want_active ? act : inact);
    if (good * 10 < vis * 4) {
        v->caption_bad++;
        if (!v->caption_what[0])
            wsprintfA(v->caption_what, "%s caption: %d of %d pixels %s caption colour (active %d, inactive %d)",
                      tw[i].name, good, vis, child ? "a" : want_active ? "the active" : "the inactive", act, inact);
    }
}

static void verify_area(VERDICT *v, const RECT *area, int step)
{
    RECT a = { 0, 0, SW, SH };
    if (area)
        IntersectRect(&a, &a, area);
    for (int y = a.top; y < a.bottom; y += step)
        for (int x = a.left; x < a.right; x += step) {
            int l = lab[y * SW + x];
            DWORD p = snap[y * SW + x];
            BOOL ok;
            if (l == L_DESK)
                ok = p == px_of(DESK_COLOR);
            else if (l == L_ANY)
                ok = TRUE;
            else if ((l & 1) && tw[(l - 3) / 2].kind == K_DOS)
                ok = !forbidden_in_frame(p);    /* the program's colours, never anybody else's */
            else if (l & 1)
                ok = allowed_client((l - 3) / 2, p);
            else
                ok = !forbidden_in_frame(p);
            if (ok)
                continue;
            if (!v->bad) {
                v->first_x = x;
                v->first_y = y;
                v->first_lab = l;
                v->first_px = p;
                SetRect(&v->box, x, y, x + 1, y + 1);
            } else {
                if (x < v->box.left) v->box.left = x;
                if (y < v->box.top) v->box.top = y;
                if (x + 1 > v->box.right) v->box.right = x + 1;
                if (y + 1 > v->box.bottom) v->box.bottom = y + 1;
            }
            v->bad++;
            v->per_win[l < 2 ? MAXW : (l - 2) / 2]++;
        }
}

static void verify_all(VERDICT *v)
{
    memset(v, 0, sizeof *v);
    build_labels();
    snapshot();
    verify_area(v, NULL, 2);
    for (int i = 0; i < ntw; i++)
        check_caption(i, v);
}

static void report(const char *what, VERDICT *v)
{
    char b1[64], line[300];
    if (v->bad) {
        DWORD p = v->first_px;
        logf("  %s: %d bad pixels in %d,%d-%d,%d; first at %d,%d (%s) is %02x%02x%02x", what, v->bad, v->box.left,
             v->box.top, v->box.right, v->box.bottom, v->first_x, v->first_y, lab_name(v->first_lab, b1),
             (unsigned)(p >> 16) & 255, (unsigned)(p >> 8) & 255, (unsigned)p & 255);
        line[0] = 0;
        for (int i = 0; i <= MAXW; i++)
            if (v->per_win[i]) {
                char t[64];
                wsprintfA(t, " %s=%d", i == MAXW ? "desktop" : tw[i].name, v->per_win[i]);
                if (lstrlenA(line) + lstrlenA(t) < (int)sizeof line - 1)
                    lstrcatA(line, t);
            }
        logf("   by window:%s", line);
    }
    if (v->caption_bad)
        logf("  %s: %s", what, v->caption_what);
}

/* the screen copy of the first failures, as C:\INFINITY\LOGS\WMFAILn.BMP (24 bit) */
static int saved_shots;
static void save_shot(const char *what)
{
    if (saved_shots >= 12)
        return;
    char path[64];
    wsprintfA(path, "C:\\INFINITY\\LOGS\\WMFAIL%d.BMP", ++saved_shots);
    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return;
    int stride = (SW * 3 + 3) & ~3;
    BITMAPFILEHEADER fh;
    BITMAPINFOHEADER ih;
    memset(&fh, 0, sizeof fh);
    memset(&ih, 0, sizeof ih);
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof fh + sizeof ih;
    fh.bfSize = fh.bfOffBits + stride * SH;
    ih.biSize = sizeof ih;
    ih.biWidth = SW;
    ih.biHeight = -SH;
    ih.biPlanes = 1;
    ih.biBitCount = 24;
    DWORD n;
    WriteFile(f, &fh, sizeof fh, &n, NULL);
    WriteFile(f, &ih, sizeof ih, &n, NULL);
    BYTE *img24 = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, stride * SH);
    if (img24) {
        for (int y = 0; y < SH; y++) {
            BYTE *row = img24 + y * stride;
            for (int x = 0; x < SW; x++) {
                DWORD p = snap[y * SW + x];
                row[x * 3] = (BYTE)p;
                row[x * 3 + 1] = (BYTE)(p >> 8);
                row[x * 3 + 2] = (BYTE)(p >> 16);
            }
        }
        WriteFile(f, img24, stride * SH, &n, NULL);
        HeapFree(GetProcessHeap(), 0, img24);
    }
    CloseHandle(f);
    logf("  screen saved as %s (%s)", path, what);
}

/* ------------------------------------------------------------------ driving */
static int checks, failures, transient_checks, transient_failures;

static void pump(void)
{
    MSG m;
    while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
}

static void wait_pump(DWORD ms)
{
    DWORD t0 = GetTickCount();
    do {
        pump();
        Sleep(10);
    } while (GetTickCount() - t0 < ms);
    pump();
}

/* the watchdog: a step that never finishes (a hang in the window system) is
 * reported as a failure instead of leaving the run without a verdict */
static volatile LONG progress;
static char last_step[96] = "start";
static DWORD WINAPI watchdog(LPVOID arg)
{
    LONG seen = -1;
    DWORD since = GetTickCount();
    for (;;) {
        Sleep(1000);
        if (progress != seen) {
            seen = progress;
            since = GetTickCount();
        } else if (GetTickCount() - since > 40000) {
            logf("FAIL no progress for 40 s after \"%s\": the window system is stuck", last_step);
            logf("finished: %d checks, %d failed (stuck)", checks + 1, failures + 1);
            logf("WMTEST DONE");
            return 0;
        }
    }
}

/* let every thread repaint, then compare; retried until it holds or 4 s pass */
static BOOL check(const char *what)
{
    InterlockedIncrement(&progress);
    lstrcpynA(last_step, what, sizeof last_step);
    static VERDICT v;
    DWORD t0 = GetTickCount();
    int tries = 0;
    for (;;) {
        wait_pump(tries ? 60 : 30);
        tries++;
        verify_all(&v);
        if (!v.bad && !v.caption_bad)
            break;
        if (GetTickCount() - t0 > 4000)
            break;
    }
    checks++;
    BOOL ok = !v.bad && !v.caption_bad;
    if (!ok) {
        failures++;
        logf("FAIL %s", what);
        report(what, &v);
        save_shot(what);
    }
    return ok;
}

/* with "shots" in WMTEST.CFG, the screen after a few chosen steps is saved too */
static BOOL has_word(const char *w);
static void show_step(const char *what)
{
    if (has_word("shots")) {
        snapshot();
        save_shot(what);
    }
}

/* strict, immediate: no settling allowed (used right after a move of a
 * window that was entirely visible before and after) */
static BOOL check_now(const char *what, HWND h)
{
    static VERDICT v;
    memset(&v, 0, sizeof v);
    RECT before, after;
    GetWindowRect(h, &before);
    build_labels();
    snapshot();
    GetWindowRect(h, &after);
    if (!EqualRect(&before, &after))
        return TRUE;        /* moved while we looked: no verdict */
    verify_area(&v, &before, 1);
    transient_checks++;
    if (v.bad) {
        transient_failures++;
        if (transient_failures <= 6) {
            logf("FAIL (immediate) %s", what);
            report(what, &v);
            save_shot(what);
        }
        return FALSE;
    }
    return TRUE;
}

static void move_to(HWND h, int x, int y)
{
    SetWindowPos(h, 0, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static void size_to(HWND h, int x, int y, int w, int hh)
{
    SetWindowPos(h, 0, x, y, w, hh, SWP_NOZORDER | SWP_NOACTIVATE);
}

static void where(HWND h, RECT *r, BOOL in_parent)
{
    GetWindowRect(h, r);
    if (in_parent && (GetWindowLongA(h, GWL_STYLE) & WS_CHILD))
        MapWindowPoints(NULL, GetParent(h), (POINT *)r, 2);
}

/* ------------------------------------------------------------------ simulated mouse */
typedef struct {
    POINT from, to;
    int steps;
    HWND watch;             /* immediate checks of this window's pixels during the drag */
    int pause;              /* ms between moves */
    volatile LONG done;
} DRAG;

static void mouse_at(int x, int y, DWORD flags)
{
    SetCursorPos(x, y);
    mouse_event(MOUSEEVENTF_MOVE | flags, 0, 0, 0, 0);
}

static DWORD WINAPI drag_thread(LPVOID arg)
{
    DRAG *d = arg;
    mouse_at(d->from.x, d->from.y, 0);
    Sleep(60);
    mouse_at(d->from.x, d->from.y, MOUSEEVENTF_LEFTDOWN);
    Sleep(120);
    for (int s = 1; s <= d->steps; s++) {
        int x = d->from.x + (d->to.x - d->from.x) * s / d->steps;
        int y = d->from.y + (d->to.y - d->from.y) * s / d->steps;
        mouse_at(x, y, 0);
        Sleep(d->pause ? d->pause : 30);
        if (d->watch && (s % 4) == 0)
            check_now("mouse drag, pixels of the dragged window", d->watch);
    }
    Sleep(60);
    mouse_at(d->to.x, d->to.y, MOUSEEVENTF_LEFTUP);
    Sleep(60);
    d->done = 1;
    return 0;
}

static int drag_pause;
static void mouse_drag(POINT from, POINT to, int steps, HWND watch)
{
    static DRAG d;
    InterlockedIncrement(&progress);
    wsprintfA(last_step, "mouse drag from %d,%d to %d,%d", (int)from.x, (int)from.y, (int)to.x, (int)to.y);
    d.pause = drag_pause;
    d.from = from;
    d.to = to;
    d.steps = steps;
    d.watch = watch;
    d.done = 0;
    HANDLE t = CreateThread(NULL, 0, drag_thread, &d, 0, NULL);
    DWORD t0 = GetTickCount();
    while (!d.done && GetTickCount() - t0 < 30000) {
        pump();
        Sleep(5);
    }
    WaitForSingleObject(t, 5000);
    CloseHandle(t);
}

static POINT caption_point(HWND h)
{
    RECT r;
    GetWindowRect(h, &r);
    POINT p = { r.left + 60, r.top + GetSystemMetrics(SM_CXFRAME) + GetSystemMetrics(SM_CYCAPTION) / 2 };
    return p;
}

static unsigned rnd_state = 12345;
static int rnd(int n)
{
    rnd_state = rnd_state * 1103515245 + 12345;
    return (int)((rnd_state >> 16) % (unsigned)n);
}

/* ------------------------------------------------------------------ main */
/* WMTEST.CFG may name the phases to run ("mouse,dos"); anything else runs all */
static char phases[256];
static BOOL has_word(const char *w)
{
    int n = lstrlenA(w);
    for (const char *p = phases; *p; p++)
        if (!memcmp(p, w, n))
            return TRUE;
    return FALSE;
}
static BOOL want(const char *name)
{
    static const char *const all[] = { "zorder", "move", "resize", "child", "minmax", "mdi", "spdrag", "mouse", "dos",
                                       "stress" };
    BOOL any = FALSE;
    for (unsigned i = 0; i < sizeof all / sizeof *all; i++)
        if (has_word(all[i]))
            any = TRUE;
    return !any || has_word(name);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    int dos = -1;
    {
        HANDLE f = CreateFileA("C:\\INFINITY\\WMTEST.CFG", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        DWORD n = 0;
        if (f != INVALID_HANDLE_VALUE) {
            ReadFile(f, phases, sizeof phases - 1, &n, NULL);
            CloseHandle(f);
        }
        phases[n] = 0;
    }
    SW = GetSystemMetrics(SM_CXSCREEN);
    SH = GetSystemMetrics(SM_CYSCREEN);
    logf("start, screen %dx%d", SW, SH);
    {
        BITMAPINFO bi;
        memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = SW;
        bi.bmiHeader.biHeight = -SH;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        HBITMAP hb = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, (void **)&snap, NULL, 0);
        snap_dc = CreateCompatibleDC(NULL);
        SelectObject(snap_dc, hb);
        lab = HeapAlloc(GetProcessHeap(), 0, SW * SH);
        if (!snap || !lab) {
            logf("FAIL cannot allocate the screen copy");
            logf("WMTEST DONE");
            return 1;
        }
    }
    INT ci[2] = { COLOR_BACKGROUND, COLOR_APPWORKSPACE };
    COLORREF cv[2] = { DESK_COLOR, APPWS_COLOR };
    SetSysColors(2, ci, cv);

    /* A: clips its children; two overlapping children and a grandchild */
    HWND A = make_plain("A", RGB(201, 41, 45), TRUE, CS_HREDRAW | CS_VREDRAW, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, 0,
                        40, 40, 430, 330, NULL);
    InfUserStartSystem(A);
    HWND A1 = make_plain("A1", RGB(37, 171, 63), TRUE, 0,
                         WS_CHILD | WS_VISIBLE | WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_CLIPSIBLINGS |
                             WS_CLIPCHILDREN,
                         0, 20, 20, 210, 160, A);
    HWND A2 = make_plain("A2", RGB(49, 69, 187), FALSE, 0, WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL | WS_HSCROLL | WS_CLIPSIBLINGS,
                         0, 160, 100, 190, 130, A);
    HWND A1g = make_plain("A1g", RGB(211, 197, 31), TRUE, 0, WS_CHILD | WS_VISIBLE | WS_DLGFRAME, 0, 10, 10, 90, 60, A1);
    SetWindowPos(A2, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    /* B: does not clip its children (they do not overlap each other) */
    HWND B = make_plain("B", RGB(149, 59, 173), FALSE, 0, WS_OVERLAPPEDWINDOW | WS_VSCROLL, 0, 300, 210, 430, 310, NULL);
    HWND B1 = make_plain("B1", RGB(27, 183, 177), TRUE, 0, WS_CHILD | WS_VISIBLE | WS_CAPTION | WS_THICKFRAME, 0, 20,
                         20, 180, 130, B);
    HWND B2 = make_plain("B2", RGB(233, 129, 41), TRUE, CS_HREDRAW | CS_VREDRAW,
                         WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, WS_EX_CLIENTEDGE, 230, 40, 120, 150, B);
    HWND D = make_plain("D", RGB(113, 211, 101), TRUE, 0, WS_POPUP | WS_BORDER, 0, 620, 80, 200, 150, NULL);
    HWND E = make_plain("E", RGB(245, 105, 171), TRUE, 0, WS_CAPTION | WS_SYSMENU, WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                        820, 20, 180, 120, NULL);
    HWND R = make_plain("R", RGB(91, 121, 29), FALSE, 0, WS_POPUP, 0, 760, 250, 200, 160, NULL);
    SetWindowRgn(R, CreateRoundRectRgn(0, 0, 200, 160, 80, 80), FALSE);
    ShowWindow(A, SW_SHOWNORMAL);
    UpdateWindow(A);
    ShowWindow(B, SW_SHOWNOACTIVATE);
    ShowWindow(D, SW_SHOWNOACTIVATE);
    ShowWindow(E, SW_SHOWNOACTIVATE);
    ShowWindow(R, SW_SHOWNOACTIVATE);
    (void)A1g;

    CreateThread(NULL, 0, watchdog, NULL, 0, NULL);
    CreateThread(NULL, 0, gdi_game, NULL, 0, NULL);
    CreateThread(NULL, 0, dd_game, NULL, 0, NULL);
    for (int i = 0; i < 300 && (!gdi_game_wnd || !dd_game_wnd); i++)
        wait_pump(10);
    HWND G = gdi_game_wnd, H = dd_game_wnd;
    int gi = add_tw(G, "G", GAME_BG, K_GAME);
    int hi = add_tw(H, "H", DD_BG, K_DD);
    (void)gi;
    (void)hi;
    wait_pump(500);
    logf("windows up; game frames gdi %d dd %d", (int)gdi_frames, (int)dd_frames);
    check("initial layout");
    dd_lock_check = 1;
    for (int i = 0; i < 300 && dd_lock_check != 2; i++)
        wait_pump(10);
    checks++;
    if (dd_lock_check != 2 || dd_lock_bad) {
        failures++;
        logf("FAIL DirectDraw primary Lock/GetDC: %d of %d pixels differ from the screen", (int)dd_lock_bad,
             (int)dd_lock_n);
    } else
        logf("DirectDraw primary Lock reads the screen (%d pixels compared); GetDC drew on it", (int)dd_lock_n);
    check("after Lock and GetDC on the DirectDraw primary");

    /* ---------------- z-order: raise each one in turn */
    if (want("zorder")) {
    HWND tops[] = { B, G, D, H, R, A };
    for (int k = 0; k < 6; k++) {
        char t[64];
        SetForegroundWindow(tops[k]);
        SetWindowPos(tops[k], HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        wsprintfA(t, "raise %s", tw[idx_of(tops[k])].name);
        check(t);
    }
    /* children z-order */
    SetWindowPos(A1, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    check("child A1 above A2");
    SetWindowPos(A2, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    check("child A2 above A1");

    }
    /* ---------------- moves of top-level windows across each other */
    if (want("move")) {
    HWND movers[] = { A, B, D, R, G, H };
    for (int k = 0; k < 6; k++) {
        RECT r0;
        where(movers[k], &r0, FALSE);
        for (int s = 0; s < 6; s++) {
            char t[64];
            int x = 30 + (s * 131 + k * 97) % (SW - rect_w(&r0) - 60);
            int y = 30 + (s * 89 + k * 53) % (SH - rect_h(&r0) - 60);
            move_to(movers[k], x, y);
            wsprintfA(t, "move %s step %d to %d,%d", tw[idx_of(movers[k])].name, s, x, y);
            check(t);
        }
        move_to(movers[k], r0.left, r0.top);
    }
    check("moves restored");
    /* partly off every edge of the screen and back: what comes back into view repaints */
    {
        HWND offs[] = { A, B, G, H, R };
        for (int k = 0; k < 5; k++) {
            RECT r0;
            where(offs[k], &r0, FALSE);
            int w = rect_w(&r0), h = rect_h(&r0);
            const int to[5][2] = { { -w / 2, 100 }, { SW - w / 2, 150 }, { 120, SH - h / 3 }, { 200, -h / 3 },
                                   { -w / 3, -h / 3 } };
            for (int e = 0; e < 5; e++) {
                char t[64];
                move_to(offs[k], to[e][0], to[e][1]);
                wsprintfA(t, "%s partly off screen at %d,%d", tw[idx_of(offs[k])].name, to[e][0], to[e][1]);
                check(t);
            }
            move_to(offs[k], r0.left, r0.top);
            check("back on screen");
        }
    }

    }
    /* ---------------- resizes (all edges; the child frames are the known report) */
    if (want("resize")) {
    struct { HWND h; int dx, dy, dw, dh; } rs[] = {
        { A1, 0, 0, 60, 40 }, { A1, 0, 0, -90, -70 }, { A1, -10, -10, 50, 30 }, { A1, 25, 15, -20, -10 },
        { B1, 0, 0, 40, 50 }, { B1, 0, 0, -60, -60 }, { B1, 10, 5, 70, 20 }, { B1, -10, -5, -50, -10 },
        { A2, 0, 0, 40, 30 }, { A2, 0, 0, -80, -50 }, { A2, -30, -20, 30, 20 },
        { B2, 0, 0, 30, 30 }, { B2, 0, 0, -50, -60 },
        { A1g, 0, 0, 40, 30 }, { A1g, 60, 40, 0, 0 }, { A1g, 0, 0, 120, 90 }, { A1g, -60, -40, -160, -120 },
        { A, 0, 0, 80, 60 }, { A, 0, 0, -140, -100 }, { A, -20, -20, 60, 40 },
        { B, 0, 0, -120, -80 }, { B, 0, 0, 120, 80 }, { B, 30, 30, -30, -30 },
        { D, 0, 0, 80, 60 }, { D, -30, 0, -50, -40 },
        { G, 0, 0, 100, 70 }, { G, 0, 0, -140, -100 }, { G, -10, -10, 40, 30 },
        { H, 0, 0, 90, 60 }, { H, 0, 0, -130, -90 }, { H, 10, 10, 40, 30 },
    };
    for (unsigned k = 0; k < sizeof rs / sizeof *rs; k++) {
        RECT r;
        char t[80];
        where(rs[k].h, &r, TRUE);
        size_to(rs[k].h, r.left + rs[k].dx, r.top + rs[k].dy, rect_w(&r) + rs[k].dw, rect_h(&r) + rs[k].dh);
        wsprintfA(t, "resize %s by %d,%d %d,%d", tw[idx_of(rs[k].h)].name, rs[k].dx, rs[k].dy, rs[k].dw, rs[k].dh);
        check(t);
    }
    /* many small child resizes in a row, then one check (the drag case) */
    for (int s = 0; s < 20; s++) {
        RECT r;
        where(B1, &r, TRUE);
        size_to(B1, r.left, r.top, rect_w(&r) + ((s & 1) ? -7 : 11), rect_h(&r) + ((s & 2) ? -5 : 9));
        where(A1, &r, TRUE);
        size_to(A1, r.left + ((s & 1) ? 3 : -2), r.top, rect_w(&r) + ((s & 1) ? -9 : 13), rect_h(&r) + ((s & 2) ? 6 : -4));
    }
    check("20 quick child resizes");

    }
    /* ---------------- children moved within and partly outside their parents */
    if (want("child")) {
    {
        RECT r;
        where(A1, &r, TRUE);
        move_to(A1, -60, -40);
        check("A1 partly outside A (top-left)");
        move_to(A1, 330, 220);
        check("A1 partly outside A (bottom-right)");
        move_to(A1, r.left, r.top);
        where(A1g, &r, TRUE);
        move_to(A1g, 150, 100);
        check("grandchild A1g partly outside A1");
        move_to(A1g, r.left, r.top);
        ShowWindow(A2, SW_HIDE);
        check("hide child A2");
        ShowWindow(A2, SW_SHOWNA);
        check("show child A2");
        ShowScrollBar(A2, SB_VERT, FALSE);
        check("A2 without its vertical scroll bar");
        ShowScrollBar(A2, SB_VERT, TRUE);
        check("A2 with its vertical scroll bar back");
        ShowScrollBar(B, SB_VERT, FALSE);
        check("B without its scroll bar");
        ShowScrollBar(B, SB_VERT, TRUE);
        check("B with its scroll bar back");
        SetWindowLongA(B1, GWL_STYLE, GetWindowLongA(B1, GWL_STYLE) & ~WS_CAPTION);
        SetWindowPos(B1, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        check("B1 caption removed (frame changed)");
        SetWindowLongA(B1, GWL_STYLE, GetWindowLongA(B1, GWL_STYLE) | WS_CAPTION);
        SetWindowPos(B1, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        check("B1 caption back (frame changed)");
        /* B does not clip its children: a child moving into a part of B that
         * is still waiting to be painted must not be painted over by it */
        RECT b1r;
        where(B1, &b1r, TRUE);
        size_to(B1, 20, 5, 180, 120);
        check("B1 placed at the top of B");
        RECT pend = { 0, 140, 220, 270 };
        InvalidateRect(B, &pend, TRUE);
        size_to(B1, 20, 150, 180, 100);
        check("B1 moved into the part of B waiting for WM_PAINT");
        InvalidateRect(B, &pend, TRUE);
        size_to(B1, 20, 5, 180, 120);
        check("B1 moved out of the part of B waiting for WM_PAINT");
        pend.top = 0;
        InvalidateRect(B, &pend, TRUE);
        size_to(B1, 30, 15, 150, 150);
        check("B1 resized inside the part of B waiting for WM_PAINT");
        size_to(B1, b1r.left, b1r.top, rect_w(&b1r), rect_h(&b1r));
        check("B1 back");
    }

    }
    /* ---------------- minimise / restore / maximise */
    if (want("minmax")) {
    HWND mm[] = { A, B, G, H };
    for (int k = 0; k < 4; k++) {
        char t[64];
        const char *n = tw[idx_of(mm[k])].name;
        ShowWindow(mm[k], SW_MINIMIZE);
        wsprintfA(t, "minimise %s", n);
        check(t);
        ShowWindow(mm[k], SW_RESTORE);
        wsprintfA(t, "restore %s", n);
        check(t);
        ShowWindow(mm[k], SW_MAXIMIZE);
        wsprintfA(t, "maximise %s", n);
        check(t);
        ShowWindow(mm[k], SW_RESTORE);
        wsprintfA(t, "restore %s from maximised", n);
        check(t);
    }
    ShowWindow(A1, SW_MINIMIZE);
    check("minimise child A1");
    ShowWindow(A1, SW_RESTORE);
    check("restore child A1");
    ShowWindow(B1, SW_MAXIMIZE);
    check("maximise child B1");
    ShowWindow(B1, SW_RESTORE);
    check("restore child B1");

    }
    /* ---------------- a parent laying out its child from WM_SIZE; MDI children */
    if (want("mdi")) {
        HWND P = make_plain("P", RGB(173, 211, 227), TRUE, CS_HREDRAW | CS_VREDRAW,
                            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, 0, 380, 60, 360, 260, NULL);
        SetWindowLongA(P, GWL_WNDPROC, (LONG)sizer_proc);
        HWND P1 = make_plain("P1", RGB(117, 17, 61), TRUE, 0, WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL,
                             WS_EX_CLIENTEDGE, 10, 10, 100, 100, P);
        sizer_child = P1;
        ShowWindow(P, SW_SHOWNORMAL);
        check("P with a child it lays out");
        static const int ps[][4] = { { 380, 60, 460, 330 }, { 380, 60, 250, 180 }, { 330, 20, 300, 240 },
                                     { 360, 90, 420, 200 }, { 360, 90, 200, 330 }, { 380, 60, 360, 260 } };
        for (int k = 0; k < 6; k++) {
            char t[64];
            SetWindowPos(P, 0, ps[k][0], ps[k][1], ps[k][2], ps[k][3], SWP_NOZORDER);
            wsprintfA(t, "P resized to %dx%d, its child follows", ps[k][2], ps[k][3]);
            check(t);
        }
        /* by the mouse: the bottom-right corner, then the left edge */
        RECT pr;
        where(P, &pr, FALSE);
        POINT c = { pr.right - 2, pr.bottom - 2 }, c2 = { pr.right + 60, pr.bottom + 40 };
        mouse_drag(c, c2, 10, NULL);
        check("P resized by the mouse, bigger");
        mouse_drag(c2, c, 10, NULL);
        check("P resized by the mouse, back");
        where(P, &pr, FALSE);
        POINT l = { pr.left + 1, (pr.top + pr.bottom) / 2 }, l2 = { pr.left + 70, (pr.top + pr.bottom) / 2 };
        mouse_drag(l, l2, 10, NULL);
        check("P resized by the mouse from its left edge");
        show_step("P resized by the mouse from its left edge");
        mouse_drag(l2, l, 10, NULL);
        check("P resized by the mouse from its left edge, back");
        ShowWindow(P, SW_MAXIMIZE);
        check("P maximised");
        ShowWindow(P, SW_RESTORE);
        check("P restored");
        /* a child with a sizing frame, resized with the mouse inside its parent */
        SetForegroundWindow(A);
        SetWindowPos(A, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        RECT ar;
        where(A1, &ar, FALSE);
        POINT a = { ar.right - 2, ar.bottom - 2 }, a2 = { ar.right + 50, ar.bottom + 30 };
        mouse_drag(a, a2, 10, NULL);
        check("child A1 resized by the mouse, bigger");
        show_step("child A1 resized by the mouse, bigger");
        mouse_drag(a2, a, 10, NULL);
        check("child A1 resized by the mouse, back");
        where(A1, &ar, FALSE);
        POINT a3 = { ar.left + 1, ar.top + 1 }, a4 = { ar.left + 30, ar.top + 20 };
        mouse_drag(a3, a4, 10, NULL);
        check("child A1 resized by the mouse from its top-left corner");
        mouse_drag(a4, a3, 10, NULL);
        check("child A1 resized by the mouse from its top-left corner, back");
        POINT a5 = caption_point(A1), a6 = { a5.x + 60, a5.y + 40 };
        mouse_drag(a5, a6, 10, NULL);
        check("child A1 moved by the mouse");
        mouse_drag(a6, a5, 10, NULL);
        check("child A1 moved by the mouse, back");
        ShowWindow(P, SW_HIDE);
        check("P hidden");

        /* MDI: a frame, its client and two children */
        WNDCLASSA wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = mdi_frame_proc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
        wc.hbrBackground = CreateSolidBrush(RGB(191, 91, 11));
        wc.lpszClassName = "WmMdiFrame";
        RegisterClassA(&wc);
        HWND M = CreateWindowExA(0, "WmMdiFrame", "MDI", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, 420, 120, 480, 380, NULL,
                                 NULL, inst, NULL);
        add_tw(M, "M", RGB(191, 91, 11), K_PLAIN);
        CLIENTCREATESTRUCT ccs = { NULL, 1000 };
        RECT mc;
        GetClientRect(M, &mc);
        mdi_client = CreateWindowExA(WS_EX_CLIENTEDGE, "MDICLIENT", NULL,
                                     WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_VSCROLL | WS_HSCROLL, 0, 0, mc.right,
                                     mc.bottom, M, (HMENU)1, inst, &ccs);
        add_tw(mdi_client, "Mc", APPWS_COLOR, K_PLAIN);
        HWND mk[2];
        COLORREF mfill[2] = { RGB(33, 147, 97), RGB(207, 57, 157) };
        for (int k = 0; k < 2; k++) {
            char cls[16];
            wsprintfA(cls, "WmMdiKid%d", k);
            wc.lpfnWndProc = mdi_child_proc;
            wc.hbrBackground = CreateSolidBrush(mfill[k]);
            wc.lpszClassName = cls;
            wc.style = k ? 0 : CS_HREDRAW | CS_VREDRAW;
            RegisterClassA(&wc);
            mk[k] = CreateMDIWindowA(cls, k ? "M2" : "M1", WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPSIBLINGS,
                                     20 + k * 90, 20 + k * 60, 220, 160, mdi_client, inst, 0);
            add_tw(mk[k], k ? "M2" : "M1", mfill[k], K_PLAIN);
        }
        ShowWindow(M, SW_SHOWNORMAL);
        check("MDI frame with two children");
        SendMessageA(mdi_client, WM_MDIACTIVATE, (WPARAM)mk[0], 0);
        check("MDI child M1 activated");
        static const int mm2[][4] = { { 60, 40, 260, 180 }, { 150, 100, 200, 150 }, { 250, 180, 260, 200 },
                                      { -40, -30, 200, 140 }, { 30, 30, 180, 120 } };
        for (int k = 0; k < 5; k++) {
            char t[64];
            SetWindowPos(mk[k & 1], 0, mm2[k][0], mm2[k][1], mm2[k][2], mm2[k][3], SWP_NOZORDER | SWP_NOACTIVATE);
            wsprintfA(t, "MDI child M%d to %d,%d %dx%d", (k & 1) + 1, mm2[k][0], mm2[k][1], mm2[k][2], mm2[k][3]);
            check(t);
        }
        SetWindowPos(M, 0, 0, 0, 380, 300, SWP_NOMOVE | SWP_NOZORDER);
        check("MDI frame smaller");
        SetWindowPos(M, 0, 0, 0, 520, 420, SWP_NOMOVE | SWP_NOZORDER);
        check("MDI frame bigger");
        SendMessageA(mdi_client, WM_MDICASCADE, 0, 0);
        check("MDI cascade");
        SendMessageA(mdi_client, WM_MDITILE, MDITILE_VERTICAL, 0);
        check("MDI tile");
        show_step("MDI tile");
        SendMessageA(mdi_client, WM_MDIACTIVATE, (WPARAM)mk[1], 0);
        check("MDI child M2 activated");
        RECT kr;
        where(mk[1], &kr, FALSE);
        POINT k1 = { kr.right - 2, kr.bottom - 2 }, k2 = { kr.right - 60, kr.bottom - 40 };
        mouse_drag(k1, k2, 10, NULL);
        check("MDI child M2 resized by the mouse");
        mouse_drag(k2, k1, 10, NULL);
        check("MDI child M2 resized by the mouse, back");
        POINT k3 = caption_point(mk[1]), k4 = { k3.x - 50, k3.y + 30 };
        mouse_drag(k3, k4, 10, NULL);
        check("MDI child M2 moved by the mouse");
        ShowWindow(mk[0], SW_MINIMIZE);
        check("MDI child M1 minimised");
        show_step("MDI child M1 minimised");
        ShowWindow(mk[0], SW_RESTORE);
        check("MDI child M1 restored");
        SendMessageA(mdi_client, WM_MDIMAXIMIZE, (WPARAM)mk[1], 0);
        check("MDI child M2 maximised");
        show_step("MDI child M2 maximised");
        SetWindowPos(M, 0, 0, 0, 440, 340, SWP_NOMOVE | SWP_NOZORDER);
        check("MDI frame resized with a maximised child");
        SendMessageA(mdi_client, WM_MDIRESTORE, (WPARAM)mk[1], 0);
        check("MDI child M2 restored");
        ShowWindow(M, SW_HIDE);
        check("MDI frame hidden");
    }

    /* ---------------- drag A across both games with SetWindowPos, checking A at once */
    if (want("spdrag")) {
    SetForegroundWindow(A);
    SetWindowPos(A, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    move_to(E, SW - 200, 10);
    {
        RECT g, hh, a;
        where(G, &g, FALSE);
        where(H, &hh, FALSE);
        where(A, &a, FALSE);
        int x0 = g.left - 60, y0 = g.top - 30, x1 = hh.right - rect_w(&a) + 40, y1 = hh.top - 20;
        if (x1 + rect_w(&a) > SW - 2)
            x1 = SW - 2 - rect_w(&a);
        if (y0 + rect_h(&a) > SH - 2)
            y0 = SH - 2 - rect_h(&a);
        if (y1 + rect_h(&a) > SH - 2)
            y1 = SH - 2 - rect_h(&a);
        if (x0 < 2) x0 = 2;
        if (y0 < 2) y0 = 2;
        wait_pump(100);
        for (int s = 0; s <= 40; s++) {
            move_to(A, x0 + (x1 - x0) * s / 40, y0 + (y1 - y0) * s / 40);
            check_now("SetWindowPos drag of A over the games", A);
            if (s % 10 == 5)
                check("SetWindowPos drag of A, settled");
            Sleep(15);
        }
        move_to(A, a.left, a.top);
        check("A back after the drag");
    }

    }
    /* ---------------- drags with simulated mouse input */
    if (want("mouse")) {
    {
        RECT a, g;
        where(A, &a, FALSE);
        where(G, &g, FALSE);
        POINT p = caption_point(A);
        POINT q = { p.x + (g.left + 40 - a.left), p.y + (g.top - 20 - a.top) };
        if (q.y + rect_h(&a) - (p.y - a.top) > SH - 2)
            q.y = SH - 2 - rect_h(&a) + (p.y - a.top);
        mouse_drag(p, q, 24, A);
        RECT a2;
        where(A, &a2, FALSE);
        logf("mouse drag of A: %d,%d -> %d,%d (wanted a move by %d,%d)", a.left, a.top, a2.left, a2.top, q.x - p.x,
             q.y - p.y);
        if (a2.left - a.left != q.x - p.x || a2.top - a.top != q.y - p.y) {
            failures++;
            logf("FAIL the mouse drag did not move A where the pointer went");
        }
        checks++;
        check("after the mouse drag of A");
        /* back across the other way */
        p = caption_point(A);
        q.x = p.x - (a2.left - a.left);
        q.y = p.y - (a2.top - a.top);
        mouse_drag(p, q, 16, A);
        check("after the mouse drag of A back");
        /* resize B by its bottom-right corner */
        RECT b;
        where(B, &b, FALSE);
        SetForegroundWindow(B);
        SetWindowPos(B, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        wait_pump(100);
        POINT c = { b.right - 2, b.bottom - 2 };
        POINT c2 = { b.right + 70, b.bottom + 50 };
        if (c2.x > SW - 5) c2.x = SW - 5;
        if (c2.y > SH - 5) c2.y = SH - 5;
        mouse_drag(c, c2, 12, NULL);
        RECT b2;
        where(B, &b2, FALSE);
        logf("mouse resize of B: %dx%d -> %dx%d", rect_w(&b), rect_h(&b), rect_w(&b2), rect_h(&b2));
        check("after the mouse resize of B");
        mouse_drag(c2, c, 12, NULL);
        check("after the mouse resize of B back");
        /* drag the GDI game itself over the others: its own thread runs the move loop */
        where(G, &g, FALSE);
        p = caption_point(G);
        q.x = p.x + 360;
        q.y = p.y - 120;
        if (q.y < 20)
            q.y = 20;
        mouse_drag(p, q, 20, G);
        check("after the mouse drag of the GDI game");
        p = caption_point(G);
        q.x = p.x - 360;
        q.y = p.y + 120;
        mouse_drag(p, q, 20, G);
        check("after the mouse drag of the GDI game back");
        /* and the DirectDraw game */
        p = caption_point(H);
        q.x = p.x - 300;
        q.y = p.y - 200;
        mouse_drag(p, q, 20, H);
        check("after the mouse drag of the DirectDraw game");
        p = caption_point(H);
        q.x = p.x + 300;
        q.y = p.y + 200;
        mouse_drag(p, q, 20, H);
        check("after the mouse drag of the DirectDraw game back");
        /* fast: A flung back and forth over both games, 2 ms between moves */
        drag_pause = 2;
        for (int k = 0; k < 4; k++) {
            p = caption_point(A);
            q.x = (k & 1) ? p.x - 420 : p.x + 420;
            q.y = (k & 1) ? p.y - 330 : p.y + 330;
            if (q.x < 70) q.x = 70;
            if (q.x > SW - 400) q.x = SW - 400;
            if (q.y < 12) q.y = 12;
            if (q.y > SH - 340) q.y = SH - 340;
            mouse_drag(p, q, 60, NULL);
        }
        drag_pause = 0;
        check("after fast mouse drags of A over the games");
    }

    }
    /* ---------------- a DOS program in a window */
    if (want("dos")) {
    if (WinExec("C:\\INFINITY\\SYSTEM\\DOSWIN.EXE C:\\INFINITY\\DOSTEST\\DEMO.COM", SW_SHOWNORMAL) > 31) {
        HWND dw = NULL;
        for (int i = 0; i < 150 && !(dw = FindWindowA("Infinity95DosWindow", NULL)); i++)
            wait_pump(100);
        if (dw) {
            for (int i = 0; i < 50 && !IsWindowVisible(dw); i++)
                wait_pump(100);
            wait_pump(1500);
            dos = add_tw(dw, "DOS", 0, K_DOS);
            RECT r, cr;
            where(dw, &r, FALSE);
            client_screen(dw, &cr);
            snapshot();
            int shown = 0, all = 0;
            for (int y = cr.top; y < cr.bottom; y += 4)
                for (int x = cr.left; x < cr.right; x += 4)
                    if (x >= 0 && y >= 0 && x < SW && y < SH) {
                        all++;
                        shown += snap[y * SW + x] != px_of(DESK_COLOR);
                    }
            logf("DOS window at %d,%d %dx%d, client %dx%d, %d of %d samples drawn", r.left, r.top, rect_w(&r),
                 rect_h(&r), rect_w(&cr), rect_h(&cr), shown, all);
            checks++;
            if (!all || shown * 10 < all * 9) {
                failures++;
                logf("FAIL the DOS window does not show the program's screen");
            }
            check("DOS window up");
            for (int s = 0; s < 8; s++) {
                char t[64];
                int x = 20 + (s * 157) % (SW - rect_w(&r) - 40), y = 20 + (s * 101) % (SH - rect_h(&r) - 40);
                move_to(dw, x, y);
                wsprintfA(t, "move the DOS window to %d,%d", x, y);
                check(t);
            }
            /* our windows over it, and it over them */
            SetForegroundWindow(A);
            SetWindowPos(A, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
            where(dw, &r, FALSE);
            RECT a;
            where(A, &a, FALSE);
            check("A raised over the DOS window");
            for (int s = 0; s <= 20; s++) {
                move_to(A, (r.left > 100 ? r.left - 100 : 2) + s * 20, r.top + 20);   /* on screen all the way */
                check_now("A dragged over the DOS window", A);
                Sleep(20);
            }
            check("A over the DOS window, settled");
            SetForegroundWindow(dw);
            wait_pump(200);
            check("DOS window raised over A");
            POINT p = caption_point(dw);
            POINT q = { p.x + 200, p.y + 100 };
            if (q.y > SH - 200)
                q.y = SH - 200;
            mouse_drag(p, q, 16, NULL);
            check("after a mouse drag of the DOS window");
            ShowWindow(dw, SW_MINIMIZE);
            check("DOS window minimised");
            ShowWindow(dw, SW_RESTORE);
            wait_pump(500);
            check("DOS window restored");
            ShowWindow(dw, SW_MAXIMIZE);
            wait_pump(500);
            check("DOS window maximised");
            ShowWindow(dw, SW_RESTORE);
            wait_pump(500);
            check("DOS window restored from maximised");
            move_to(A, a.left, a.top);
        } else {
            checks++;
            failures++;
            logf("FAIL no DOS window appeared");
        }
    } else {
        checks++;
        failures++;
        logf("FAIL cannot start DOSWIN.EXE");
    }

    }
    /* ---------------- stress: rapid random moves, sizes and z-order changes while the games run,
     * with the GDI game's thread moving a main-thread window at the same time */
    if (want("stress")) {
    {
        HWND all[] = { A, B, D, R, G, H, A1, A2, B1, B2, dos >= 0 ? tw[dos].h : A };
        game_pokes = D;
        /* siblings are about to overlap at random: which of two overlapping
         * siblings shows is only defined when the lower one clips siblings */
        SetWindowLongA(B1, GWL_STYLE, GetWindowLongA(B1, GWL_STYLE) | WS_CLIPSIBLINGS);
        DWORD t0 = GetTickCount();
        int ops = 0, busy = 0;
        static char oplog[25][80];
        for (int s = 0; s < 400; s++) {
            HWND h = all[rnd(11)];
            RECT r;
            where(h, &r, TRUE);
            BOOL child = (GetWindowLongA(h, GWL_STYLE) & WS_CHILD) != 0;
            int range_x = child ? 300 : SW - 300, range_y = child ? 200 : SH - 250;
            const char *n = idx_of(h) >= 0 ? tw[idx_of(h)].name : "?";
            char *o = oplog[s % 25];
            int x, y;
            switch (rnd(5)) {
            case 0:
            case 1:
                x = rnd(range_x) - (child ? 40 : 0);
                y = rnd(range_y) - (child ? 30 : 0);
                move_to(h, x, y);
                wsprintfA(o, "move %s to %d,%d", n, x, y);
                break;
            case 2:
                x = 120 + rnd(240);
                y = 90 + rnd(180);
                size_to(h, r.left, r.top, x, y);
                wsprintfA(o, "size %s to %dx%d", n, x, y);
                break;
            case 3:
                x = rnd(2);
                SetWindowPos(h, x ? HWND_TOP : HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                wsprintfA(o, "%s to the %s", n, x ? "top" : "bottom");
                break;
            case 4:
                if (!child)
                    SetForegroundWindow(h);
                wsprintfA(o, "foreground %s", n);
                break;
            }
            ops++;
            if ((s & 7) == 0)
                pump();
            if ((s % 25) == 24) {
                /* a settled check every 25 operations (the game thread keeps moving D meanwhile) */
                DWORD c0 = GetTickCount();
                HWND keep = game_pokes;
                game_pokes = NULL;
                Sleep(40);
                char t[64];
                wsprintfA(t, "stress, after operation %d", s + 1);
                if (!check(t))
                    for (int k = 0; k < 25; k++)
                        logf("   op %d: %s", s - 24 + k, oplog[(s + 1 + k) % 25]);
                game_pokes = keep;
                busy += GetTickCount() - c0;
            }
        }
        game_pokes = NULL;
        logf("stress: %d operations in %u ms, the game thread moved D %d times; frames gdi %d dd %d", ops,
             (unsigned)(GetTickCount() - t0 - busy), (int)game_poke_count, (int)gdi_frames, (int)dd_frames);
        check("after the stress run");
        /* tidy layout, then everything once more */
        SetWindowPos(A, 0, 40, 40, 430, 330, SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowPos(B, 0, 300, 210, 430, 310, SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowPos(G, 0, 110, 390, 320, 240, SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowPos(H, 0, 570, 430, 300, 220, SWP_NOZORDER | SWP_NOACTIVATE);
        check("final layout");
    }

    }
    /* spot checks with GetPixel against the BitBlt copy */
    {
        HDC s = GetDC(NULL);
        wait_pump(100);
        snapshot();
        int diff = 0, n = 0;
        RECT r;
        where(A, &r, FALSE);
        for (int k = 0; k < 40; k++) {
            int x = r.left + 5 + rnd(rect_w(&r) - 10), y = r.top + 5 + rnd(rect_h(&r) - 10);
            if (x < 0 || y < 0 || x >= SW || y >= SH)
                continue;
            COLORREF c = GetPixel(s, x, y);
            n++;
            diff += px_of(c) != snap[y * SW + x];
        }
        ReleaseDC(NULL, s);
        checks++;
        if (diff) {
            failures++;
            logf("FAIL GetPixel and BitBlt disagree on %d of %d screen pixels", diff, n);
        }
    }

    logf("game frames: gdi %d, directdraw %d%s", (int)gdi_frames, (int)dd_frames, dd_fail ? " (DirectDraw failed)" : "");
    if (gdi_frames < 50 || dd_frames < 50 || dd_fail) {
        failures++;
        logf("FAIL a game did not keep running");
    }
    checks++;
    logf("finished: %d checks, %d failed; %d immediate checks, %d failed", checks, failures, transient_checks,
         transient_failures);
    logf("WMTEST DONE");
    quit_games = 1;
    if (dos >= 0)
        PostMessageA(tw[dos].h, WM_CLOSE, 0, 0);
    wait_pump(300);
    return failures ? 1 : 0;
}
