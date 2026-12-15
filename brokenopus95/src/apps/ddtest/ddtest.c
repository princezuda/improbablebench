/* DirectDraw / WinG / DirectInput test application.
 *
 *   ddtest win     windowed: an 8 bit primary (emulated) with a clipper, an
 *                  off-screen frame surface, a colour-keyed sprite moved with
 *                  BltFast, and a topmost window overlapping the client area.
 *                  A colour fill wider than the client area checks clipping.
 *   ddtest full    exclusive 640x480x8, a flip chain and palette animation
 *   ddtest low     exclusive 320x200x8 (scaled up and centred)
 *   ddtest switch  full, then a second application takes the foreground and
 *                  gives it back (mode restore, lost surfaces, Restore)
 *   ddtest wing    WinG: an 8 bpp top-down DIB, WinGBitBlt and WinGStretchBlt
 *   ddtest keys    DirectInput keyboard (and mouse) state and buffered data
 *
 * Without arguments (the kernel starts it when C:\INFINITY\DDTEST.CFG exists)
 * the mode comes from C:\INFINITY\DD<MODE>.CFG, e.g.
 *     make image TESTCFG="DDTEST.CFG DDWIN.CFG"
 * Results are written with OutputDebugString ("DDTEST: ..."). */
#include <windows.h>
#include <ddraw.h>
#define DIRECTINPUT_VERSION 0x0500
#include <dinput.h>

BOOL WINAPI InfUserStartSystem(HWND shell);

static void logf(const char *fmt, ...)
{
    char b[300];
    va_list ap;
    va_start(ap, fmt);
    lstrcpyA(b, "DDTEST: ");
    wvsprintfA(b + 8, fmt, ap);
    va_end(ap);
    OutputDebugStringA(b);
}

#define CHECK(what, hr) check_hr(what, (HRESULT)(hr))
static int failures;
static HRESULT check_hr(const char *what, HRESULT hr)
{
    if (FAILED(hr)) {
        failures++;
        logf("FAIL %s: %08x", what, (unsigned)hr);
    } else
        logf("ok   %s (%x)", what, (unsigned)hr);
    return hr;
}

static const GUID my_IID_IDirectDraw2 = { 0xB3A6F3E0, 0x2B43, 0x11CF, { 0xA2, 0xDE, 0x00, 0xAA, 0x00, 0xB9, 0x33, 0x56 } };
static const GUID my_IID_IDirectDrawSurface3 = { 0xDA044E00, 0x69B2, 0x11D0, { 0xA1, 0xD5, 0x00, 0xAA, 0x00, 0xB8, 0xDF, 0xBB } };
static const GUID my_GUID_SysKeyboard = { 0x6F1D2B61, 0xD5A0, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID my_GUID_SysMouse = { 0x6F1D2B60, 0xD5A0, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID my_GUID_Key = { 0x55728220, 0xD33C, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID my_GUID_XAxis = { 0xA36D02E0, 0xC9F3, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID my_GUID_YAxis = { 0xA36D02E1, 0xC9F3, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID my_GUID_ZAxis = { 0xA36D02E2, 0xC9F3, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };

static LRESULT CALLBACK quiet_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, m, wp, lp);
}

static char overlap_text[64] = "OVERLAPPING WINDOW";

static LRESULT CALLBACK overlap_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        HBRUSH b = CreateSolidBrush(RGB(40, 200, 60));
        FillRect(dc, &r, b);
        DeleteObject(b);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(0, 0, 0));
        DrawTextA(dc, overlap_text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcA(h, m, wp, lp);
}

static HWND make_window(const char *cls, const char *title, DWORD style, DWORD ex, int x, int y, int w, int h,
                        WNDPROC proc, HBRUSH bg)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = bg;
    wc.lpszClassName = cls;
    RegisterClassA(&wc);
    return CreateWindowExA(ex, cls, title, style, x, y, w, h, NULL, NULL, wc.hInstance, NULL);
}

static BOOL pump(void)
{
    MSG m;
    while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
        if (m.message == WM_QUIT)
            return FALSE;
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    return TRUE;
}

static int enum_modes;
static HRESULT WINAPI mode_cb(LPDDSURFACEDESC d, LPVOID ctx)
{
    if (enum_modes < 30)
        logf("  mode %dx%dx%d pitch %d", (int)d->dwWidth, (int)d->dwHeight, (int)d->ddpfPixelFormat.dwRGBBitCount,
             (int)d->lPitch);
    enum_modes++;
    return DDENUMRET_OK;
}

static BOOL WINAPI driver_cb(GUID *g, LPSTR desc, LPSTR name, LPVOID ctx)
{
    logf("driver: %s (%s) guid %p", desc, name, g);
    return TRUE;
}

/* an 8 bit sprite: a ring, index 0 transparent */
static void draw_sprite(LPDIRECTDRAWSURFACE s, int size, BYTE c1, BYTE c2)
{
    DDSURFACEDESC d;
    memset(&d, 0, sizeof d);
    d.dwSize = sizeof d;
    if (FAILED(CHECK("sprite Lock", IDirectDrawSurface_Lock(s, NULL, &d, DDLOCK_WAIT, NULL))))
        return;
    BYTE *p = d.lpSurface;
    int r = size / 2;
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            int dx = x - r, dy = y - r, q = dx * dx + dy * dy;
            p[y * d.lPitch + x] = q < (r - 1) * (r - 1) ? (q < (r / 2) * (r / 2) ? c2 : c1) : 0;
        }
    IDirectDrawSurface_Unlock(s, NULL);
}

/* ------------------------------------------------------------------ (a) windowed */
static void test_windowed(void)
{
    HWND main = make_window("DDWin", "DirectDraw windowed", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 60, 60, 328, 268,
                            quiet_proc, NULL);
    HWND over = make_window("DDOver", "", WS_POPUP | WS_BORDER | WS_VISIBLE, WS_EX_TOPMOST, 260, 200, 220, 140,
                            overlap_proc, NULL);
    UpdateWindow(over);
    SetForegroundWindow(main);
    LPDIRECTDRAW dd;
    DirectDrawEnumerateA(driver_cb, NULL);
    if (FAILED(CHECK("DirectDrawCreate", DirectDrawCreate(NULL, &dd, NULL))))
        return;
    LPDIRECTDRAW2 dd2;
    if (SUCCEEDED(CHECK("QI IDirectDraw2", IDirectDraw_QueryInterface(dd, &my_IID_IDirectDraw2, (void **)&dd2)))) {
        DWORD total = 0, fr = 0;
        DDSCAPS caps = { DDSCAPS_VIDEOMEMORY };
        CHECK("GetAvailableVidMem", IDirectDraw2_GetAvailableVidMem(dd2, &caps, &total, &fr));
        logf("vidmem total %u free %u", (unsigned)total, (unsigned)fr);
        IDirectDraw2_Release(dd2);
    }
    DDCAPS hw, hel;
    memset(&hw, 0, sizeof hw);
    memset(&hel, 0, sizeof hel);
    hw.dwSize = hel.dwSize = sizeof hw;
    CHECK("GetCaps", IDirectDraw_GetCaps(dd, &hw, &hel));
    logf("caps %08x ckey %08x fx %08x pal %08x", (unsigned)hw.dwCaps, (unsigned)hw.dwCKeyCaps, (unsigned)hw.dwFXCaps,
         (unsigned)hw.dwPalCaps);
    CHECK("EnumDisplayModes", IDirectDraw_EnumDisplayModes(dd, 0, NULL, NULL, mode_cb));
    logf("%d display modes", enum_modes);
    CHECK("SetCooperativeLevel NORMAL", IDirectDraw_SetCooperativeLevel(dd, main, DDSCL_NORMAL));
    /* a 256 colour desktop, as windowed games of the time asked for */
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    CHECK("SetDisplayMode 8 bpp desktop", IDirectDraw_SetDisplayMode(dd, sw, sh, 8));
    DDSURFACEDESC d;
    memset(&d, 0, sizeof d);
    d.dwSize = sizeof d;
    d.dwFlags = DDSD_CAPS;
    d.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE;
    LPDIRECTDRAWSURFACE prim, frame, sprite;
    if (FAILED(CHECK("CreateSurface primary", IDirectDraw_CreateSurface(dd, &d, &prim, NULL))))
        return;
    CHECK("GetSurfaceDesc primary", IDirectDrawSurface_GetSurfaceDesc(prim, &d));
    logf("primary %dx%dx%d pitch %d caps %08x", (int)d.dwWidth, (int)d.dwHeight,
         (int)d.ddpfPixelFormat.dwRGBBitCount, (int)d.lPitch, (unsigned)d.ddsCaps.dwCaps);
    PALETTEENTRY pe[256];
    for (int i = 0; i < 256; i++) {
        pe[i].peRed = (i & 0xE0);
        pe[i].peGreen = (i & 0x1C) << 3;
        pe[i].peBlue = (i & 0x03) << 6;
        pe[i].peFlags = 0;
    }
    /* a few named colours */
    pe[1].peRed = 20, pe[1].peGreen = 30, pe[1].peBlue = 120;      /* background */
    pe[2].peRed = 60, pe[2].peGreen = 80, pe[2].peBlue = 200;      /* stripes */
    pe[3].peRed = 255, pe[3].peGreen = 220, pe[3].peBlue = 0;      /* sprite */
    pe[4].peRed = 255, pe[4].peGreen = 0, pe[4].peBlue = 0;        /* sprite centre, red bar */
    pe[255].peRed = pe[255].peGreen = pe[255].peBlue = 255;
    LPDIRECTDRAWPALETTE pal;
    CHECK("CreatePalette", IDirectDraw_CreatePalette(dd, DDPCAPS_8BIT | DDPCAPS_ALLOW256, pe, &pal, NULL));
    CHECK("SetPalette primary", IDirectDrawSurface_SetPalette(prim, pal));
    LPDIRECTDRAWCLIPPER clip;
    CHECK("CreateClipper", IDirectDraw_CreateClipper(dd, 0, &clip, NULL));
    CHECK("Clipper SetHWnd", IDirectDrawClipper_SetHWnd(clip, 0, main));
    CHECK("SetClipper primary", IDirectDrawSurface_SetClipper(prim, clip));
    RECT cr;
    GetClientRect(main, &cr);
    int cw = cr.right, ch = cr.bottom;
    memset(&d, 0, sizeof d);
    d.dwSize = sizeof d;
    d.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
    d.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY;
    d.dwWidth = cw;
    d.dwHeight = ch;
    CHECK("CreateSurface frame", IDirectDraw_CreateSurface(dd, &d, &frame, NULL));
    LPDIRECTDRAWSURFACE back;
    CHECK("CreateSurface background", IDirectDraw_CreateSurface(dd, &d, &back, NULL));
    d.dwWidth = d.dwHeight = 48;
    d.dwFlags |= DDSD_CKSRCBLT;
    d.ddckCKSrcBlt.dwColorSpaceLowValue = d.ddckCKSrcBlt.dwColorSpaceHighValue = 0;
    CHECK("CreateSurface sprite (colour key)", IDirectDraw_CreateSurface(dd, &d, &sprite, NULL));
    draw_sprite(sprite, 48, 3, 4);
    /* background: stripes with a colour fill, then GDI text through GetDC */
    DDBLTFX fx;
    memset(&fx, 0, sizeof fx);
    fx.dwSize = sizeof fx;
    fx.dwFillColor = 1;
    CHECK("Blt COLORFILL", IDirectDrawSurface_Blt(back, NULL, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx));
    fx.dwFillColor = 2;
    for (int y = 0; y < ch; y += 24) {
        RECT s = { 0, y, cw, y + 8 };
        IDirectDrawSurface_Blt(back, &s, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
    }
    HDC sdc;
    if (SUCCEEDED(CHECK("GetDC background", IDirectDrawSurface_GetDC(back, &sdc)))) {
        SetBkMode(sdc, TRANSPARENT);
        SetTextColor(sdc, RGB(255, 255, 255));
        TextOutA(sdc, 8, ch - 20, "GDI text on an 8 bpp surface", 28);
        CHECK("ReleaseDC background", IDirectDrawSurface_ReleaseDC(back, sdc));
    }
    DWORD size = 0;
    CHECK("GetClipList size", IDirectDrawClipper_GetClipList(clip, NULL, NULL, &size));
    BYTE rgnbuf[1024];
    size = sizeof rgnbuf;
    if (SUCCEEDED(CHECK("GetClipList", IDirectDrawClipper_GetClipList(clip, NULL, (LPRGNDATA)rgnbuf, &size)))) {
        RGNDATA *rd = (RGNDATA *)rgnbuf;
        RECT *rr = (RECT *)rd->Buffer;
        logf("clip list: %u rects", (unsigned)rd->rdh.nCount);
        for (DWORD i = 0; i < rd->rdh.nCount && i < 8; i++)
            logf("  %d,%d-%d,%d", (int)rr[i].left, (int)rr[i].top, (int)rr[i].right, (int)rr[i].bottom);
    }
    /* BltFast must refuse to clip */
    HRESULT hr = IDirectDrawSurface_BltFast(prim, 0, 0, sprite, NULL, DDBLTFAST_SRCCOLORKEY);
    logf("BltFast to clipped primary: %08x (expect DDERR_BLTFASTCANTCLIP %08x)", (unsigned)hr,
         (unsigned)DDERR_BLTFASTCANTCLIP);
    DWORD start = GetTickCount(), frames = 0;
    int x = 0, y = 20, vx = 3, vy = 2;
    while (pump() && GetTickCount() - start < 60000) {
        IDirectDrawSurface_BltFast(frame, 0, 0, back, NULL, DDBLTFAST_NOCOLORKEY | DDBLTFAST_WAIT);
        IDirectDrawSurface_BltFast(frame, x, y, sprite, NULL, DDBLTFAST_SRCCOLORKEY | DDBLTFAST_WAIT);
        x += vx;
        y += vy;
        if (x < 0 || x > cw - 48) {
            vx = -vx;
            x += 2 * vx;
        }
        if (y < 0 || y > ch - 48) {
            vy = -vy;
            y += 2 * vy;
        }
        POINT o = { 0, 0 };
        ClientToScreen(main, &o);
        RECT dst = { o.x, o.y, o.x + cw, o.y + ch };
        HRESULT b = IDirectDrawSurface_Blt(prim, &dst, frame, NULL, DDBLT_WAIT, NULL);
        /* a red bar wider than the client area: the clipper must cut it */
        RECT bar = { o.x - 40, o.y + 4, o.x + cw + 40, o.y + 12 };
        fx.dwFillColor = 4;
        HRESULT b2 = IDirectDrawSurface_Blt(prim, &bar, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
        if (!frames)
            logf("first frame Blt %08x, clipped fill %08x", (unsigned)b, (unsigned)b2);
        frames++;
        if (frames == 150)
            logf("150 frames in %u ms, sprite at %d,%d", (unsigned)(GetTickCount() - start), x, y);
        Sleep(15);
    }
}

/* ------------------------------------------------------------------ (b) exclusive */
static void test_fullscreen(int w, int h, BOOL switch_away)
{
    HWND wnd = make_window("DDFull", "DirectDraw full screen", WS_POPUP | WS_VISIBLE, 0, 0, 0,
                           GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), quiet_proc,
                           (HBRUSH)GetStockObject(BLACK_BRUSH));
    SetForegroundWindow(wnd);
    LPDIRECTDRAW dd;
    if (FAILED(CHECK("DirectDrawCreate", DirectDrawCreate(NULL, &dd, NULL))))
        return;
    CHECK("SetCooperativeLevel EXCLUSIVE|FULLSCREEN",
          IDirectDraw_SetCooperativeLevel(dd, wnd, DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN | DDSCL_ALLOWREBOOT));
    if (FAILED(CHECK("SetDisplayMode", IDirectDraw_SetDisplayMode(dd, w, h, 8))))
        return;
    DDSURFACEDESC d;
    memset(&d, 0, sizeof d);
    d.dwSize = sizeof d;
    CHECK("GetDisplayMode", IDirectDraw_GetDisplayMode(dd, &d));
    logf("display mode reported %dx%dx%d; real screen %dx%d", (int)d.dwWidth, (int)d.dwHeight,
         (int)d.ddpfPixelFormat.dwRGBBitCount, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    memset(&d, 0, sizeof d);
    d.dwSize = sizeof d;
    d.dwFlags = DDSD_CAPS | DDSD_BACKBUFFERCOUNT;
    d.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE | DDSCAPS_FLIP | DDSCAPS_COMPLEX;
    d.dwBackBufferCount = 1;
    LPDIRECTDRAWSURFACE prim, back, sprite;
    if (FAILED(CHECK("CreateSurface flip chain", IDirectDraw_CreateSurface(dd, &d, &prim, NULL))))
        return;
    DDSCAPS caps = { DDSCAPS_BACKBUFFER };
    CHECK("GetAttachedSurface BACKBUFFER", IDirectDrawSurface_GetAttachedSurface(prim, &caps, &back));
    LPDIRECTDRAWSURFACE3 s3;
    if (SUCCEEDED(CHECK("QI IDirectDrawSurface3", IDirectDrawSurface_QueryInterface(back, &my_IID_IDirectDrawSurface3,
                                                                                     (void **)&s3))))
        IDirectDrawSurface3_Release(s3);
    PALETTEENTRY pe[256];
    for (int i = 0; i < 128; i++) {
        /* a colour wheel in 0..127, rotated every frame */
        int ph = i * 6 * 256 / 128, seg = ph >> 8, f = ph & 255;
        int r = 0, g = 0, b = 0;
        switch (seg) {
        case 0: r = 255, g = f; break;
        case 1: r = 255 - f, g = 255; break;
        case 2: g = 255, b = f; break;
        case 3: g = 255 - f, b = 255; break;
        case 4: r = f, b = 255; break;
        default: r = 255, b = 255 - f; break;
        }
        pe[i].peRed = r, pe[i].peGreen = g, pe[i].peBlue = b, pe[i].peFlags = 0;
    }
    for (int i = 128; i < 256; i++) {
        int v = (i - 128) * 2;
        pe[i].peRed = pe[i].peGreen = pe[i].peBlue = v;
        pe[i].peFlags = 0;
    }
    pe[255].peRed = pe[255].peGreen = pe[255].peBlue = 255;
    LPDIRECTDRAWPALETTE pal;
    CHECK("CreatePalette", IDirectDraw_CreatePalette(dd, DDPCAPS_8BIT | DDPCAPS_ALLOW256, pe, &pal, NULL));
    CHECK("SetPalette", IDirectDrawSurface_SetPalette(prim, pal));
    memset(&d, 0, sizeof d);
    d.dwSize = sizeof d;
    d.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
    d.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN;
    d.dwWidth = d.dwHeight = 48;
    CHECK("CreateSurface sprite", IDirectDraw_CreateSurface(dd, &d, &sprite, NULL));
    DDCOLORKEY ck = { 0, 0 };
    CHECK("SetColorKey", IDirectDrawSurface_SetColorKey(sprite, DDCKEY_SRCBLT, &ck));
    draw_sprite(sprite, 48, 255, 140);
    DWORD start = GetTickCount(), frames = 0;
    int sx = 10, sy = 10, vx = 4, vy = 3;
    int scale = w >= 640 ? 1 : 0;
    while (pump() && GetTickCount() - start < 60000) {
        /* concentric rings of the animated colours */
        memset(&d, 0, sizeof d);
        d.dwSize = sizeof d;
        if (SUCCEEDED(IDirectDrawSurface_Lock(back, NULL, &d, DDLOCK_WAIT | DDLOCK_WRITEONLY, NULL))) {
            BYTE *p = d.lpSurface;
            if (!frames)
                logf("back buffer pitch %d", (int)d.lPitch);
            for (int y = 0; y < h; y++) {
                int dy = y - h / 2;
                for (int x = 0; x < w; x++) {
                    int dx = x - w / 2;
                    int q = (dx * dx + dy * dy) >> (6 - scale);
                    p[y * d.lPitch + x] = (BYTE)(q & 127);
                }
            }
            IDirectDrawSurface_Unlock(back, NULL);
        }
        /* a grey band from the static half of the palette */
        DDBLTFX fx;
        memset(&fx, 0, sizeof fx);
        fx.dwSize = sizeof fx;
        fx.dwFillColor = 160;
        RECT band = { 0, h - h / 8, w, h };
        IDirectDrawSurface_Blt(back, &band, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
        IDirectDrawSurface_BltFast(back, sx, sy, sprite, NULL, DDBLTFAST_SRCCOLORKEY | DDBLTFAST_WAIT);
        /* a stretched and mirrored copy of the sprite */
        RECT big = { w - 120, 10, w - 24, 106 };
        fx.dwDDFX = DDBLTFX_MIRRORLEFTRIGHT;
        IDirectDrawSurface_Blt(back, &big, sprite, NULL, DDBLT_KEYSRC | DDBLT_DDFX | DDBLT_WAIT, &fx);
        HDC dc;
        if (SUCCEEDED(IDirectDrawSurface_GetDC(back, &dc))) {
            char t[64];
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(255, 255, 255));
            int n = wsprintfA(t, "%dx%dx8 flip %u", w, h, (unsigned)frames);
            TextOutA(dc, 8, h - h / 8 + 4, t, n);
            IDirectDrawSurface_ReleaseDC(back, dc);
        }
        sx += vx;
        sy += vy;
        if (sx < 0 || sx > w - 48) {
            vx = -vx;
            sx += 2 * vx;
        }
        if (sy < 0 || sy > h - h / 8 - 48) {
            vy = -vy;
            sy += 2 * vy;
        }
        HRESULT hr = IDirectDrawSurface_Flip(prim, NULL, DDFLIP_WAIT);
        if (!frames)
            CHECK("Flip", hr);
        if (hr == DDERR_SURFACELOST) {
            /* switched away: wait until the surfaces can be restored */
            static int lost_logged;
            if (!lost_logged++)
                logf("primary lost (application switched away)");
            if (SUCCEEDED(IDirectDrawSurface_Restore(prim))) {
                logf("primary restored, flip %u", (unsigned)frames);
                lost_logged = 0;
            } else
                Sleep(50);
        }
        if (switch_away && frames == 120) {
            STARTUPINFOA si;
            PROCESS_INFORMATION pi;
            memset(&si, 0, sizeof si);
            si.cb = sizeof si;
            char line[] = "C:\\INFINITY\\SYSTEM\\DDTEST.EXE helper";
            logf("starting a second application that takes the foreground");
            CreateProcessA(NULL, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
        }
        /* palette animation: rotate the wheel */
        PALETTEENTRY first = pe[0];
        memmove(pe, pe + 1, 127 * sizeof pe[0]);
        pe[127] = first;
        hr = IDirectDrawPalette_SetEntries(pal, 0, 0, 128, pe);
        if (!frames)
            CHECK("SetEntries", hr);
        frames++;
        if (frames == 60)
            logf("60 flips in %u ms", (unsigned)(GetTickCount() - start));
    }
}

/* ------------------------------------------------------------------ (c) WinG */
typedef struct {
    WORD ver, n;
    PALETTEENTRY e[256];
} LOGPAL256;

HDC WINAPI WinGCreateDC(void);
BOOL WINAPI WinGRecommendDIBFormat(BITMAPINFO *);
HBITMAP WINAPI WinGCreateBitmap(HDC, const BITMAPINFO *, void **);
void *WINAPI WinGGetDIBPointer(HBITMAP, BITMAPINFO *);
UINT WINAPI WinGSetDIBColorTable(HDC, UINT, UINT, const RGBQUAD *);
UINT WINAPI WinGGetDIBColorTable(HDC, UINT, UINT, RGBQUAD *);
HPALETTE WINAPI WinGCreateHalftonePalette(void);
HBRUSH WINAPI WinGCreateHalftoneBrush(HDC, COLORREF, int);
BOOL WINAPI WinGBitBlt(HDC, int, int, int, int, HDC, int, int);
BOOL WINAPI WinGStretchBlt(HDC, int, int, int, int, HDC, int, int, int, int);

static void test_wing(void)
{
    HWND wnd = make_window("WinGTest", "WinG test", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 40, 40, 700, 460, quiet_proc,
                           (HBRUSH)GetStockObject(GRAY_BRUSH));
    HWND over = make_window("DDOver", "", WS_POPUP | WS_BORDER | WS_VISIBLE, WS_EX_TOPMOST, 520, 320, 260, 120,
                            overlap_proc, NULL);
    UpdateWindow(over);
    SetForegroundWindow(wnd);
    struct {
        BITMAPINFOHEADER h;
        RGBQUAD c[256];
    } bi;
    memset(&bi, 0, sizeof bi);
    BOOL rec = WinGRecommendDIBFormat((BITMAPINFO *)&bi);
    logf("WinGRecommendDIBFormat %d: %dx%d %d bpp", rec, (int)bi.h.biWidth, (int)bi.h.biHeight, bi.h.biBitCount);
    HPALETTE hp = WinGCreateHalftonePalette();
    PALETTEENTRY pe[256];
    int np = GetPaletteEntries(hp, 0, 256, pe);
    logf("halftone palette %p: %d entries, entry 100 = %d,%d,%d", hp, np, pe[100].peRed, pe[100].peGreen,
         pe[100].peBlue);
    for (int i = 0; i < 256; i++) {
        bi.c[i].rgbRed = pe[i].peRed;
        bi.c[i].rgbGreen = pe[i].peGreen;
        bi.c[i].rgbBlue = pe[i].peBlue;
    }
    int W = 256, H = 192;
    bi.h.biWidth = W;
    bi.h.biHeight = bi.h.biHeight < 0 ? -H : H;
    HDC wdc = WinGCreateDC();
    void *bits = NULL;
    HBITMAP bm = WinGCreateBitmap(wdc, (BITMAPINFO *)&bi, &bits);
    logf("WinGCreateBitmap %p bits %p", bm, bits);
    if (!bm || !bits) {
        failures++;
        return;
    }
    HGDIOBJ old = SelectObject(wdc, bm);
    struct {
        BITMAPINFOHEADER h;
        RGBQUAD c[256];
    } q;
    memset(&q, 0, sizeof q);
    void *p2 = WinGGetDIBPointer(bm, (BITMAPINFO *)&q);
    logf("WinGGetDIBPointer %p (same %d), height %d", p2, p2 == bits, (int)q.h.biHeight);
    RGBQUAD ct[4];
    UINT got = WinGGetDIBColorTable(wdc, 10, 4, ct);
    logf("WinGGetDIBColorTable %u, entry 11 = %d,%d,%d", got, ct[1].rgbRed, ct[1].rgbGreen, ct[1].rgbBlue);
    /* draw straight into the bits: a colour-cube gradient with a diagonal */
    BYTE *b = bits;
    int pitch = (W + 3) & ~3;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int r = x * 6 / W, g = y * 6 / H, bl = ((x + y) / 32) % 6;
            BYTE v = 10 + r * 36 + g * 6 + bl;
            if (x == y || x == y + 1)
                v = 255;
            if (y < 16 && x < 64)
                v = 249;                /* red block: top-left marks orientation */
            b[y * pitch + x] = v;
        }
    HBRUSH hb = WinGCreateHalftoneBrush(wdc, RGB(200, 120, 40), 1);
    DWORD start = GetTickCount();
    int frame = 0;
    while (pump() && GetTickCount() - start < 60000) {
        HDC dc = GetDC(wnd);
        SelectPalette(dc, hp, FALSE);
        RealizePalette(dc);
        BOOL r1 = WinGBitBlt(dc, 10, 10, W, H, wdc, 0, 0);
        BOOL r2 = WinGStretchBlt(dc, 280, 10, W * 3 / 2, H * 3 / 2, wdc, 0, 0, W, H);
        RECT fr = { 10, 220, 266, 300 };
        FillRect(dc, &fr, hb);
        SetBkMode(dc, TRANSPARENT);
        TextOutA(dc, 10, 310, "WinGBitBlt 1:1, WinGStretchBlt 1.5x, halftone brush", 51);
        ReleaseDC(wnd, dc);
        if (!frame)
            logf("WinGBitBlt %d WinGStretchBlt %d", r1, r2);
        frame++;
        /* scroll the image a little each frame: the diagonal moves */
        for (int y = 0; y < H; y++) {
            BYTE t = b[y * pitch + W - 1];
            memmove(b + y * pitch + 65, b + y * pitch + 64, W - 65);
            b[y * pitch + 64] = t;
        }
        Sleep(30);
    }
    SelectObject(wdc, old);
}

/* ------------------------------------------------------------------ (d) DirectInput */
/* the application's own copy of the SDK keyboard format (the SDK links it statically) */
static DIOBJECTDATAFORMAT kbd_objs[256];
static DIDATAFORMAT kbd_fmt = { sizeof(DIDATAFORMAT), sizeof(DIOBJECTDATAFORMAT), DIDF_RELAXIS, 256, 256, kbd_objs };
static DIOBJECTDATAFORMAT mouse_objs[7] = {
    { &my_GUID_XAxis, 0, DIDFT_AXIS | DIDFT_ANYINSTANCE, 0 },
    { &my_GUID_YAxis, 4, DIDFT_AXIS | DIDFT_ANYINSTANCE, 0 },
    { &my_GUID_ZAxis, 8, DIDFT_AXIS | DIDFT_ANYINSTANCE | DIDFT_OPTIONAL, 0 },
    { NULL, 12, DIDFT_BUTTON | DIDFT_ANYINSTANCE, 0 },
    { NULL, 13, DIDFT_BUTTON | DIDFT_ANYINSTANCE, 0 },
    { NULL, 14, DIDFT_BUTTON | DIDFT_ANYINSTANCE | DIDFT_OPTIONAL, 0 },
    { NULL, 15, DIDFT_BUTTON | DIDFT_ANYINSTANCE | DIDFT_OPTIONAL, 0 },
};
static DIDATAFORMAT mouse_fmt = { sizeof(DIDATAFORMAT), sizeof(DIOBJECTDATAFORMAT), DIDF_RELAXIS, 16, 7, mouse_objs };

static char key_line[256] = "keys held: (none)";
static char event_line[256] = "events: (none)";
static char mouse_line[128] = "mouse: -";

static LRESULT CALLBACK keys_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        FillRect(dc, &r, (HBRUSH)GetStockObject(WHITE_BRUSH));
        TextOutA(dc, 10, 10, "DirectInput keyboard test", 25);
        TextOutA(dc, 10, 40, key_line, lstrlenA(key_line));
        TextOutA(dc, 10, 70, event_line, lstrlenA(event_line));
        TextOutA(dc, 10, 100, mouse_line, lstrlenA(mouse_line));
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, m, wp, lp);
}

static BOOL CALLBACK dev_cb(LPCDIDEVICEINSTANCEA d, LPVOID ctx)
{
    logf("device: %s type %08x", d->tszInstanceName, (unsigned)d->dwDevType);
    return DIENUM_CONTINUE;
}

static const char *dik_label(int k, char *buf)
{
    static const char *row1 = "1234567890", *rowq = "QWERTYUIOP", *rowa = "ASDFGHJKL", *rowz = "ZXCVBNM";
    if (k >= 2 && k <= 11) { buf[0] = row1[k - 2]; buf[1] = 0; }
    else if (k >= 0x10 && k <= 0x19) { buf[0] = rowq[k - 0x10]; buf[1] = 0; }
    else if (k >= 0x1E && k <= 0x26) { buf[0] = rowa[k - 0x1E]; buf[1] = 0; }
    else if (k >= 0x2C && k <= 0x32) { buf[0] = rowz[k - 0x2C]; buf[1] = 0; }
    else if (k == 0x39) lstrcpyA(buf, "SPACE");
    else if (k == 0x1C) lstrcpyA(buf, "ENTER");
    else if (k == 0x2A) lstrcpyA(buf, "LSHIFT");
    else if (k == 0x1D) lstrcpyA(buf, "LCTRL");
    else if (k == 0xC8) lstrcpyA(buf, "UP");
    else if (k == 0xD0) lstrcpyA(buf, "DOWN");
    else if (k == 0xCB) lstrcpyA(buf, "LEFT");
    else if (k == 0xCD) lstrcpyA(buf, "RIGHT");
    else if (k == 0x01) lstrcpyA(buf, "ESC");
    else wsprintfA(buf, "DIK_%02X", k);
    return buf;
}

static void test_keys(void)
{
    for (int i = 0; i < 256; i++) {
        kbd_objs[i].pguid = &my_GUID_Key;
        kbd_objs[i].dwOfs = i;
        kbd_objs[i].dwType = DIDFT_BUTTON | DIDFT_OPTIONAL | DIDFT_MAKEINSTANCE(i);
        kbd_objs[i].dwFlags = 0;
    }
    HWND wnd = make_window("DITest", "DirectInput test", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 80, 80, 520, 200,
                           keys_proc, NULL);
    SetForegroundWindow(wnd);
    UpdateWindow(wnd);
    LPDIRECTINPUTA di;
    if (FAILED(CHECK("DirectInputCreateA", DirectInputCreateA(GetModuleHandleA(NULL), 0x0500, &di, NULL))))
        return;
    CHECK("EnumDevices", IDirectInput_EnumDevices(di, 0, dev_cb, NULL, DIEDFL_ATTACHEDONLY));
    LPDIRECTINPUTDEVICEA kb, ms;
    CHECK("CreateDevice keyboard", IDirectInput_CreateDevice(di, &my_GUID_SysKeyboard, &kb, NULL));
    CHECK("CreateDevice mouse", IDirectInput_CreateDevice(di, &my_GUID_SysMouse, &ms, NULL));
    DIDEVCAPS caps;
    caps.dwSize = sizeof caps;
    CHECK("GetCapabilities", IDirectInputDevice_GetCapabilities(kb, &caps));
    logf("keyboard: type %08x buttons %u", (unsigned)caps.dwDevType, (unsigned)caps.dwButtons);
    CHECK("SetDataFormat keyboard", IDirectInputDevice_SetDataFormat(kb, &kbd_fmt));
    CHECK("SetDataFormat mouse", IDirectInputDevice_SetDataFormat(ms, &mouse_fmt));
    CHECK("SetCooperativeLevel keyboard",
          IDirectInputDevice_SetCooperativeLevel(kb, wnd, DISCL_NONEXCLUSIVE | DISCL_FOREGROUND));
    CHECK("SetCooperativeLevel mouse",
          IDirectInputDevice_SetCooperativeLevel(ms, wnd, DISCL_NONEXCLUSIVE | DISCL_FOREGROUND));
    DIPROPDWORD pd;
    pd.diph.dwSize = sizeof pd;
    pd.diph.dwHeaderSize = sizeof pd.diph;
    pd.diph.dwObj = 0;
    pd.diph.dwHow = DIPH_DEVICE;
    pd.dwData = 64;
    CHECK("SetProperty BUFFERSIZE", IDirectInputDevice_SetProperty(kb, DIPROP_BUFFERSIZE, &pd.diph));
    CHECK("SetProperty BUFFERSIZE mouse", IDirectInputDevice_SetProperty(ms, DIPROP_BUFFERSIZE, &pd.diph));
    HANDLE ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    CHECK("SetEventNotification", IDirectInputDevice_SetEventNotification(kb, ev));
    HRESULT hr;
    for (int tries = 0; tries < 50; tries++) {
        hr = IDirectInputDevice_Acquire(kb);
        if (SUCCEEDED(hr))
            break;
        SetForegroundWindow(wnd);
        pump();
        Sleep(100);
    }
    CHECK("Acquire keyboard", hr);
    CHECK("Acquire mouse", IDirectInputDevice_Acquire(ms));
    DWORD start = GetTickCount(), last_log = 0;
    int total_events = 0;
    char held_prev[256] = "";
    while (pump() && GetTickCount() - start < 60000) {
        WaitForSingleObject(ev, 20);
        BYTE st[256];
        hr = IDirectInputDevice_GetDeviceState(kb, sizeof st, st);
        if (hr == DIERR_INPUTLOST || hr == DIERR_NOTACQUIRED) {
            IDirectInputDevice_Acquire(kb);
            continue;
        }
        char held[256] = "keys held:";
        int nh = 0;
        for (int k = 0; k < 256; k++)
            if (st[k] & 0x80) {
                char n[16];
                lstrcatA(held, " ");
                lstrcatA(held, dik_label(k, n));
                nh++;
            }
        if (!nh)
            lstrcatA(held, " (none)");
        if (lstrcmpA(held, held_prev)) {
            lstrcpyA(held_prev, held);
            logf("%s", held);
            if (nh)
                lstrcpyA(key_line, held);
            InvalidateRect(wnd, NULL, FALSE);
        }
        DIDEVICEOBJECTDATA od[16];
        DWORD n = 16;
        hr = IDirectInputDevice_GetDeviceData(kb, sizeof od[0], od, &n, 0);
        if (SUCCEEDED(hr) && n) {
            char t[256] = "events:";
            for (DWORD i = 0; i < n; i++) {
                char nm[16], one[40];
                wsprintfA(one, " %s%s", dik_label(od[i].dwOfs, nm), (od[i].dwData & 0x80) ? "v" : "^");
                if (lstrlenA(t) + lstrlenA(one) < 200)
                    lstrcatA(t, one);
                logf("event ofs %02x data %02x time %u seq %u", (unsigned)od[i].dwOfs, (unsigned)od[i].dwData,
                     (unsigned)od[i].dwTimeStamp, (unsigned)od[i].dwSequence);
            }
            total_events += n;
            lstrcpyA(event_line, t);
            InvalidateRect(wnd, NULL, FALSE);
        }
        DIMOUSESTATE mst;
        if (SUCCEEDED(IDirectInputDevice_GetDeviceState(ms, sizeof mst, &mst)) && (mst.lX || mst.lY || mst.rgbButtons[0])) {
            wsprintfA(mouse_line, "mouse: dx %d dy %d buttons %d%d%d", (int)mst.lX, (int)mst.lY, mst.rgbButtons[0] >> 7,
                      mst.rgbButtons[1] >> 7, mst.rgbButtons[2] >> 7);
            logf("%s", mouse_line);
            InvalidateRect(wnd, NULL, FALSE);
        }
        if (GetTickCount() - last_log > 5000) {
            last_log = GetTickCount();
            logf("%d keyboard events so far", total_events);
        }
    }
}

/* a second application: takes the foreground for a while, then hands it back */
static void helper(void)
{
    HWND game = FindWindowA("DDFull", NULL);
    HWND w = make_window("DDHelper", "Another application", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 120, 120, 400, 200,
                         overlap_proc, NULL);
    lstrcpyA(overlap_text, "ANOTHER APPLICATION IN FRONT");
    SetForegroundWindow(w);
    UpdateWindow(w);
    logf("helper: in front (screen %dx%d), game window %p iconic %d", GetSystemMetrics(SM_CXSCREEN),
         GetSystemMetrics(SM_CYSCREEN), game, game ? IsIconic(game) : -1);
    DWORD start = GetTickCount();
    while (pump() && GetTickCount() - start < 6000)
        Sleep(20);
    logf("helper: game iconic %d; handing the foreground back", game ? IsIconic(game) : -1);
    if (game) {
        ShowWindow(game, SW_RESTORE);
        SetForegroundWindow(game);
    }
    DestroyWindow(w);
}

static BOOL cfg(const char *name)
{
    char p[MAX_PATH];
    wsprintfA(p, "C:\\INFINITY\\%s", name);
    return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    char mode[16] = "";
    lstrcpynA(mode, cmd ? cmd : "", sizeof mode);
    if (!mode[0]) {
        /* started by the kernel as an opt-in test (C:\INFINITY\DDTEST.CFG): the
         * window system may not be up yet when there is no shell */
        InfUserStartSystem(NULL);
        if (cfg("DDWIN.CFG"))
            lstrcpyA(mode, "win");
        else if (cfg("DDFULL.CFG"))
            lstrcpyA(mode, "full");
        else if (cfg("DDSWITCH.CFG"))
            lstrcpyA(mode, "switch");
        else if (cfg("DDLOW.CFG"))
            lstrcpyA(mode, "low");
        else if (cfg("DDWING.CFG"))
            lstrcpyA(mode, "wing");
        else if (cfg("DDKEYS.CFG"))
            lstrcpyA(mode, "keys");
        else
            lstrcpyA(mode, "win");
    }
    logf("mode %s", mode);
    if (!lstrcmpiA(mode, "win"))
        test_windowed();
    else if (!lstrcmpiA(mode, "full"))
        test_fullscreen(640, 480, FALSE);
    else if (!lstrcmpiA(mode, "switch"))
        test_fullscreen(640, 480, TRUE);
    else if (!lstrcmpiA(mode, "low"))
        test_fullscreen(320, 200, FALSE);
    else if (!lstrcmpiA(mode, "helper"))
        helper();
    else if (!lstrcmpiA(mode, "wing"))
        test_wing();
    else if (!lstrcmpiA(mode, "keys"))
        test_keys();
    logf("done, %d failures", failures);
    return failures;
}
