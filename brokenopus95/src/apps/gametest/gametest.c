/* Game-paths test: the things a mid-90s Windows game leans on, each checked
 * against what the machine actually does (the screen read back pixel by
 * pixel, the sound recorded by QEMU, clocks compared with each other).
 *
 *   timers   timeGetTime / QueryPerformanceCounter / GetTickCount monotonic
 *            and in agreement, Sleep(1) granularity, timeSetEvent periodic
 *            callbacks at 1, 5 and 10 ms without drift, one-shot accuracy
 *   registry high scores in HKEY_CURRENT_USER (strings, DWORDs, a binary
 *            checksum), enumeration, reopening, and a private .INI file
 *   input    keybd_event -> GetAsyncKeyState (the pressed-since bit too),
 *            WM_KEYDOWN scan codes, left/right Shift, extended arrows,
 *            DirectInput keyboard state and buffered data
 *   menu     a Game / Options / Help menu bar driven from the keyboard (Alt,
 *            mnemonics, accelerators), check marks, grayed items, and
 *            WinHelp with no help viewer installed
 *   gdi      a windowed game on the true-colour desktop: 8 bpp DIB sections
 *            and packed DIBs through BitBlt, StretchBlt, StretchDIBits and
 *            SetDIBitsToDevice (DIB_RGB_COLORS and DIB_PAL_COLORS),
 *            SetDIBColorTable, with an overlapping window it must not touch
 *   pal8     ChangeDisplaySettings to 640x480x8 and back: a palette device
 *            (20 static colours, SetSystemPaletteUse, identity palettes,
 *            RealizePalette, WM_PALETTECHANGED / WM_QUERYNEWPALETTE),
 *            AnimatePalette on PC_RESERVED entries seen on the screen, and
 *            the other windows intact afterwards
 *   ddfull   DirectDraw exclusive 640x480x8: flip chain, palette animation,
 *            the real screen read back, Alt+Tab away (surfaces lost, the
 *            desktop back and intact) and back (Restore), then the desktop
 *            mode restored with every other window as it was
 *   sound    a Format 1 MIDI file played through midiOutShortMsg (a game's
 *            own sequencer on a 1 ms multimedia timer), midiStream and the
 *            MCI sequencer (with Pinball-style notify-and-replay looping),
 *            and waveOut streaming mixed with two DirectSound buffers; each
 *            audible step is marked with its output frame for gamecheck.py
 *
 * Run by the kernel when C:\INFINITY\GAMETEST.CFG exists; the file may list
 * the phases to run. Results: "gametest: ..." lines in the debug log,
 * "gametest: finished, N of M checks failed". */
#include <windows.h>
#include <mmsystem.h>
#include <dsound.h>
#include <ddraw.h>
#define DIRECTINPUT_VERSION 0x0500
#include <dinput.h>
#include "sys.h"
#include "dispinfo.h"

BOOL WINAPI InfUserStartSystem(HWND shell);
BOOL WINAPI InfUserSystemReady(void);
int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);

/* ------------------------------------------------------------------ logging and checks */
static int checks, failures;

static void logf(const char *fmt, ...)
{
    char b[400];
    va_list ap;
    va_start(ap, fmt);
    lstrcpyA(b, "gametest: ");
    rtl_vsnprintf(b + 10, sizeof b - 10, fmt, ap);
    va_end(ap);
    OutputDebugStringA(b);
}

static BOOL check(const char *what, BOOL ok)
{
    checks++;
    if (!ok)
        failures++;
    logf("%-58s %s", what, ok ? "ok" : "FAILED");
    return ok;
}

static BOOL checkf(BOOL ok, const char *fmt, ...)
{
    char b[300];
    va_list ap;
    va_start(ap, fmt);
    rtl_vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    return check(b, ok);
}

/* the output frame being heard now, for gamecheck.py */
static void mark(const char *what)
{
    u32 info[6] = { 0 };
    SYSCALL(SYS_SOUND_INFO, (u32)info, 6);
    logf("%s at frame %u (t=%u ms)", what, info[4], timeGetTime());
}

static u32 underruns(void)
{
    u32 info[6] = { 0 };
    SYSCALL(SYS_SOUND_INFO, (u32)info, 6);
    return info[5];
}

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
    static const char *const all[] = { "timers", "registry", "input", "menu", "gdi", "pal8", "ddfull", "sound" };
    BOOL any = FALSE;
    for (unsigned i = 0; i < sizeof all / sizeof *all; i++)
        if (has_word(all[i]))
            any = TRUE;
    return !any || has_word(name);
}

static double dabs(double v) { return v < 0 ? -v : v; }

/* Milliseconds of [from, to] (qpc_ms) the host stopped the whole machine
 * for: the kernel's timer interrupt came late while the CPU was halted, or
 * running user code with interrupts on, so the guest could not have done
 * anything about it (SYS_TIMER_STALLS). A timing check takes this off what
 * it measured and judges the rest, the system's own lateness, against its
 * limit unchanged; whatever the kernel cannot clear itself of stays in. */
static double host_ms_total;
static double host_stall_ms(double from, double to)
{
    struct inf_stalls q;
    memset(&q, 0, sizeof q);
    q.size = sizeof q;
    if (to <= from)
        return 0;
    long long f = (long long)(from * 1000.0), t = (long long)(to * 1000.0) + 1;
    q.from_lo = (unsigned)f;
    q.from_hi = (unsigned)(f >> 32);
    q.to_lo = (unsigned)t;
    q.to_hi = (unsigned)(t >> 32);
    if (SYSCALL(SYS_TIMER_STALLS, (u32)&q) != 0)
        return 0;
    return q.host_us / 1000.0;
}

/* the system's own share of a duration that ran from `from` for `took` ms */
static double guest_ms(double from, double took)
{
    double h = host_stall_ms(from, from + took);
    host_ms_total += h;
    return took - h;
}

static double qpc_ms(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart)
        QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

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

/* ------------------------------------------------------------------ the screen */
static struct dispinfo *disp;

/* what the monitor shows: the compositor's 32 bpp shadow framebuffer */
static DWORD shadow_px(int x, int y)
{
    if (!disp || x < 0 || y < 0 || x >= (int)disp->width || y >= (int)disp->height)
        return 0xFFFFFFFF;
    return ((volatile DWORD *)SHADOW_VA)[y * disp->stride + x] & 0xFFFFFF;
}

/* the screen through GDI: a screen DC blitted into a 32 bpp DIB section */
static DWORD *snap;
static int snap_w, snap_h;
static HDC snap_dc;
static HBITMAP snap_bmp;

static void snapshot(void)
{
    int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    if (w != snap_w || h != snap_h) {
        if (snap_dc) {
            DeleteDC(snap_dc);
            DeleteObject(snap_bmp);
        }
        BITMAPINFO bi;
        memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        snap_bmp = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, (void **)&snap, NULL, 0);
        snap_dc = CreateCompatibleDC(NULL);
        SelectObject(snap_dc, snap_bmp);
        snap_w = w;
        snap_h = h;
    }
    HDC s = GetDC(NULL);
    BitBlt(snap_dc, 0, 0, w, h, s, 0, 0, SRCCOPY);
    ReleaseDC(NULL, s);
    GdiFlush();
}

static DWORD snap_px(int x, int y)
{
    if (x < 0 || y < 0 || x >= snap_w || y >= snap_h)
        return 0xFFFFFFFF;
    return snap[y * snap_w + x] & 0xFFFFFF;
}

static DWORD rgb_px(COLORREF c) { return (GetRValue(c) << 16) | (GetGValue(c) << 8) | GetBValue(c); }
static DWORD pe_px(const PALETTEENTRY *e) { return (e->peRed << 16) | (e->peGreen << 8) | e->peBlue; }

static HWND make_window(const char *cls, const char *title, DWORD style, DWORD ex, int x, int y, int w, int h,
                        WNDPROC proc, HBRUSH bg, HMENU menu)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = bg;
    wc.lpszClassName = cls;
    RegisterClassA(&wc);
    return CreateWindowExA(ex, cls, title, style, x, y, w, h, NULL, menu, wc.hInstance, NULL);
}

/* a plain window filled with one colour: the bystander other windows must not disturb */
static BOOL helper_mode;        /* this process only shows a bystander window for another GAMETEST */
static LRESULT CALLBACK plain_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        HBRUSH b = CreateSolidBrush((COLORREF)GetWindowLongA(h, GWL_USERDATA));
        FillRect(dc, &r, b);
        DeleteObject(b);
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_ERASEBKGND)
        return 1;
    if (m == WM_DESTROY && helper_mode)
        PostQuitMessage(0);
    return DefWindowProcA(h, m, wp, lp);
}

static HWND make_plain(const char *title, COLORREF fill, DWORD ex, int x, int y, int w, int h)
{
    static BOOL reg;
    if (!reg) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = plain_proc;
        wc.hInstance = GetModuleHandleA(NULL);
        wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
        wc.lpszClassName = "GTPlain";
        RegisterClassA(&wc);
        reg = TRUE;
    }
    HWND hw = CreateWindowExA(ex, "GTPlain", title, WS_OVERLAPPED | WS_CAPTION | WS_VISIBLE, x, y, w, h, NULL, NULL,
                              GetModuleHandleA(NULL), NULL);
    SetWindowLongA(hw, GWL_USERDATA, fill);
    InvalidateRect(hw, NULL, TRUE);
    UpdateWindow(hw);
    return hw;
}

/* how many client pixels of a plain window do not show its colour (screen via GDI) */
static int plain_bad(HWND h, BOOL use_shadow)
{
    RECT r;
    GetClientRect(h, &r);
    POINT o = { 0, 0 };
    ClientToScreen(h, &o);
    DWORD want = rgb_px((COLORREF)GetWindowLongA(h, GWL_USERDATA));
    if (!use_shadow)
        snapshot();
    int bad = 0;
    for (int y = 0; y < r.bottom; y += 3)
        for (int x = 0; x < r.right; x += 3) {
            DWORD p = use_shadow ? shadow_px(o.x + x, o.y + y) : snap_px(o.x + x, o.y + y);
            if (p != want)
                bad++;
        }
    return bad;
}

/* ================================================================== timers */
static volatile LONG tick_n[3];
static double tick_first[3], tick_last[3], tick_worst_late[3], tick_worst_ok[3];
static UINT tick_period[3];
static double tick_t0[3];
/* callbacks over 4 ms late, judged afterwards against the host's stalls */
#define NLATE 2048                      /* a callback a millisecond for the 2 s */
static double late_due[3][NLATE], late_at[3][NLATE];
static int late_n[3];

static void CALLBACK tick_cb(UINT id, UINT msg, DWORD_PTR user, DWORD_PTR a, DWORD_PTR b)
{
    int k = (int)user;
    double now = qpc_ms();
    LONG n = InterlockedIncrement(&tick_n[k]);
    if (n == 1)
        tick_first[k] = now;
    tick_last[k] = now;
    /* lateness against the fixed schedule t0 + n * period */
    double due = tick_t0[k] + (double)n * tick_period[k];
    double late = now - due;
    if (late > tick_worst_late[k])
        tick_worst_late[k] = late;
    if (late <= 4.0 && late > tick_worst_ok[k])
        tick_worst_ok[k] = late;
    if (late > 4.0 && late_n[k] < NLATE) {
        late_due[k][late_n[k]] = due;
        late_at[k][late_n[k]] = now;
        late_n[k]++;
    }
}

/* the worst lateness of timer k with the host's stalls taken off */
static double tick_guest_late(int k, double *host)
{
    double worst = tick_worst_ok[k];
    *host = 0;
    for (int i = 0; i < late_n[k]; i++) {
        double h = host_stall_ms(late_due[k][i], late_at[k][i]);
        double g = late_at[k][i] - late_due[k][i] - h;
        if (h > *host)
            *host = h;
        if (g > worst)
            worst = g;
    }
    if (late_n[k] == NLATE)
        worst = tick_worst_late[k];     /* not all of them were kept: no excuse */
    return worst;
}

static void test_timers(void)
{
    logf("--- timers");
    /* monotonic clocks */
    DWORD t0 = timeGetTime(), g0 = GetTickCount(), prev_t = t0, prev_g = g0;
    LARGE_INTEGER q0, qprev, q;
    QueryPerformanceCounter(&q0);
    qprev = q0;
    BOOL mono = TRUE, qmono = TRUE;
    int reads = 0;
    while (timeGetTime() - t0 < 300) {
        DWORD t = timeGetTime(), g = GetTickCount();
        QueryPerformanceCounter(&q);
        if ((LONG)(t - prev_t) < 0 || (LONG)(g - prev_g) < 0)
            mono = FALSE;
        if (q.QuadPart < qprev.QuadPart)
            qmono = FALSE;
        prev_t = t;
        prev_g = g;
        qprev = q;
        reads++;
    }
    checkf(mono, "timeGetTime/GetTickCount monotonic over %d reads", reads);
    check("QueryPerformanceCounter monotonic", qmono);
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    checkf(f.QuadPart >= 1000000, "QueryPerformanceFrequency %u kHz", (unsigned)(f.QuadPart / 1000));
    /* games read the counter every frame, several times: it has to be cheap */
    double k0 = qpc_ms();
    for (int i = 0; i < 10000; i++)
        QueryPerformanceCounter(&q);
    double cq = qpc_ms() - k0;
    k0 = qpc_ms();
    for (int i = 0; i < 10000; i++)
        timeGetTime();
    double ct = qpc_ms() - k0;
    checkf(cq < 100 && ct < 100, "10000 QueryPerformanceCounter calls take %d ms, timeGetTime %d ms", (int)cq, (int)ct);
    /* the clocks agree over two seconds */
    /* the three clocks read together: again if the host stopped the
     * machine between the reads (the millisecond clock moves on the timer
     * interrupt, which a stall holds back) */
    double a0, a1;
    DWORD b0, c0, b1, c1;
    for (int i = 0; i < 5; i++) {
        a0 = qpc_ms();
        b0 = timeGetTime();
        c0 = GetTickCount();
        if (qpc_ms() - a0 < 0.5)
            break;
    }
    Sleep(2000);
    for (int i = 0; i < 5; i++) {
        a1 = qpc_ms();
        b1 = timeGetTime();
        c1 = GetTickCount();
        if (qpc_ms() - a1 < 0.5)
            break;
    }
    double qd = a1 - a0, qg = guest_ms(a0, qd);
    logf("2 s sleep: QPC %d.%03d ms (%d ms of it the host's), timeGetTime %u ms, GetTickCount %u ms", (int)qd,
         (int)((qd - (int)qd) * 1000), (int)(qd - qg), b1 - b0, c1 - c0);
    checkf(qd >= 1998 && qg <= 2030, "Sleep(2000) lasts 2 s by QPC (%d ms)", (int)qd);
    checkf(dabs(qd - (double)(b1 - b0)) <= 4.0, "QPC and timeGetTime agree within 4 ms over 2 s");
    checkf((c1 - c0) + 2 >= (b1 - b0) && (c1 - c0) <= (b1 - b0) + 2, "GetTickCount follows timeGetTime");

    /* Sleep granularity */
    timeBeginPeriod(1);
    double worst = 0, sum = 0, hsum = 0;
    for (int i = 0; i < 100; i++) {
        double s0 = qpc_ms();
        Sleep(1);
        double d = qpc_ms() - s0;
        double g = d > 2.5 ? guest_ms(s0, d) : d;
        hsum += d - g;
        sum += g;
        if (g > worst)
            worst = g;
    }
    logf("Sleep(1): mean %d us, worst %d us (host stalls taken off: %d us)", (int)(sum * 10), (int)(worst * 1000),
         (int)(hsum * 1000));
    checkf(sum / 100 >= 0.9 && sum / 100 <= 2.2, "Sleep(1) averages 1-2 ms");
    check("Sleep(1) never takes over 6 ms", worst < 6.0);
    double s0 = qpc_ms();
    for (int i = 0; i < 1000; i++)
        Sleep(0);
    double z = qpc_ms() - s0;
    checkf(guest_ms(s0, z) < 50, "1000 x Sleep(0) take %d ms", (int)z);
    s0 = qpc_ms();
    Sleep(20);
    z = qpc_ms() - s0;
    checkf(z >= 19.5 && guest_ms(s0, z) <= 23, "Sleep(20) takes 20-23 ms (%d us)", (int)(z * 1000));

    /* periodic multimedia timers: 1, 5 and 10 ms together for 2 s */
    static const UINT periods[3] = { 1, 5, 10 };
    UINT ids[3];
    for (int k = 0; k < 3; k++) {
        tick_n[k] = 0;
        tick_worst_late[k] = 0;
        tick_worst_ok[k] = 0;
        tick_period[k] = periods[k];
        late_n[k] = 0;
    }
    for (int k = 0; k < 3; k++) {
        tick_t0[k] = qpc_ms();
        ids[k] = timeSetEvent(periods[k], 0, tick_cb, k, TIME_PERIODIC | TIME_CALLBACK_FUNCTION);
    }
    Sleep(2000);
    double t_kill = qpc_ms();
    for (int k = 0; k < 3; k++)
        timeKillEvent(ids[k]);
    for (int k = 0; k < 3; k++) {
        LONG n = tick_n[k];
        double span = tick_last[k] - tick_t0[k];
        double drift = span - (double)n * periods[k];
        /* the last callback's lateness is the drift: the host's stall in it is not */
        double gdrift = drift > 2.5 ? drift - host_stall_ms(tick_last[k] - drift, tick_last[k]) : drift;
        double host;
        double glate = tick_guest_late(k, &host);
        logf("timeSetEvent %u ms: %d callbacks, last at %d ms (drift %d us), worst lateness %d us, %d us of it the "
             "system's (the host stopped the machine for up to %d us)", periods[k], (int)n, (int)span,
             (int)(drift * 1000), (int)(tick_worst_late[k] * 1000), (int)(glate * 1000), (int)(host * 1000));
        LONG expect = 2000 / periods[k];
        /* callbacks a stall of over 100 ms made the timer skip are the host's too */
        double hall = host_stall_ms(tick_t0[k], tick_last[k]);
        LONG skipped = hall >= 100 ? (LONG)(hall / periods[k]) : 0;
        /* and the ones that ran because a stall made the 2 s Sleep end late */
        LONG over = (LONG)(host_stall_ms(tick_t0[k] + 2000, t_kill) / periods[k] + 0.999);
        checkf(n >= expect - expect / 50 - 2 - skipped && n <= expect + 2 + over,
               "timeSetEvent %u ms periodic: %d of %d callbacks", periods[k], (int)n, (int)expect);
        checkf(drift > -1.5 && gdrift < 2.5, "timeSetEvent %u ms keeps its schedule (no drift)", periods[k]);
        checkf(glate < 8.0, "timeSetEvent %u ms never over 8 ms late", periods[k]);
    }
    /* stopped means stopped */
    LONG after = tick_n[0];
    Sleep(50);
    check("timeKillEvent stops the callbacks", tick_n[0] == after);
    /* one-shot */
    HANDLE ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    s0 = qpc_ms();
    timeSetEvent(25, 1, (LPTIMECALLBACK)ev, 0, TIME_ONESHOT | TIME_CALLBACK_EVENT_SET);
    WaitForSingleObject(ev, 1000);
    z = qpc_ms() - s0;
    checkf(z >= 24.5 && guest_ms(s0, z) <= 28, "25 ms one-shot fires on time (%d us)", (int)(z * 1000));
    struct inf_stalls sq;
    memset(&sq, 0, sizeof sq);
    sq.size = sizeof sq;
    SYSCALL(SYS_TIMER_STALLS, (u32)&sq);
    logf("timers: %d ms of host stalls taken off the measurements; since boot %u late ticks the host's (%u ms, the "
         "longest %u us), %u not cleared (the longest %u us)", (int)host_ms_total, sq.host_count, sq.host_ms,
         sq.host_max_us, sq.other_count, sq.other_max_us);
    CloseHandle(ev);
    timeEndPeriod(1);
}

/* ================================================================== registry */
#define HS_KEY "Software\\Infinity95 Tests\\Pinball\\SpaceCadet"

static void test_registry(void)
{
    logf("--- registry");
    static const char *names[5] = { "ZUDA", "Player 2", "AAA", "", "A very long high score name" };
    static const DWORD scores[5] = { 1234567, 999000, 500, 0, 42 };
    HKEY k;
    DWORD disp = 0;
    LONG r = RegCreateKeyExA(HKEY_CURRENT_USER, HS_KEY, 0, NULL, REG_OPTION_NON_VOLATILE, KEY_ALL_ACCESS, NULL, &k,
                             &disp);
    if (!check("RegCreateKeyEx high-score key", r == ERROR_SUCCESS))
        return;
    DWORD sum = 0;
    for (int i = 0; i < 5; i++) {
        char vn[16], sc[16];
        rtl_snprintf(vn, sizeof vn, "%d.Name", i);
        RegSetValueExA(k, vn, 0, REG_SZ, (const BYTE *)names[i], lstrlenA(names[i]) + 1);
        rtl_snprintf(vn, sizeof vn, "%d.Score", i);
        rtl_snprintf(sc, sizeof sc, "%u", scores[i]);
        RegSetValueExA(k, vn, 0, REG_SZ, (const BYTE *)sc, lstrlenA(sc) + 1);
        sum = sum * 31 + scores[i];
    }
    BYTE blob[12] = { 'V', 'e', 'r', 'i', 0, 0, 0, 0, 0xFE, 0xED, 0x00, 0x01 };
    memcpy(blob + 4, &sum, 4);
    RegSetValueExA(k, "Verification", 0, REG_BINARY, blob, sizeof blob);
    DWORD full = 1;
    RegSetValueExA(k, "FullScreen", 0, REG_DWORD, (const BYTE *)&full, 4);
    RegCloseKey(k);
    RegFlushKey(HKEY_CURRENT_USER);

    /* read everything back through a fresh handle */
    if (!check("RegOpenKeyEx again", RegOpenKeyExA(HKEY_CURRENT_USER, HS_KEY, 0, KEY_READ, &k) == ERROR_SUCCESS))
        return;
    BOOL ok = TRUE;
    for (int i = 0; i < 5; i++) {
        char vn[16], buf[64];
        DWORD type = 0, n = 0;
        rtl_snprintf(vn, sizeof vn, "%d.Name", i);
        /* size query first, as games do */
        if (RegQueryValueExA(k, vn, NULL, &type, NULL, &n) != ERROR_SUCCESS || type != REG_SZ ||
            n != (DWORD)lstrlenA(names[i]) + 1) {
            logf("  %s: size query type %u size %u", vn, type, n);
            ok = FALSE;
        }
        n = sizeof buf;
        if (RegQueryValueExA(k, vn, NULL, &type, (BYTE *)buf, &n) != ERROR_SUCCESS || lstrcmpA(buf, names[i]))
            ok = FALSE;
        rtl_snprintf(vn, sizeof vn, "%d.Score", i);
        n = sizeof buf;
        DWORD v = 0;
        if (RegQueryValueExA(k, vn, NULL, &type, (BYTE *)buf, &n) == ERROR_SUCCESS)
            for (char *p = buf; *p >= '0' && *p <= '9'; p++)
                v = v * 10 + (*p - '0');
        if (v != scores[i])
            ok = FALSE;
    }
    check("five names and scores read back", ok);
    BYTE got[16];
    DWORD type = 0, n = 4;
    LONG small = RegQueryValueExA(k, "Verification", NULL, &type, got, &n);
    checkf(small == ERROR_MORE_DATA && n == sizeof blob, "binary value too big for the buffer: ERROR_MORE_DATA, size");
    n = sizeof got;
    check("binary checksum round trip", RegQueryValueExA(k, "Verification", NULL, &type, got, &n) == ERROR_SUCCESS &&
                                            type == REG_BINARY && n == sizeof blob && !memcmp(got, blob, sizeof blob));
    DWORD dw = 0;
    n = sizeof dw;
    check("DWORD option round trip", RegQueryValueExA(k, "FullScreen", NULL, &type, (BYTE *)&dw, &n) == ERROR_SUCCESS &&
                                         type == REG_DWORD && dw == 1);
    int count = 0;
    for (DWORD i = 0;; i++) {
        char vn[64];
        DWORD vl = sizeof vn;
        if (RegEnumValueA(k, i, vn, &vl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        count++;
    }
    checkf(count == 12, "RegEnumValue lists 12 values (%d)", count);
    RegCloseKey(k);
    /* a shorter value replaces a longer one; a deleted value is gone */
    RegOpenKeyExA(HKEY_CURRENT_USER, HS_KEY, 0, KEY_ALL_ACCESS, &k);
    RegSetValueExA(k, "4.Name", 0, REG_SZ, (const BYTE *)"Z", 2);
    char buf[64];
    n = sizeof buf;
    RegQueryValueExA(k, "4.Name", NULL, &type, (BYTE *)buf, &n);
    check("shorter string replaces a longer one", n == 2 && !lstrcmpA(buf, "Z"));
    RegDeleteValueA(k, "FullScreen");
    n = sizeof dw;
    check("RegDeleteValue", RegQueryValueExA(k, "FullScreen", NULL, &type, (BYTE *)&dw, &n) == ERROR_FILE_NOT_FOUND);
    RegCloseKey(k);
    /* RegQueryValue (the old API) on a default value */
    RegSetValueA(HKEY_CURRENT_USER, "Software\\Infinity95 Tests\\Pinball", REG_SZ, "3D Pinball", 10);
    LONG vl = sizeof buf;
    check("RegQueryValue default value", RegQueryValueA(HKEY_CURRENT_USER, "Software\\Infinity95 Tests\\Pinball", buf,
                                                        &vl) == ERROR_SUCCESS && !lstrcmpA(buf, "3D Pinball"));

    /* a private .INI file, as Win16-era games keep their settings */
    const char *ini = "C:\\INFINITY\\GAMETEST.INI";
    DeleteFileA(ini);
    WritePrivateProfileStringA("Game", "Difficulty", "Hard", ini);
    WritePrivateProfileStringA("Game", "Volume", "11", ini);
    WritePrivateProfileStringA("Sound", "Device", "Infinity FM Synth", ini);
    GetPrivateProfileStringA("Game", "Difficulty", "", buf, sizeof buf, ini);
    BOOL iok = !lstrcmpA(buf, "Hard");
    iok = iok && GetPrivateProfileIntA("Game", "Volume", 0, ini) == 11;
    iok = iok && GetPrivateProfileIntA("Game", "Missing", 7, ini) == 7;
    GetPrivateProfileStringA("Sound", "Device", "", buf, sizeof buf, ini);
    iok = iok && !lstrcmpA(buf, "Infinity FM Synth");
    WritePrivateProfileStringA("Game", "Volume", NULL, ini);
    iok = iok && GetPrivateProfileIntA("Game", "Volume", 3, ini) == 3;
    check("private profile (.INI) round trip", iok);
}

/* ================================================================== input */
typedef struct { UINT msg; WPARAM wp; LPARAM lp; } KMSG;
static KMSG kmsgs[64];
static volatile int nkmsgs;
static int commands[32];
static volatile int ncommands;
static HWND game_wnd;

static LRESULT CALLBACK game_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP:
    case WM_CHAR:
        if (nkmsgs < 64) {
            kmsgs[nkmsgs].msg = m;
            kmsgs[nkmsgs].wp = wp;
            kmsgs[nkmsgs].lp = lp;
            nkmsgs++;
        }
        break;
    case WM_COMMAND:
        if (ncommands < 32)
            commands[ncommands++] = LOWORD(wp);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    }
    return DefWindowProcA(h, m, wp, lp);
}

static int find_kmsg(UINT msg, WPARAM wp)
{
    for (int i = 0; i < nkmsgs; i++)
        if (kmsgs[i].msg == msg && kmsgs[i].wp == wp)
            return i;
    return -1;
}

static void key(BYTE vk, BOOL up, BOOL ext)
{
    keybd_event(vk, 0, (up ? KEYEVENTF_KEYUP : 0) | (ext ? KEYEVENTF_EXTENDEDKEY : 0), 0);
}

static const GUID gt_GUID_SysKeyboard = { 0x6F1D2B61, 0xD5A0, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID gt_GUID_Key = { 0x55728220, 0xD33C, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
/* the keyboard data format a game links in from dinput.lib */
static DIOBJECTDATAFORMAT kbd_objs[256];
static DIDATAFORMAT kbd_fmt = { sizeof(DIDATAFORMAT), sizeof(DIOBJECTDATAFORMAT), DIDF_RELAXIS, 256, 256, kbd_objs };

static void test_input(void)
{
    logf("--- input");
    HWND w = game_wnd;
    SetForegroundWindow(w);
    SetFocus(w);
    wait_pump(200);
    check("game window has the focus", GetForegroundWindow() == w && GetFocus() == w);
    GetAsyncKeyState('Z');
    nkmsgs = 0;
    key('Z', FALSE, FALSE);
    SHORT s1 = GetAsyncKeyState('Z');
    wait_pump(50);
    int i = find_kmsg(WM_KEYDOWN, 'Z');
    checkf((s1 & 0x8000) != 0, "GetAsyncKeyState('Z') down after keybd_event (%04x)", (unsigned)(USHORT)s1);
    checkf(i >= 0 && ((kmsgs[i].lp >> 16) & 0xFF) == 0x2C && (kmsgs[i].lp & 0xFFFF) == 1,
           "WM_KEYDOWN 'Z' with scan code 2Ch, repeat 1");
    check("WM_CHAR 'z' from TranslateMessage", find_kmsg(WM_CHAR, 'z') >= 0);
    check("GetKeyState('Z') down in the game thread", GetKeyState('Z') < 0);
    key('Z', TRUE, FALSE);
    SHORT s2 = GetAsyncKeyState('Z');
    wait_pump(50);
    check("GetAsyncKeyState('Z') up after release", !(s2 & 0x8000));
    i = find_kmsg(WM_KEYUP, 'Z');
    check("WM_KEYUP 'Z' with the transition bits", i >= 0 && (kmsgs[i].lp & 0xC0000000) == 0xC0000000);
    /* a tap between two polls: the low bit says it happened, once */
    GetAsyncKeyState(VK_SPACE);
    key(VK_SPACE, FALSE, FALSE);
    key(VK_SPACE, TRUE, FALSE);
    SHORT t1 = GetAsyncKeyState(VK_SPACE), t2 = GetAsyncKeyState(VK_SPACE);
    checkf((t1 & 1) && !(t1 & 0x8000) && t2 == 0, "a tap between polls sets the pressed-since bit once (%04x %04x)",
           (unsigned)(USHORT)t1, (unsigned)(USHORT)t2);
    /* left and right Shift (flippers) */
    nkmsgs = 0;
    keybd_event(VK_RSHIFT, 0x36, 0, 0);
    SHORT rs = GetAsyncKeyState(VK_RSHIFT), gs = GetAsyncKeyState(VK_SHIFT), ls = GetAsyncKeyState(VK_LSHIFT);
    wait_pump(50);
    checkf((rs & 0x8000) && (gs & 0x8000) && !(ls & 0x8000), "right Shift: VK_RSHIFT and VK_SHIFT down, VK_LSHIFT up");
    i = find_kmsg(WM_KEYDOWN, VK_SHIFT);
    checkf(i >= 0 && ((kmsgs[i].lp >> 16) & 0xFF) == 0x36, "right Shift arrives as WM_KEYDOWN VK_SHIFT, scan 36h");
    keybd_event(VK_RSHIFT, 0x36, KEYEVENTF_KEYUP, 0);
    keybd_event(VK_LSHIFT, 0x2A, 0, 0);
    rs = GetAsyncKeyState(VK_RSHIFT), gs = GetAsyncKeyState(VK_SHIFT), ls = GetAsyncKeyState(VK_LSHIFT);
    checkf(!(rs & 0x8000) && (gs & 0x8000) && (ls & 0x8000), "left Shift: VK_LSHIFT and VK_SHIFT down");
    keybd_event(VK_LSHIFT, 0x2A, KEYEVENTF_KEYUP, 0);
    check("both Shifts released", !(GetAsyncKeyState(VK_SHIFT) & 0x8000));
    wait_pump(30);
    /* an arrow key is extended */
    nkmsgs = 0;
    key(VK_UP, FALSE, TRUE);
    key(VK_UP, TRUE, TRUE);
    wait_pump(50);
    i = find_kmsg(WM_KEYDOWN, VK_UP);
    check("VK_UP arrives with the extended bit", i >= 0 && (kmsgs[i].lp & (1 << 24)));

    /* DirectInput keyboard */
    LPDIRECTINPUTA di = NULL;
    HRESULT hr = DirectInputCreateA(GetModuleHandleA(NULL), 0x0500, &di, NULL);
    if (!check("DirectInputCreate", hr == DI_OK && di))
        return;
    LPDIRECTINPUTDEVICEA kb = NULL;
    hr = IDirectInput_CreateDevice(di, &gt_GUID_SysKeyboard, &kb, NULL);
    if (check("CreateDevice(GUID_SysKeyboard)", hr == DI_OK && kb)) {
        for (int k = 0; k < 256; k++) {
            kbd_objs[k].pguid = &gt_GUID_Key;
            kbd_objs[k].dwOfs = k;
            kbd_objs[k].dwType = DIDFT_BUTTON | DIDFT_OPTIONAL | DIDFT_MAKEINSTANCE(k);
        }
        check("SetDataFormat keyboard", IDirectInputDevice_SetDataFormat(kb, &kbd_fmt) == DI_OK);
        IDirectInputDevice_SetCooperativeLevel(kb, w, DISCL_FOREGROUND | DISCL_NONEXCLUSIVE);
        DIPROPDWORD pd;
        memset(&pd, 0, sizeof pd);
        pd.diph.dwSize = sizeof pd;
        pd.diph.dwHeaderSize = sizeof pd.diph;
        pd.diph.dwHow = DIPH_DEVICE;
        pd.dwData = 32;
        IDirectInputDevice_SetProperty(kb, DIPROP_BUFFERSIZE, &pd.diph);
        check("Acquire keyboard", IDirectInputDevice_Acquire(kb) == DI_OK);
        DIDEVICEOBJECTDATA flush[32];
        DWORD fn = 32;
        IDirectInputDevice_GetDeviceData(kb, sizeof flush[0], flush, &fn, 0);
        BYTE st[256];
        key('Z', FALSE, FALSE);
        keybd_event(VK_OEM_2, 0x35, 0, 0);       /* '/': the right flipper */
        memset(st, 0, sizeof st);
        IDirectInputDevice_GetDeviceState(kb, sizeof st, st);
        checkf((st[DIK_Z] & 0x80) && (st[DIK_SLASH] & 0x80) && !(st[DIK_X] & 0x80),
               "GetDeviceState: DIK_Z and DIK_SLASH down, DIK_X up");
        key('Z', TRUE, FALSE);
        keybd_event(VK_OEM_2, 0x35, KEYEVENTF_KEYUP, 0);
        IDirectInputDevice_GetDeviceState(kb, sizeof st, st);
        check("GetDeviceState: both released", !(st[DIK_Z] & 0x80) && !(st[DIK_SLASH] & 0x80));
        DIDEVICEOBJECTDATA od[16];
        DWORD n = 16;
        hr = IDirectInputDevice_GetDeviceData(kb, sizeof od[0], od, &n, 0);
        BOOL seq = hr == DI_OK && n == 4 && od[0].dwOfs == DIK_Z && (od[0].dwData & 0x80) && od[1].dwOfs == DIK_SLASH &&
                   od[2].dwOfs == DIK_Z && !(od[2].dwData & 0x80) && od[3].dwOfs == DIK_SLASH &&
                   od[0].dwSequence < od[1].dwSequence && od[2].dwSequence < od[3].dwSequence;
        checkf(seq, "GetDeviceData: 4 buffered events in order (%u)", (unsigned)n);
        IDirectInputDevice_Unacquire(kb);
        IDirectInputDevice_Release(kb);
    }
    IDirectInput_Release(di);
    wait_pump(50);
}

/* ================================================================== menu */
typedef struct { BYTE vk; BYTE up; WORD delay; } KSTEP;
static const KSTEP *kseq;
static int kseq_n;
static volatile LONG kseq_done;

static DWORD WINAPI key_thread(LPVOID arg)
{
    for (int i = 0; i < kseq_n; i++) {
        Sleep(kseq[i].delay);
        keybd_event(kseq[i].vk, 0, kseq[i].up ? KEYEVENTF_KEYUP : 0, 0);
    }
    kseq_done = 1;
    return 0;
}

static void pump_acc(HACCEL acc, DWORD ms)
{
    DWORD t1 = GetTickCount();
    do {
        MSG m;
        while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
            if (acc && TranslateAcceleratorA(game_wnd, acc, &m))
                continue;
            TranslateMessage(&m);
            DispatchMessageA(&m);
        }
        Sleep(5);
    } while (GetTickCount() - t1 < ms);
}

/* type a sequence from another thread (a menu loop is modal) while this one pumps */
static void type_keys(const KSTEP *s, int n, HACCEL acc)
{
    kseq = s;
    kseq_n = n;
    kseq_done = 0;
    HANDLE t = CreateThread(NULL, 0, key_thread, NULL, 0, NULL);
    DWORD t0 = GetTickCount();
    while (!kseq_done && GetTickCount() - t0 < 5000)
        pump_acc(acc, 5);
    WaitForSingleObject(t, 2000);
    CloseHandle(t);
    pump_acc(acc, 200);
}

static BOOL got_command(int id)
{
    for (int i = 0; i < ncommands; i++)
        if (commands[i] == id)
            return TRUE;
    return FALSE;
}

static void test_menu(void)
{
    logf("--- menu");
    HWND w = game_wnd;
    HMENU bar = GetMenu(w);
    HACCEL acc = LoadAcceleratorsA(GetModuleHandleA(NULL), MAKEINTRESOURCEA(1));
    check("menu bar and accelerators from resources", bar && acc && GetMenuItemCount(bar) == 3);
    HMENU opt = GetSubMenu(bar, 1);
    check("Options: Music checked, Players grayed",
          (GetMenuState(opt, 202, MF_BYCOMMAND) & MF_CHECKED) && (GetMenuState(opt, 204, MF_BYCOMMAND) & MF_GRAYED));
    char text[64];
    GetMenuStringA(bar, 101, text, sizeof text, MF_BYCOMMAND);
    check("GetMenuString New Game\\tF2", !lstrcmpA(text, "&New Game\tF2"));
    SetForegroundWindow(w);
    SetFocus(w);
    wait_pump(100);
    /* accelerators: F2 new game, F4 full screen */
    ncommands = 0;
    static const KSTEP f2[] = { { VK_F2, 0, 0 }, { VK_F2, 1, 30 }, { VK_F4, 0, 30 }, { VK_F4, 1, 30 } };
    type_keys(f2, 4, acc);
    check("F2 and F4 accelerators send WM_COMMAND 101 and 201", got_command(101) && got_command(201));
    /* Alt, then the O and M mnemonics: toggles Music */
    ncommands = 0;
    static const KSTEP am[] = { { VK_MENU, 0, 0 }, { VK_MENU, 1, 40 }, { 'O', 0, 150 }, { 'O', 1, 30 },
                                { 'M', 0, 200 }, { 'M', 1, 30 } };
    type_keys(am, 6, acc);
    checkf(got_command(202), "Alt, O, M from the keyboard selects Options/Music (%d commands)", ncommands);
    /* Alt+G held, then N */
    ncommands = 0;
    static const KSTEP ag[] = { { VK_MENU, 0, 0 }, { 'G', 0, 40 }, { 'G', 1, 30 }, { VK_MENU, 1, 30 },
                                { 'N', 0, 200 }, { 'N', 1, 30 } };
    type_keys(ag, 6, acc);
    check("Alt+G, N selects Game/New Game", got_command(101));
    /* F10, Right, Down to the grayed item, Escape twice: no command */
    ncommands = 0;
    static const KSTEP f10[] = { { VK_F10, 0, 0 }, { VK_F10, 1, 30 }, { VK_RIGHT, 0, 150 }, { VK_RIGHT, 1, 20 },
                                 { VK_DOWN, 0, 150 }, { VK_DOWN, 1, 20 }, { VK_ESCAPE, 0, 150 }, { VK_ESCAPE, 1, 20 },
                                 { VK_ESCAPE, 0, 100 }, { VK_ESCAPE, 1, 20 } };
    type_keys(f10, 10, acc);
    check("F10, arrows, Escape: the menu closes without a command", ncommands == 0);
    /* the game still gets its keys after the menu */
    nkmsgs = 0;
    static const KSTEP z[] = { { 'Z', 0, 0 }, { 'Z', 1, 30 } };
    type_keys(z, 2, acc);
    check("keys reach the game again after the menu", find_kmsg(WM_KEYDOWN, 'Z') >= 0);
    /* CheckMenuItem, as the game toggles its options */
    CheckMenuItem(opt, 202, MF_BYCOMMAND | MF_UNCHECKED);
    EnableMenuItem(opt, 204, MF_BYCOMMAND | MF_ENABLED);
    DrawMenuBar(w);
    check("CheckMenuItem / EnableMenuItem", !(GetMenuState(opt, 202, MF_BYCOMMAND) & MF_CHECKED) &&
                                                !(GetMenuState(opt, 204, MF_BYCOMMAND) & MF_GRAYED));
    /* WinHelp with no help viewer: fails at once, the game carries on */
    DWORD t0 = GetTickCount();
    BOOL wh = WinHelpA(w, "PINBALL.HLP", HELP_FINDER, 0);
    BOOL wq = WinHelpA(w, "PINBALL.HLP", HELP_QUIT, 0);
    DWORD dt = GetTickCount() - t0;
    wait_pump(100);
    checkf(dt < 500 && IsWindow(w) && GetForegroundWindow() == w, "WinHelp without a viewer returns (%d, %d) in %u ms",
           wh, wq, dt);
    /* F1 through the accelerator reaches the game's Help Topics handler */
    ncommands = 0;
    static const KSTEP f1[] = { { VK_F1, 0, 0 }, { VK_F1, 1, 30 } };
    type_keys(f1, 2, acc);
    check("F1 accelerator: Help Topics command", got_command(301));
}

/* ================================================================== gdi: a windowed game on the true-colour desktop */
static DWORD pal_a(int i) { return ((DWORD)i << 16) | (((i * 7) & 255) << 8) | (255 - i); }
static DWORD pal_b(int i) { return ((DWORD)(255 - i) << 16) | ((DWORD)i << 8) | ((i * 5) & 255); }
static BYTE pat(int x, int y) { return (BYTE)(x * 3 + y * 5); }

typedef struct { BITMAPINFOHEADER h; RGBQUAD c[256]; } BMI8;

static void bmi8(BMI8 *b, int w, int h, DWORD (*pal)(int))
{
    memset(b, 0, sizeof *b);
    b->h.biSize = sizeof b->h;
    b->h.biWidth = w;
    b->h.biHeight = h;
    b->h.biPlanes = 1;
    b->h.biBitCount = 8;
    b->h.biClrUsed = 256;
    for (int i = 0; i < 256; i++) {
        DWORD c = pal ? pal(i) : 0;
        b->c[i].rgbRed = (BYTE)(c >> 16);
        b->c[i].rgbGreen = (BYTE)(c >> 8);
        b->c[i].rgbBlue = (BYTE)c;
    }
}

/* compare a client rectangle of the game window with fn(x, y) (window-relative source coordinates) */
typedef DWORD (*EXPECTFN)(int x, int y);
static int expect_rect(HWND h, int cx, int cy, int w, int hh, EXPECTFN fn, const char *what)
{
    POINT o = { cx, cy };
    ClientToScreen(h, &o);
    int bad = 0;
    for (int y = 0; y < hh; y++)
        for (int x = 0; x < w; x++) {
            DWORD got = snap_px(o.x + x, o.y + y), want = fn(x, y);
            if (got != want) {
                if (bad < 3)
                    logf("  %s: pixel %d,%d is %06x, expected %06x", what, x, y, (unsigned)got, (unsigned)want);
                bad++;
            }
        }
    return bad;
}

static DWORD ex_a(int x, int y) { return pal_a(pat(x, y)); }
static DWORD ex_a2(int x, int y) { return pal_a(pat(x / 2, y / 2)); }
static DWORD ex_b(int x, int y) { return pal_b(pat(x, y)); }
static DWORD ex_b2(int x, int y) { return pal_b(pat(x / 2, y / 2)); }

static HPALETTE make_palette(DWORD (*pal)(int), BYTE flags)
{
    struct { WORD ver, n; PALETTEENTRY e[256]; } lp;
    lp.ver = 0x300;
    lp.n = 256;
    for (int i = 0; i < 256; i++) {
        DWORD c = pal(i);
        lp.e[i].peRed = (BYTE)(c >> 16);
        lp.e[i].peGreen = (BYTE)(c >> 8);
        lp.e[i].peBlue = (BYTE)c;
        lp.e[i].peFlags = flags;
    }
    return CreatePalette((LOGPALETTE *)&lp);
}

static BYTE packed[64 * 48];
static HDC gdi_mem;
static HBITMAP gdi_dib;
static BYTE *gdi_bits;
static HPALETTE gdi_palb;

/* one frame of the game: everything the phase checks, drawn again */
static void gdi_frame(HWND h, BOOL recolour)
{
    HDC dc = GetDC(h);
    BitBlt(dc, 10, 10, 128, 96, gdi_mem, 0, 0, SRCCOPY);
    StretchBlt(dc, 150, 10, 256, 192, gdi_mem, 0, 0, 128, 96, SRCCOPY);
    BMI8 b;
    bmi8(&b, 64, 48, pal_a);        /* bottom-up packed DIB */
    StretchDIBits(dc, 10, 120, 128, 96, 0, 0, 64, 48, packed, (BITMAPINFO *)&b, DIB_RGB_COLORS, SRCCOPY);
    /* DIB_PAL_COLORS: the colour table indexes the realised logical palette */
    struct { BITMAPINFOHEADER h; WORD idx[256]; } pb;
    memcpy(&pb.h, &b.h, sizeof pb.h);
    for (int i = 0; i < 256; i++)
        pb.idx[i] = (WORD)i;
    HPALETTE old = SelectPalette(dc, gdi_palb, FALSE);
    RealizePalette(dc);
    SetDIBitsToDevice(dc, 150, 210, 64, 48, 0, 0, 0, 48, packed, (BITMAPINFO *)&pb, DIB_PAL_COLORS);
    SelectPalette(dc, old, FALSE);
    ReleaseDC(h, dc);
    (void)recolour;
}

static void test_gdi(void)
{
    logf("--- gdi");
    HWND h = game_wnd;
    SetWindowPos(h, HWND_TOP, 30, 30, 460, 340, SWP_SHOWWINDOW);
    SetForegroundWindow(h);
    wait_pump(150);
    RECT cr;
    GetClientRect(h, &cr);
    checkf(cr.right >= 420 && cr.bottom >= 270, "game client area %dx%d", (int)cr.right, (int)cr.bottom);
    HDC wdc = GetDC(h);
    checkf(GetDeviceCaps(wdc, BITSPIXEL) == 32 && !(GetDeviceCaps(wdc, RASTERCAPS) & RC_PALETTE),
           "true-colour desktop: %d bpp, no palette", GetDeviceCaps(wdc, BITSPIXEL));
    ReleaseDC(h, wdc);
    /* an 8 bpp top-down DIB section, drawn into through its bits */
    BMI8 b;
    bmi8(&b, 128, -96, pal_a);
    gdi_dib = CreateDIBSection(NULL, (BITMAPINFO *)&b, DIB_RGB_COLORS, (void **)&gdi_bits, NULL, 0);
    gdi_mem = CreateCompatibleDC(NULL);
    SelectObject(gdi_mem, gdi_dib);
    for (int y = 0; y < 96; y++)
        for (int x = 0; x < 128; x++)
            gdi_bits[y * 128 + x] = pat(x, y);
    /* a bottom-up packed DIB: row 0 in memory is the bottom line */
    for (int y = 0; y < 48; y++)
        for (int x = 0; x < 64; x++)
            packed[(47 - y) * 64 + x] = pat(x, y);
    gdi_palb = make_palette(pal_b, 0);
    check("GetPixel on the DIB section's DC", rgb_px(GetPixel(gdi_mem, 7, 3)) == pal_a(pat(7, 3)));
    gdi_frame(h, FALSE);
    snapshot();
    checkf(!expect_rect(h, 10, 10, 128, 96, ex_a, "BitBlt"), "BitBlt of an 8 bpp DIB section: exact colours");
    checkf(!expect_rect(h, 150, 10, 256, 192, ex_a2, "StretchBlt"), "StretchBlt x2: exact, nearest neighbour");
    checkf(!expect_rect(h, 10, 120, 128, 96, ex_a2, "StretchDIBits"), "StretchDIBits of a bottom-up DIB x2");
    checkf(!expect_rect(h, 150, 210, 64, 48, ex_b, "SetDIBitsToDevice"),
           "SetDIBitsToDevice DIB_PAL_COLORS through a realised palette");
    /* what the monitor shows is what GDI reads */
    POINT o = { 10, 10 };
    ClientToScreen(h, &o);
    int sb = 0;
    for (int y = 0; y < 96; y += 5)
        for (int x = 0; x < 128; x += 3)
            if (shadow_px(o.x + x, o.y + y) != pal_a(pat(x, y)))
                sb++;
    check("the framebuffer shows the same pixels", sb == 0);
    /* a new colour table on the DIB section */
    RGBQUAD q[256];
    for (int i = 0; i < 256; i++) {
        DWORD c = pal_b(i);
        q[i].rgbRed = (BYTE)(c >> 16), q[i].rgbGreen = (BYTE)(c >> 8), q[i].rgbBlue = (BYTE)c, q[i].rgbReserved = 0;
    }
    check("SetDIBColorTable", SetDIBColorTable(gdi_mem, 0, 256, q) == 256);
    HDC dc = GetDC(h);
    BitBlt(dc, 10, 10, 128, 96, gdi_mem, 0, 0, SRCCOPY);
    ReleaseDC(h, dc);
    snapshot();
    checkf(!expect_rect(h, 10, 10, 128, 96, ex_b, "recoloured"), "BitBlt after SetDIBColorTable: the new colours");
    /* GetDIBits reads the indices back */
    BMI8 gb;
    bmi8(&gb, 128, -96, NULL);
    static BYTE back[128 * 96];
    int lines = GetDIBits(gdi_mem, gdi_dib, 0, 96, back, (BITMAPINFO *)&gb, DIB_RGB_COLORS);
    check("GetDIBits of the DIB section: indices and colour table",
          lines == 96 && !memcmp(back, gdi_bits, sizeof back) && gb.c[9].rgbRed == 255 - 9 && gb.c[9].rgbGreen == 9);
    SetDIBColorTable(gdi_mem, 0, 256, (RGBQUAD *)b.c);

    /* another window overlaps the game, which keeps drawing its whole frame */
    HWND over = make_plain("Overlap", RGB(200, 30, 40), WS_EX_TOPMOST, 0, 0, 10, 10);
    POINT c0 = { 200, 60 };
    ClientToScreen(h, &c0);
    SetWindowPos(over, HWND_TOPMOST, c0.x, c0.y, 180, 200, SWP_SHOWWINDOW | SWP_NOACTIVATE);
    wait_pump(150);
    for (int i = 0; i < 20; i++) {
        gdi_frame(h, FALSE);
        pump();
        Sleep(10);
    }
    int ob = plain_bad(over, FALSE);
    checkf(ob == 0, "the overlapping window stays intact while the game draws (%d bad)", ob);
    checkf(!expect_rect(h, 10, 10, 128, 96, ex_a, "uncovered"), "the uncovered part of the game is exact");
    ob = plain_bad(over, TRUE);
    checkf(ob == 0, "and so is what the monitor shows (%d bad)", ob);
    /* moved away: the game repaints what was covered */
    SetWindowPos(over, HWND_TOPMOST, 600, 400, 180, 200, SWP_NOACTIVATE);
    wait_pump(100);
    gdi_frame(h, FALSE);
    snapshot();
    checkf(!expect_rect(h, 150, 10, 256, 192, ex_a2, "after uncover"), "the uncovered stretch is exact again");
    DestroyWindow(over);
    wait_pump(100);
}

/* ================================================================== sound */
/* the Format 1 file: a tempo track and two melody tracks on two channels */
typedef struct { DWORD tick; BYTE track; DWORD msg; } NOTEEV;   /* msg 0xFFxxxxxx = tempo */
static NOTEEV song[64];
static int nsong;
static BYTE smf[512];
static int smf_len;

static int vlq(BYTE *p, DWORD v)
{
    BYTE t[5];
    int n = 0;
    t[n++] = v & 0x7F;
    while (v >>= 7)
        t[n++] = 0x80 | (v & 0x7F);
    for (int i = 0; i < n; i++)
        p[i] = t[n - 1 - i];
    return n;
}

static void build_smf(void)
{
    /* track 1: channel 0; track 2: channel 1 (running status, note-on velocity 0 as note-off) */
    static const struct { BYTE trk; DWORD on, off; BYTE note; } notes[] = {
        { 1, 0, 100, 69 }, { 2, 120, 220, 76 }, { 1, 240, 340, 72 }, { 2, 360, 460, 79 }, { 1, 480, 580, 74 },
    };
    nsong = 0;
    song[nsong++] = (NOTEEV){ 0, 0, 0xFF000000u | 500000 };
    song[nsong++] = (NOTEEV){ 360, 0, 0xFF000000u | 1000000 };
    song[nsong++] = (NOTEEV){ 0, 1, 0x004FC0 };        /* program 79 (ocarina) */
    song[nsong++] = (NOTEEV){ 0, 1, 0x6407B0 };        /* volume 100 */
    song[nsong++] = (NOTEEV){ 0, 2, 0x004FC1 };
    song[nsong++] = (NOTEEV){ 0, 2, 0x6407B1 };
    for (unsigned i = 0; i < sizeof notes / sizeof *notes; i++) {
        BYTE ch = notes[i].trk - 1;
        song[nsong++] = (NOTEEV){ notes[i].on, notes[i].trk, 0x700090u | ch | (notes[i].note << 8) };
        song[nsong++] = (NOTEEV){ notes[i].off, notes[i].trk,
                                  ch ? (0x000090u | ch | (notes[i].note << 8)) : (0x400080u | (notes[i].note << 8)) };
    }
    BYTE *p = smf;
    memcpy(p, "MThd\0\0\0\6\0\1\0\3\0\170", 14);    /* format 1, 3 tracks, 120 ticks per quarter */
    p += 14;
    for (int t = 0; t < 3; t++) {
        memcpy(p, "MTrk", 4);
        BYTE *lenp = p + 4;
        p += 8;
        BYTE *start = p;
        DWORD last = 0;
        BYTE run = 0;
        if (t == 1) {           /* a GM reset system exclusive the sequencer must skip over */
            *p++ = 0;
            *p++ = 0xF0;
            *p++ = 5;
            memcpy(p, "\x7E\x7F\x09\x01\xF7", 5);
            p += 5;
        }
        if (t == 2) {           /* a text meta event */
            *p++ = 0;
            *p++ = 0xFF;
            *p++ = 0x01;
            *p++ = 4;
            memcpy(p, "Test", 4);
            p += 4;
        }
        for (int i = 0; i < nsong; i++) {
            if (song[i].track != t)
                continue;
            p += vlq(p, song[i].tick - last);
            last = song[i].tick;
            DWORD m = song[i].msg;
            if ((m >> 24) == 0xFF) {
                *p++ = 0xFF, *p++ = 0x51, *p++ = 3;
                *p++ = (BYTE)(m >> 16), *p++ = (BYTE)(m >> 8), *p++ = (BYTE)m;
                continue;
            }
            BYTE st = (BYTE)m;
            if (st != run || t != 2)
                *p++ = st;
            run = st;
            *p++ = (BYTE)(m >> 8);
            if ((st & 0xE0) != 0xC0)
                *p++ = (BYTE)(m >> 16);
        }
        p += vlq(p, 600 - last);        /* every track ends at tick 600: 3.5 s */
        *p++ = 0xFF, *p++ = 0x2F, *p++ = 0;
        DWORD len = (DWORD)(p - start);
        lenp[0] = (BYTE)(len >> 24), lenp[1] = (BYTE)(len >> 16), lenp[2] = (BYTE)(len >> 8), lenp[3] = (BYTE)len;
    }
    smf_len = (int)(p - smf);
    /* events in play order (stable: by tick, then track) */
    for (int i = 1; i < nsong; i++)
        for (int j = i; j > 0 && (song[j - 1].tick > song[j].tick ||
                                  (song[j - 1].tick == song[j].tick && song[j - 1].track > song[j].track));
             j--) {
            NOTEEV t = song[j];
            song[j] = song[j - 1];
            song[j - 1] = t;
        }
}

static DWORD tick_ms(DWORD tick)        /* the tempo map: 120 bpm, 60 bpm from tick 360 */
{
    return tick <= 360 ? tick * 500 / 120 : 1500 + (tick - 360) * 1000 / 120;
}

/* (1) the game's own sequencer on a 1 ms multimedia timer */
static HMIDIOUT seq_out;
static volatile LONG seq_pos, seq_sent;
static double seq_t0;
static double seq_late_worst;
static double seq_late_due[NLATE], seq_late_at[NLATE], seq_late_ok;
static int seq_late_n;
static void CALLBACK seq_tick(UINT id, UINT msg, DWORD_PTR user, DWORD_PTR a, DWORD_PTR b)
{
    double now = qpc_ms() - seq_t0;
    while (seq_pos < nsong && tick_ms(song[seq_pos].tick) <= now) {
        if ((song[seq_pos].msg >> 24) != 0xFF) {
            midiOutShortMsg(seq_out, song[seq_pos].msg);
            double late = now - tick_ms(song[seq_pos].tick);
            if (late > seq_late_worst)
                seq_late_worst = late;
            if (late <= 2.5 && late > seq_late_ok)
                seq_late_ok = late;
            if (late > 2.5 && seq_late_n < NLATE) {
                seq_late_due[seq_late_n] = seq_t0 + tick_ms(song[seq_pos].tick);
                seq_late_at[seq_late_n] = seq_t0 + now;
                seq_late_n++;
            }
            seq_sent++;
        }
        seq_pos++;
    }
}

/* the sequencer's worst lateness with the host's stalls taken off */
static double seq_guest_late(void)
{
    if (seq_late_n == NLATE)
        return seq_late_worst;
    double worst = seq_late_ok;
    for (int i = 0; i < seq_late_n; i++) {
        double g = seq_late_at[i] - seq_late_due[i] - host_stall_ms(seq_late_due[i], seq_late_at[i]);
        if (g > worst)
            worst = g;
    }
    return worst;
}

static void play_shortmsg(void)
{
    if (!check("midiOutOpen", midiOutOpen(&seq_out, MIDI_MAPPER, 0, 0, CALLBACK_NULL) == MMSYSERR_NOERROR))
        return;
    seq_pos = seq_sent = 0;
    seq_late_worst = 0;
    seq_late_ok = 0;
    seq_late_n = 0;
    timeBeginPeriod(1);
    mark("smf shortmsg start");
    seq_t0 = qpc_ms();
    UINT id = timeSetEvent(1, 0, seq_tick, 0, TIME_PERIODIC | TIME_CALLBACK_FUNCTION);
    while (seq_pos < nsong && qpc_ms() - seq_t0 < 6000)
        Sleep(20);
    timeKillEvent(id);
    timeEndPeriod(1);
    double sg = seq_guest_late();
    checkf(seq_pos == nsong && sg < 5, "timer-driven sequencer: %d messages, worst %d us late (%d us the system's)",
           (int)seq_sent, (int)(seq_late_worst * 1000), (int)(sg * 1000));
    Sleep(300);
    midiOutReset(seq_out);
    midiOutClose(seq_out);
}

/* (2) midiStream: the song as MIDIEVENTs in two buffers, tempo changes in the stream */
static volatile LONG strm_done, strm_pos_cb;
static HANDLE strm_ev;
static void CALLBACK strm_cb(HMIDIOUT h, UINT msg, DWORD_PTR inst, DWORD_PTR p1, DWORD_PTR p2)
{
    if (msg == MOM_DONE && InterlockedIncrement(&strm_done) == 2)
        SetEvent(strm_ev);
    else if (msg == MOM_POSITIONCB)
        InterlockedIncrement(&strm_pos_cb);
}

static void play_stream(void)
{
    static DWORD buf1[128], buf2[128];
    int n1 = 0, n2 = 0;
    DWORD last = 0;
    for (int i = 0; i < nsong; i++) {
        DWORD *b = song[i].tick < 300 ? buf1 : buf2;
        int *n = song[i].tick < 300 ? &n1 : &n2;
        b[(*n)++] = song[i].tick - last;
        b[(*n)++] = 0;
        DWORD m = song[i].msg;
        b[(*n)++] = (m >> 24) == 0xFF ? ((DWORD)MEVT_TEMPO << 24) | (m & 0xFFFFFF) : ((DWORD)MEVT_SHORTMSG << 24) | m;
        last = song[i].tick;
    }
    /* a NOP with a callback at the end of the song, tick 600 */
    buf2[n2++] = 600 - last;
    buf2[n2++] = 0;
    buf2[n2++] = ((DWORD)MEVT_NOP << 24) | MEVT_F_CALLBACK;
    HMIDISTRM ms;
    UINT dev = 0;
    strm_done = strm_pos_cb = 0;
    strm_ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!check("midiStreamOpen", midiStreamOpen(&ms, &dev, 1, (DWORD_PTR)strm_cb, 0, CALLBACK_FUNCTION) == 0))
        return;
    MIDIPROPTIMEDIV td = { sizeof td, 120 };
    midiStreamProperty(ms, (LPBYTE)&td, MIDIPROP_SET | MIDIPROP_TIMEDIV);
    MIDIHDR h1, h2;
    memset(&h1, 0, sizeof h1);
    memset(&h2, 0, sizeof h2);
    h1.lpData = (LPSTR)buf1;
    h1.dwBufferLength = h1.dwBytesRecorded = n1 * 4;
    h2.lpData = (LPSTR)buf2;
    h2.dwBufferLength = h2.dwBytesRecorded = n2 * 4;
    midiOutPrepareHeader((HMIDIOUT)ms, &h1, sizeof h1);
    midiOutPrepareHeader((HMIDIOUT)ms, &h2, sizeof h2);
    midiStreamOut(ms, &h1, sizeof h1);
    midiStreamOut(ms, &h2, sizeof h2);
    mark("smf stream start");
    double t0 = qpc_ms();
    midiStreamRestart(ms);
    Sleep(1200);
    MMTIME mt;
    mt.wType = TIME_MS;
    midiStreamPosition(ms, &mt, sizeof mt);
    DWORD pos_ms = mt.u.ms;
    mt.wType = TIME_TICKS;
    midiStreamPosition(ms, &mt, sizeof mt);
    DWORD pos_ticks = mt.u.ticks;
    BOOL fin = WaitForSingleObject(strm_ev, 6000) == WAIT_OBJECT_0;
    double took = qpc_ms() - t0;
    logf("midiStream: position %u ms / %u ticks after 1.2 s, done after %d ms, %d position callbacks", pos_ms,
         pos_ticks, (int)took, (int)strm_pos_cb);
    checkf(fin && took >= 3450 && took <= 3650, "midiStream plays the tempo map (3500 ms, took %d)", (int)took);
    checkf(pos_ms >= 1150 && pos_ms <= 1300 && pos_ticks >= 276 && pos_ticks <= 312,
           "midiStreamPosition in ms and ticks while playing");
    check("MEVT_F_CALLBACK gives MOM_POSITIONCB", strm_pos_cb == 1);
    check("both buffers done", (h1.dwFlags & MHDR_DONE) && (h2.dwFlags & MHDR_DONE));
    midiStreamStop(ms);
    midiOutUnprepareHeader((HMIDIOUT)ms, &h1, sizeof h1);
    midiOutUnprepareHeader((HMIDIOUT)ms, &h2, sizeof h2);
    midiStreamClose(ms);
    CloseHandle(strm_ev);
}

/* (3) the MCI sequencer, looped the way Pinball loops its music: replay on MM_MCINOTIFY */
static volatile LONG mci_notes, mci_last_code;
static LRESULT CALLBACK mci_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == MM_MCINOTIFY) {
        mci_notes++;
        mci_last_code = (LONG)wp;
        return 0;
    }
    return DefWindowProcA(h, m, wp, lp);
}

static void play_mci(void)
{
    const char *path = "C:\\INFINITY\\GAMETEST.MID";
    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w;
    WriteFile(f, smf, smf_len, &w, NULL);
    CloseHandle(f);
    HWND nw = make_window("GTMci", "", WS_POPUP, 0, 0, 0, 1, 1, mci_proc, NULL, NULL);
    MCI_OPEN_PARMSA op;
    memset(&op, 0, sizeof op);
    op.lpstrDeviceType = "sequencer";
    op.lpstrElementName = path;
    MCIERROR e = mciSendCommandA(0, MCI_OPEN, MCI_OPEN_TYPE | MCI_OPEN_ELEMENT, (DWORD_PTR)&op);
    if (!checkf(e == 0, "MCI_OPEN sequencer (%u)", e))
        return;
    MCIDEVICEID id = op.wDeviceID;
    MCI_SET_PARMS sp;
    memset(&sp, 0, sizeof sp);
    sp.dwTimeFormat = MCI_FORMAT_MILLISECONDS;
    mciSendCommandA(id, MCI_SET, MCI_SET_TIME_FORMAT, (DWORD_PTR)&sp);
    MCI_STATUS_PARMS st;
    memset(&st, 0, sizeof st);
    st.dwItem = MCI_STATUS_LENGTH;
    mciSendCommandA(id, MCI_STATUS, MCI_STATUS_ITEM, (DWORD_PTR)&st);
    checkf(st.dwReturn >= 3490 && st.dwReturn <= 3510, "sequencer length %u ms (Format 1, tempo map)", (unsigned)st.dwReturn);
    st.dwItem = MCI_SEQ_STATUS_DIVTYPE;
    mciSendCommandA(id, MCI_STATUS, MCI_STATUS_ITEM, (DWORD_PTR)&st);
    check("MCI_SEQ_STATUS_DIVTYPE is PPQN", st.dwReturn == MCI_SEQ_DIV_PPQN);
    st.dwItem = MCI_SEQ_STATUS_TEMPO;
    mciSendCommandA(id, MCI_STATUS, MCI_STATUS_ITEM, (DWORD_PTR)&st);
    checkf(st.dwReturn == 120, "MCI_SEQ_STATUS_TEMPO %u bpm", (unsigned)st.dwReturn);
    mci_notes = 0;
    MCI_PLAY_PARMS pp;
    memset(&pp, 0, sizeof pp);
    pp.dwCallback = (DWORD_PTR)nw;
    mark("smf mci start");
    double t0 = qpc_ms();
    e = mciSendCommandA(id, MCI_PLAY, MCI_NOTIFY, (DWORD_PTR)&pp);
    check("MCI_PLAY with MCI_NOTIFY", e == 0);
    Sleep(1000);
    st.dwItem = MCI_STATUS_POSITION;
    mciSendCommandA(id, MCI_STATUS, MCI_STATUS_ITEM, (DWORD_PTR)&st);
    DWORD pos = (DWORD)st.dwReturn;
    st.dwItem = MCI_STATUS_MODE;
    mciSendCommandA(id, MCI_STATUS, MCI_STATUS_ITEM, (DWORD_PTR)&st);
    checkf(pos >= 950 && pos <= 1100 && st.dwReturn == MCI_MODE_PLAY, "playing, position %u ms after 1 s",
           (unsigned)pos);
    while (!mci_notes && qpc_ms() - t0 < 6000) {
        pump();
        Sleep(5);
    }
    double took = qpc_ms() - t0;
    checkf(mci_notes == 1 && mci_last_code == MCI_NOTIFY_SUCCESSFUL && took >= 3450 && took <= 3700,
           "MM_MCINOTIFY successful at the end (%d ms)", (int)took);
    /* loop: seek to the start and play again, as the game does from its notify handler */
    MCI_SEEK_PARMS sk;
    memset(&sk, 0, sizeof sk);
    mciSendCommandA(id, MCI_SEEK, MCI_SEEK_TO_START, (DWORD_PTR)&sk);
    mci_notes = 0;
    mark("smf mci loop start");
    mciSendCommandA(id, MCI_PLAY, MCI_NOTIFY, (DWORD_PTR)&pp);
    Sleep(1200);
    /* a second play while playing supersedes the first notify */
    MCI_GENERIC_PARMS gp;
    memset(&gp, 0, sizeof gp);
    gp.dwCallback = (DWORD_PTR)nw;
    mciSendCommandA(id, MCI_STOP, MCI_NOTIFY, (DWORD_PTR)&gp);
    wait_pump(100);
    checkf(mci_notes >= 1 && mci_last_code == MCI_NOTIFY_SUCCESSFUL, "stop: the play notify is aborted, stop succeeds");
    mciSendCommandA(id, MCI_CLOSE, 0, (DWORD_PTR)&gp);
    DestroyWindow(nw);
}

/* (4) mixing: waveOut streaming small buffers plus two DirectSound buffers */
#define WBUF 16
#define WLEN 256
static BYTE wbufs[WBUF][WLEN];
static WAVEHDR whdr[WBUF];
static double wphase;
static void fill_wave(BYTE *p, int n)
{
    /* 1000 Hz at 11025 Hz, 8 bit unsigned, by a rotating phasor */
    static double c, s, x = 1, y;
    if (!c) {
        double a = 2 * 3.14159265358979 * 1000 / 11025, a2 = a * a;
        c = 1 - a2 / 2 + a2 * a2 / 24 - a2 * a2 * a2 / 720;
        s = a - a * a2 / 6 + a * a2 * a2 / 120 - a * a2 * a2 * a2 / 5040;
    }
    for (int i = 0; i < n; i++) {
        double nx = x * c - y * s;
        y = x * s + y * c;
        x = nx;
        p[i] = (BYTE)(128 + (int)(y * 90));
    }
    (void)wphase;
}

static void fill_ds(LPDIRECTSOUNDBUFFER b, DWORD bytes, double hz, double rate)
{
    void *p1, *p2;
    DWORD n1, n2;
    if (IDirectSoundBuffer_Lock(b, 0, bytes, &p1, &n1, &p2, &n2, 0) != DS_OK)
        return;
    short *s = p1;
    double a = 2 * 3.14159265358979 * hz / rate, a2 = a * a;
    double c = 1 - a2 / 2 + a2 * a2 / 24 - a2 * a2 * a2 / 720, sn = a - a * a2 / 6 + a * a2 * a2 / 120 - a * a2 * a2 * a2 / 5040;
    double x = 1, y = 0;
    for (DWORD i = 0; i < n1 / 2; i++) {
        double nx = x * c - y * sn;
        y = x * sn + y * c;
        x = nx;
        s[i] = (short)(int)(y * 9000);
    }
    IDirectSoundBuffer_Unlock(b, p1, n1, p2, n2);
}

static void play_mix(void)
{
    WAVEFORMATEX wf = { WAVE_FORMAT_PCM, 1, 11025, 11025, 1, 8, 0 };
    HWAVEOUT wo;
    HANDLE wev = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (!check("waveOutOpen 11 kHz 8-bit, CALLBACK_EVENT",
               waveOutOpen(&wo, WAVE_MAPPER, &wf, (DWORD_PTR)wev, 0, CALLBACK_EVENT) == 0))
        return;
    LPDIRECTSOUND ds = NULL;
    if (!check("DirectSoundCreate", DirectSoundCreate(NULL, &ds, NULL) == DS_OK)) {
        waveOutClose(wo);
        return;
    }
    IDirectSound_SetCooperativeLevel(ds, game_wnd, DSSCL_NORMAL);
    WAVEFORMATEX df = { WAVE_FORMAT_PCM, 1, 22050, 44100, 2, 16, 0 };
    DSBUFFERDESC d;
    memset(&d, 0, sizeof d);
    d.dwSize = sizeof d;
    d.dwFlags = DSBCAPS_CTRLFREQUENCY | DSBCAPS_CTRLVOLUME | DSBCAPS_STATIC;
    d.dwBufferBytes = 22050;                /* half a second: 165 cycles of 330 Hz */
    d.lpwfxFormat = &df;
    LPDIRECTSOUNDBUFFER loop = NULL, shot = NULL;
    IDirectSound_CreateSoundBuffer(ds, &d, &loop, NULL);
    d.dwBufferBytes = 44100;                /* a second of 440 Hz, played at double rate: 880 Hz for 0.5 s */
    IDirectSound_CreateSoundBuffer(ds, &d, &shot, NULL);
    if (!check("two secondary buffers", loop && shot))
        return;
    fill_ds(loop, 22050, 330, 22050);
    fill_ds(shot, 44100, 440, 22050);
    check("SetFrequency 44100 on a 22050 Hz buffer", IDirectSoundBuffer_SetFrequency(shot, 44100) == DS_OK);
    DWORD fr = 0;
    IDirectSoundBuffer_GetFrequency(shot, &fr);
    check("GetFrequency", fr == 44100);
    u32 u0 = underruns();
    for (int i = 0; i < WBUF; i++) {
        memset(&whdr[i], 0, sizeof whdr[i]);
        whdr[i].lpData = (LPSTR)wbufs[i];
        whdr[i].dwBufferLength = WLEN;
        fill_wave(wbufs[i], WLEN);
        waveOutPrepareHeader(wo, &whdr[i], sizeof whdr[i]);
    }
    mark("mix start");
    double t0 = qpc_ms();
    for (int i = 0; i < WBUF; i++)
        waveOutWrite(wo, &whdr[i], sizeof whdr[i]);
    IDirectSoundBuffer_Play(loop, 0, 0, DSBPLAY_LOOPING);
    int refills = 0;
    BOOL shot_started = FALSE;
    while (qpc_ms() - t0 < 2500) {
        WaitForSingleObject(wev, 20);
        for (int i = 0; i < WBUF; i++)
            if (whdr[i].dwFlags & WHDR_DONE) {
                fill_wave(wbufs[i], WLEN);
                waveOutWrite(wo, &whdr[i], sizeof whdr[i]);
                refills++;
            }
        if (!shot_started && qpc_ms() - t0 >= 1000) {
            mark("mix shot start");
            IDirectSoundBuffer_Play(shot, 0, 0, 0);
            shot_started = TRUE;
        }
    }
    DWORD st = 0;
    IDirectSoundBuffer_GetStatus(shot, &st);
    check("one-shot DirectSound buffer finished by itself", !(st & DSBSTATUS_PLAYING));
    IDirectSoundBuffer_Stop(loop);
    waveOutReset(wo);
    u32 u1 = underruns();
    logf("mix: %d waveOut refills of %d-byte buffers in 2.5 s, %u underruns", refills, WLEN, u1 - u0);
    checkf(refills >= 2500 * 11025 / 1000 / WLEN - 2 * WBUF, "waveOut streaming keeps up (%d refills)", refills);
    for (int i = 0; i < WBUF; i++)
        waveOutUnprepareHeader(wo, &whdr[i], sizeof whdr[i]);
    waveOutClose(wo);
    IDirectSoundBuffer_Release(loop);
    IDirectSoundBuffer_Release(shot);
    IDirectSound_Release(ds);
    CloseHandle(wev);
}

static void test_sound(void)
{
    logf("--- sound");
    build_smf();
    logf("Format 1 MIDI file: %d bytes, %d events", smf_len, nsong);
    Sleep(300);
    play_shortmsg();
    Sleep(600);
    play_stream();
    Sleep(600);
    play_mci();
    Sleep(600);
    play_mix();
    Sleep(300);
    mark("sound done");
}

/* ================================================================== ddfull */
static volatile LONG dd_act_on, dd_act_off;
static LRESULT CALLBACK dd_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_ACTIVATEAPP:
        if (wp)
            dd_act_on++;
        else
            dd_act_off++;
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_SETCURSOR:
        SetCursor(NULL);
        return TRUE;
    }
    return DefWindowProcA(h, m, wp, lp);
}

static PALETTEENTRY dd_pe[256];
static BYTE dd_pat(int x, int y) { return (BYTE)((x >> 1) + y * 3); }

static BOOL dd_draw(LPDIRECTDRAWSURFACE back, int variant)
{
    DDSURFACEDESC d;
    memset(&d, 0, sizeof d);
    d.dwSize = sizeof d;
    if (IDirectDrawSurface_Lock(back, NULL, &d, DDLOCK_WAIT | DDLOCK_WRITEONLY, NULL) != DD_OK)
        return FALSE;
    BYTE *p = d.lpSurface;
    for (int y = 0; y < 480; y++)
        for (int x = 0; x < 640; x++)
            p[y * d.lPitch + x] = variant ? (BYTE)(255 - dd_pat(x, y)) : dd_pat(x, y);
    IDirectDrawSurface_Unlock(back, NULL);
    return TRUE;
}

/* how many screen pixels differ from the pattern through the palette (every 3rd) */
static int dd_screen_bad(int variant, const PALETTEENTRY *pe, int rot)
{
    int bad = 0;
    for (int y = 0; y < 480; y += 3)
        for (int x = 0; x < 640; x += 3) {
            BYTE i = variant ? (BYTE)(255 - dd_pat(x, y)) : dd_pat(x, y);
            DWORD want = pe_px(&pe[(i + rot) & 255]);
            if (shadow_px(x, y) != want) {
                if (!bad)
                    logf("  screen %d,%d is %06x, expected %06x", x, y, (unsigned)shadow_px(x, y), (unsigned)want);
                bad++;
            }
        }
    return bad;
}

static void alt_tab(void)
{
    static const KSTEP s[] = { { VK_MENU, 0, 0 }, { VK_TAB, 0, 60 }, { VK_TAB, 1, 40 }, { VK_MENU, 1, 150 } };
    type_keys(s, 4, NULL);
}

/* a plain window in another process: the application Alt+Tab switches to */
static HANDLE by_proc;
static HWND start_bystander(int x, int y, int w, int h, COLORREF c)
{
    char cmd[200];
    rtl_snprintf(cmd, sizeof cmd, "C:\\INFINITY\\SYSTEM\\GAMETEST.EXE bystander %d %d %d %d %u", x, y, w, h, (unsigned)c);
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, "C:\\", &si, &pi))
        return NULL;
    CloseHandle(pi.hThread);
    by_proc = pi.hProcess;
    HWND by = NULL;
    for (int i = 0; i < 100 && !(by = FindWindowA("GTPlain", "Bystander")); i++)
        wait_pump(50);
    wait_pump(200);
    return by;
}

static void stop_bystander(HWND by)
{
    PostMessageA(by, WM_CLOSE, 0, 0);
    if (by_proc && WaitForSingleObject(by_proc, 3000) != WAIT_OBJECT_0)
        TerminateProcess(by_proc, 1);
    CloseHandle(by_proc);
    by_proc = NULL;
}

static int helper_main(const char *cmd)
{
    int v[5] = { 0 }, k = 0;
    for (const char *p = cmd; *p && k < 5; p++)
        if (*p >= '0' && *p <= '9') {
            while (*p >= '0' && *p <= '9')
                v[k] = v[k] * 10 + (*p++ - '0');
            k++;
            p--;
        }
    helper_mode = TRUE;
    HWND h = make_plain("Bystander", (COLORREF)v[4], 0, v[0], v[1], v[2], v[3]);
    SetForegroundWindow(h);
    MSG m;
    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    return 0;
}

static void test_ddfull(void)
{
    logf("--- ddfull");
    int dw = GetSystemMetrics(SM_CXSCREEN), dh = GetSystemMetrics(SM_CYSCREEN);
    /* the only other application window: Alt+Tab goes there and back */
    ShowWindow(game_wnd, SW_HIDE);
    HWND by = start_bystander(dw - 330, 90, 300, 220, RGB(30, 60, 200));
    if (!check("bystander application started", by != NULL))
        return;
    wait_pump(300);
    check("bystander window drawn before", plain_bad(by, FALSE) == 0);
    HWND w = make_window("GTDD", "DirectDraw game", WS_POPUP | WS_VISIBLE, 0, 0, 0, dw, dh, dd_proc,
                         (HBRUSH)GetStockObject(BLACK_BRUSH), NULL);
    SetForegroundWindow(w);
    wait_pump(100);
    LPDIRECTDRAW dd;
    if (!check("DirectDrawCreate", DirectDrawCreate(NULL, &dd, NULL) == DD_OK))
        return;
    check("SetCooperativeLevel EXCLUSIVE | FULLSCREEN",
          IDirectDraw_SetCooperativeLevel(dd, w, DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN) == DD_OK);
    if (!check("SetDisplayMode 640x480x8", IDirectDraw_SetDisplayMode(dd, 640, 480, 8) == DD_OK))
        return;
    wait_pump(100);
    checkf(GetSystemMetrics(SM_CXSCREEN) == 640 && GetSystemMetrics(SM_CYSCREEN) == 480, "the screen is 640x480 (%dx%d)",
           GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    DDSURFACEDESC d;
    memset(&d, 0, sizeof d);
    d.dwSize = sizeof d;
    IDirectDraw_GetDisplayMode(dd, &d);
    check("GetDisplayMode 640x480x8, palettised",
          d.dwWidth == 640 && d.dwHeight == 480 && d.ddpfPixelFormat.dwRGBBitCount == 8 &&
              (d.ddpfPixelFormat.dwFlags & DDPF_PALETTEINDEXED8));
    memset(&d, 0, sizeof d);
    d.dwSize = sizeof d;
    d.dwFlags = DDSD_CAPS | DDSD_BACKBUFFERCOUNT;
    d.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE | DDSCAPS_FLIP | DDSCAPS_COMPLEX;
    d.dwBackBufferCount = 1;
    LPDIRECTDRAWSURFACE prim = NULL, back = NULL;
    if (!check("flip chain", IDirectDraw_CreateSurface(dd, &d, &prim, NULL) == DD_OK))
        return;
    DDSCAPS caps = { DDSCAPS_BACKBUFFER };
    IDirectDrawSurface_GetAttachedSurface(prim, &caps, &back);
    for (int i = 0; i < 256; i++) {
        dd_pe[i].peRed = (BYTE)i;
        dd_pe[i].peGreen = (BYTE)(255 - i);
        dd_pe[i].peBlue = (BYTE)(i * 3);
        dd_pe[i].peFlags = 0;
    }
    LPDIRECTDRAWPALETTE pal;
    IDirectDraw_CreatePalette(dd, DDPCAPS_8BIT | DDPCAPS_ALLOW256, dd_pe, &pal, NULL);
    IDirectDrawSurface_SetPalette(prim, pal);
    dd_draw(back, 0);
    IDirectDrawSurface_Flip(prim, NULL, DDFLIP_WAIT);
    Sleep(50);
    int bad = dd_screen_bad(0, dd_pe, 0);
    checkf(bad == 0, "after Flip the screen shows the frame through the palette (%d bad)", bad);
    dd_draw(back, 1);
    IDirectDrawSurface_Flip(prim, NULL, DDFLIP_WAIT);
    Sleep(50);
    check("second Flip: the other buffer", dd_screen_bad(1, dd_pe, 0) == 0);
    /* palette animation: rotate every entry, no redraw */
    PALETTEENTRY rot[256];
    int good = 0;
    for (int step = 1; step <= 8; step++) {
        for (int i = 0; i < 256; i++)
            rot[i] = dd_pe[(i + step * 17) & 255];
        IDirectDrawPalette_SetEntries(pal, 0, 0, 256, rot);
        Sleep(20);
        if (dd_screen_bad(1, dd_pe, step * 17) == 0)
            good++;
    }
    checkf(good == 8, "palette animation: 8 SetEntries show on the screen without a redraw (%d)", good);
    PALETTEENTRY ge[256];
    IDirectDrawPalette_GetEntries(pal, 0, 0, 256, ge);
    check("GetEntries returns the animated palette", !memcmp(ge, rot, sizeof ge));
    IDirectDrawPalette_SetEntries(pal, 0, 0, 256, dd_pe);

    /* Alt+Tab away */
    dd_act_off = dd_act_on = 0;
    alt_tab();
    wait_pump(500);
    HRESULT lost = IDirectDrawSurface_IsLost(prim);
    HRESULT fl = IDirectDrawSurface_Flip(prim, NULL, 0);
    checkf(dd_act_off >= 1, "Alt+Tab: WM_ACTIVATEAPP(FALSE) (%d)", (int)dd_act_off);
    checkf(lost == DDERR_SURFACELOST && fl == DDERR_SURFACELOST, "surfaces lost (IsLost %08x, Flip %08x)",
           (unsigned)lost, (unsigned)fl);
    checkf(GetSystemMetrics(SM_CXSCREEN) == dw && GetSystemMetrics(SM_CYSCREEN) == dh, "the desktop mode is back (%dx%d)",
           GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    check("another window has the foreground", GetForegroundWindow() != w);
    wait_pump(400);
    int bb = plain_bad(by, FALSE), bs = plain_bad(by, TRUE);
    checkf(bb == 0 && bs == 0, "the bystander window is intact on the desktop (%d / %d bad)", bb, bs);
    /* and back */
    alt_tab();
    wait_pump(300);
    if (GetForegroundWindow() != w) {
        char t[64] = "", c[64] = "";
        GetWindowTextA(GetForegroundWindow(), t, sizeof t);
        GetClassNameA(GetForegroundWindow(), c, sizeof c);
        logf("  the foreground is \"%s\" (%s), not the game", t, c);
        for (HWND x = GetTopWindow(NULL); x; x = GetWindow(x, GW_HWNDNEXT)) {
            GetWindowTextA(x, t, sizeof t);
            GetClassNameA(x, c, sizeof c);
            logf("  top-level %p \"%s\" (%s) style %08x ex %08x owner %p", x, t, c, (unsigned)GetWindowLongA(x, GWL_STYLE),
                 (unsigned)GetWindowLongA(x, GWL_EXSTYLE), GetWindow(x, GW_OWNER));
        }
        check("Alt+Tab back to the game", FALSE);
        SetForegroundWindow(w);
        wait_pump(300);
    } else
        check("Alt+Tab back to the game", TRUE);
    checkf(dd_act_on >= 1, "WM_ACTIVATEAPP(TRUE) (%d)", (int)dd_act_on);
    checkf(GetSystemMetrics(SM_CXSCREEN) == 640, "640x480 again");
    HRESULT rs = IDirectDrawSurface_Restore(prim);
    checkf(rs == DD_OK && IDirectDrawSurface_IsLost(prim) == DD_OK && IDirectDrawSurface_IsLost(back) == DD_OK,
           "Restore (%08x)", (unsigned)rs);
    dd_draw(back, 0);
    IDirectDrawSurface_Flip(prim, NULL, DDFLIP_WAIT);
    Sleep(50);
    bad = dd_screen_bad(0, dd_pe, 0);
    checkf(bad == 0, "the game draws the full screen again (%d bad)", bad);
    /* leave: desktop mode, every other window as it was */
    IDirectDraw_RestoreDisplayMode(dd);
    IDirectDraw_SetCooperativeLevel(dd, w, DDSCL_NORMAL);
    IDirectDrawPalette_Release(pal);
    IDirectDrawSurface_Release(prim);
    IDirectDraw_Release(dd);
    DestroyWindow(w);
    wait_pump(600);
    checkf(GetSystemMetrics(SM_CXSCREEN) == dw && GetSystemMetrics(SM_CYSCREEN) == dh, "desktop mode restored");
    bb = plain_bad(by, FALSE), bs = plain_bad(by, TRUE);
    checkf(bb == 0 && bs == 0, "the bystander window is intact afterwards (%d / %d bad)", bb, bs);
    stop_bystander(by);
    ShowWindow(game_wnd, SW_SHOW);
    wait_pump(100);
}

/* ================================================================== pal8: the 256-colour desktop */
static const DWORD static20[20] = { 0x000000, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080,
                                    0xC0C0C0, 0xC0DCC0, 0xA6CAF0, 0xFFFBF0, 0xA0A0A4, 0x808080, 0xFF0000,
                                    0x00FF00, 0xFFFF00, 0x0000FF, 0xFF00FF, 0x00FFFF, 0xFFFFFF };
static DWORD gc(int i) { return ((DWORD)i << 16) | ((DWORD)(255 - i) << 8) | ((i * 3) & 255); }
static DWORD anim(int k, int step) { return ((DWORD)(k * 8) << 16) | ((DWORD)((step * 37) & 255) << 8) | 200; }

static HPALETTE pg_pal;
static volatile LONG pg_querynew, pg_changed_seen, pg_display_change;
static HWND pg_changed_from;
static LRESULT CALLBACK palgame_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_QUERYNEWPALETTE: {
        pg_querynew++;
        if (!pg_pal)
            return 0;
        HDC dc = GetDC(h);
        HPALETTE old = SelectPalette(dc, pg_pal, FALSE);
        UINT n = RealizePalette(dc);
        SelectPalette(dc, old, FALSE);
        ReleaseDC(h, dc);
        return n != 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        EndPaint(h, &ps);
        return 0;
    }
    }
    return DefWindowProcA(h, m, wp, lp);
}

/* the game window hears about palette changes and display changes */
static WNDPROC game_proc_prev;
static LRESULT CALLBACK game_watch_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_PALETTECHANGED) {
        pg_changed_seen++;
        pg_changed_from = (HWND)wp;
    } else if (m == WM_DISPLAYCHANGE) {
        pg_display_change = (LONG)wp;
    }
    return CallWindowProcA(game_proc_prev, h, m, wp, lp);
}

static int expect_screen(HWND h, int cx, int cy, int w, int hh, DWORD (*fn)(int, int), const char *what, BOOL fb)
{
    POINT o = { cx, cy };
    ClientToScreen(h, &o);
    if (!fb)
        snapshot();
    int bad = 0;
    for (int y = 0; y < hh; y++)
        for (int x = 0; x < w; x++) {
            DWORD got = fb ? shadow_px(o.x + x, o.y + y) : snap_px(o.x + x, o.y + y), want = fn(x, y);
            if (got != want) {
                if (bad < 3)
                    logf("  %s: pixel %d,%d is %06x, expected %06x", what, x, y, (unsigned)got, (unsigned)want);
                bad++;
            }
        }
    return bad;
}

static int cur_step;
static DWORD reserved_colour(int idx) { return cur_step ? anim(idx - 100, cur_step) : gc(idx); }
static DWORD pg_index_colour(int idx)
{
    if (idx >= 100 && idx < 132)
        return reserved_colour(idx);
    if (idx < 10 || idx >= 246)
        return static20[idx < 10 ? idx : idx - 236];
    return gc(idx);
}
static DWORD ex_rowA(int x, int y) { return pg_index_colour(10 + x); }
static DWORD ex_stripes(int x, int y) { return reserved_colour(100 + x / 4); }
static DWORD ex_palcol(int x, int y) { return reserved_colour(100 + (x & 31)); }

static BYTE pg_rowA[236 * 40];
static BYTE pg_palpix[32 * 20];

static void pg_draw(HWND h, HDC memA, HBITMAP ddb)
{
    HDC dc = GetDC(h);
    HPALETTE old = SelectPalette(dc, pg_pal, FALSE);
    RealizePalette(dc);
    BitBlt(dc, 0, 0, 236, 40, memA, 0, 0, SRCCOPY);
    for (int k = 0; k < 32; k++) {
        HBRUSH b = CreateSolidBrush(PALETTEINDEX(100 + k));
        RECT r = { k * 4, 50, k * 4 + 4, 80 };
        FillRect(dc, &r, b);
        DeleteObject(b);
    }
    struct { BITMAPINFOHEADER h; WORD idx[256]; } pb;
    memset(&pb, 0, sizeof pb);
    pb.h.biSize = sizeof pb.h;
    pb.h.biWidth = 32;
    pb.h.biHeight = -20;
    pb.h.biPlanes = 1;
    pb.h.biBitCount = 8;
    pb.h.biClrUsed = 256;
    for (int i = 0; i < 256; i++)
        pb.idx[i] = (WORD)i;
    SetDIBitsToDevice(dc, 0, 90, 32, 20, 0, 0, 0, 20, pg_palpix, (BITMAPINFO *)&pb, DIB_PAL_COLORS);
    HDC md = CreateCompatibleDC(dc);
    HGDIOBJ ob = SelectObject(md, ddb);
    BitBlt(dc, 0, 120, 128, 30, md, 0, 0, SRCCOPY);
    SelectObject(md, ob);
    DeleteDC(md);
    SelectPalette(dc, old, FALSE);
    ReleaseDC(h, dc);
}

static void test_pal8(void)
{
    logf("--- pal8");
    int dw = GetSystemMetrics(SM_CXSCREEN), dh = GetSystemMetrics(SM_CYSCREEN);
    HWND by = start_bystander(400, 260, 220, 150, RGB(0, 128, 128));   /* a static colour: exact at 256 colours */
    if (!check("bystander application started", by != NULL))
        return;
    game_proc_prev = (WNDPROC)SetWindowLongA(game_wnd, GWL_WNDPROC, (LONG)game_watch_proc);
    DEVMODEA dm;
    memset(&dm, 0, sizeof dm);
    dm.dmSize = sizeof dm;
    dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
    dm.dmPelsWidth = 640;
    dm.dmPelsHeight = 480;
    dm.dmBitsPerPel = 8;
    check("ChangeDisplaySettings CDS_TEST 640x480x8", ChangeDisplaySettingsA(&dm, CDS_TEST) == DISP_CHANGE_SUCCESSFUL);
    LONG r = ChangeDisplaySettingsA(&dm, CDS_FULLSCREEN);
    if (!checkf(r == DISP_CHANGE_SUCCESSFUL, "ChangeDisplaySettings 640x480x8 (%d)", (int)r))
        return;
    wait_pump(500);
    HDC s = GetDC(NULL);
    checkf(GetSystemMetrics(SM_CXSCREEN) == 640 && GetSystemMetrics(SM_CYSCREEN) == 480, "the screen is 640x480");
    checkf(GetDeviceCaps(s, BITSPIXEL) == 8 && (GetDeviceCaps(s, RASTERCAPS) & RC_PALETTE) &&
               GetDeviceCaps(s, SIZEPALETTE) == 256 && GetDeviceCaps(s, NUMRESERVED) == 20,
           "a palette device: 8 bpp, RC_PALETTE, 256 entries, 20 reserved");
    DEVMODEA cur;
    memset(&cur, 0, sizeof cur);
    cur.dmSize = sizeof cur;
    EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &cur);
    checkf(cur.dmBitsPerPel == 8 && cur.dmPelsWidth == 640, "ENUM_CURRENT_SETTINGS says 640x480x8");
    checkf(pg_display_change == 8, "WM_DISPLAYCHANGE with 8 bits per pixel (%d)", (int)pg_display_change);
    PALETTEENTRY sp[256];
    GetSystemPaletteEntries(s, 0, 256, sp);
    BOOL st_ok = TRUE;
    for (int i = 0; i < 20; i++)
        if (pe_px(&sp[i < 10 ? i : 236 + i]) != static20[i])
            st_ok = FALSE;
    check("the system palette holds the 20 static colours", st_ok);
    check("GetSystemPaletteUse is SYSPAL_STATIC", GetSystemPaletteUse(s) == SYSPAL_STATIC);
    ReleaseDC(NULL, s);
    wait_pump(300);
    checkf(plain_bad(by, FALSE) == 0 && plain_bad(by, TRUE) == 0, "a window in a static colour is exact at 256 colours");

    /* the game's window and its identity palette: statics as they are, its own colours PC_NOCOLLAPSE,
     * 32 entries PC_RESERVED for animation */
    HWND h = make_window("GTPal", "Palette game", WS_POPUP | WS_VISIBLE | WS_BORDER, 0, 20, 20, 360, 200, palgame_proc,
                         NULL, NULL);
    SetForegroundWindow(h);
    wait_pump(200);
    struct { WORD ver, n; PALETTEENTRY e[256]; } lp;
    lp.ver = 0x300;
    lp.n = 256;
    s = GetDC(NULL);
    GetSystemPaletteEntries(s, 0, 256, lp.e);
    ReleaseDC(NULL, s);
    for (int i = 10; i < 246; i++) {
        DWORD c = gc(i);
        lp.e[i].peRed = (BYTE)(c >> 16), lp.e[i].peGreen = (BYTE)(c >> 8), lp.e[i].peBlue = (BYTE)c;
        lp.e[i].peFlags = (i >= 100 && i < 132) ? PC_RESERVED : PC_NOCOLLAPSE;
    }
    for (int i = 0; i < 10; i++)
        lp.e[i].peFlags = lp.e[255 - i].peFlags = 0;
    pg_pal = CreatePalette((LOGPALETTE *)&lp);
    pg_changed_seen = 0;
    HDC dc = GetDC(h);
    SelectPalette(dc, pg_pal, FALSE);
    UINT nr = RealizePalette(dc);
    ReleaseDC(h, dc);
    wait_pump(100);
    checkf(nr == 236, "RealizePalette in the foreground maps 236 new entries (%u)", nr);
    s = GetDC(NULL);
    GetSystemPaletteEntries(s, 0, 256, sp);
    ReleaseDC(NULL, s);
    BOOL idok = TRUE;
    for (int i = 0; i < 256; i++)
        if (pe_px(&sp[i]) != pg_index_colour(i))
            idok = FALSE;
    check("the system palette is now the game's: an identity palette", idok);
    checkf(pg_changed_seen >= 1 && pg_changed_from == h, "WM_PALETTECHANGED reaches other windows (%d, from the game: %d)",
           (int)pg_changed_seen, pg_changed_from == h);
    dc = GetDC(h);
    SelectPalette(dc, pg_pal, FALSE);
    nr = RealizePalette(dc);
    checkf(nr == 0, "realising it again changes nothing (%u)", nr);
    checkf(GetNearestPaletteIndex(pg_pal, RGB(50, 205, 150)) == 50, "GetNearestPaletteIndex");
    COLORREF nc = GetNearestColor(dc, RGB(51, 203, 152));
    checkf(rgb_px(nc) == gc(50) || rgb_px(nc) == gc(51), "GetNearestColor picks a system palette colour (%06x)",
           (unsigned)rgb_px(nc));
    ReleaseDC(h, dc);

    /* WinG style: an 8 bpp DIB section laid out like the identity palette, BitBlt to the window */
    BMI8 b;
    memset(&b, 0, sizeof b);
    b.h.biSize = sizeof b.h;
    b.h.biWidth = 236;
    b.h.biHeight = -40;
    b.h.biPlanes = 1;
    b.h.biBitCount = 8;
    b.h.biClrUsed = 256;
    for (int i = 0; i < 256; i++) {
        b.c[i].rgbRed = lp.e[i].peRed, b.c[i].rgbGreen = lp.e[i].peGreen, b.c[i].rgbBlue = lp.e[i].peBlue;
    }
    BYTE *bits;
    HBITMAP dib = CreateDIBSection(NULL, (BITMAPINFO *)&b, DIB_RGB_COLORS, (void **)&bits, NULL, 0);
    HDC memA = CreateCompatibleDC(NULL);
    SelectObject(memA, dib);
    for (int y = 0; y < 40; y++)
        for (int x = 0; x < 236; x++)
            bits[y * 236 + x] = (BYTE)(10 + x);
    for (int y = 0; y < 20; y++)
        for (int x = 0; x < 32; x++)
            pg_palpix[y * 32 + x] = (BYTE)(100 + (x & 31));
    /* a bitmap compatible with the screen: 8 bpp system palette indices */
    dc = GetDC(h);
    HBITMAP ddb = CreateCompatibleBitmap(dc, 128, 30);
    BITMAP bm;
    GetObjectA(ddb, sizeof bm, &bm);
    checkf(bm.bmBitsPixel == 8, "CreateCompatibleBitmap of the screen is 8 bpp (%d)", bm.bmBitsPixel);
    HDC md = CreateCompatibleDC(dc);
    HGDIOBJ ob = SelectObject(md, ddb);
    SelectPalette(md, pg_pal, FALSE);
    RealizePalette(md);
    for (int k = 0; k < 32; k++) {
        HBRUSH br = CreateSolidBrush(PALETTEINDEX(100 + k));
        RECT rr = { k * 4, 0, k * 4 + 4, 30 };
        FillRect(md, &rr, br);
        DeleteObject(br);
    }
    SelectObject(md, ob);
    DeleteDC(md);
    ReleaseDC(h, dc);
    cur_step = 0;
    pg_draw(h, memA, ddb);
    checkf(!expect_screen(h, 0, 0, 236, 40, ex_rowA, "identity DIB", FALSE), "8 bpp DIB section through the identity palette: exact");
    checkf(!expect_screen(h, 0, 0, 236, 40, ex_rowA, "identity DIB on the monitor", TRUE), "and the monitor shows it");
    checkf(!expect_screen(h, 0, 50, 128, 30, ex_stripes, "PALETTEINDEX", FALSE), "PALETTEINDEX brushes: exact");
    checkf(!expect_screen(h, 0, 90, 32, 20, ex_palcol, "DIB_PAL_COLORS", FALSE), "SetDIBitsToDevice DIB_PAL_COLORS: exact");
    checkf(!expect_screen(h, 0, 120, 128, 30, ex_stripes, "DDB", FALSE), "a compatible bitmap blitted: exact");
    /* palette animation: the PC_RESERVED entries change, nothing is redrawn */
    int good = 0;
    for (int step = 1; step <= 6; step++) {
        PALETTEENTRY ae[32];
        for (int k = 0; k < 32; k++) {
            DWORD c = anim(k, step);
            ae[k].peRed = (BYTE)(c >> 16), ae[k].peGreen = (BYTE)(c >> 8), ae[k].peBlue = (BYTE)c;
            ae[k].peFlags = PC_RESERVED;
        }
        AnimatePalette(pg_pal, 100, 32, ae);
        cur_step = step;
        Sleep(30);
        int bad = expect_screen(h, 0, 0, 236, 40, ex_rowA, "animated DIB", FALSE) +
                  expect_screen(h, 0, 50, 128, 30, ex_stripes, "animated stripes", FALSE) +
                  expect_screen(h, 0, 90, 32, 20, ex_palcol, "animated DIB_PAL_COLORS", FALSE) +
                  expect_screen(h, 0, 120, 128, 30, ex_stripes, "animated DDB", FALSE) +
                  expect_screen(h, 0, 50, 128, 30, ex_stripes, "animated stripes on the monitor", TRUE);
        if (!bad)
            good++;
    }
    checkf(good == 6, "AnimatePalette: 6 steps change every reserved pixel on the screen, no redraw (%d)", good);
    checkf(plain_bad(by, FALSE) == 0, "the bystander keeps its colour through the animation");
    /* the other application in front: the game's palette goes to the background;
     * back in front it gets WM_QUERYNEWPALETTE and realises again */
    SetForegroundWindow(by);
    wait_pump(300);
    pg_querynew = 0;
    SetForegroundWindow(h);
    wait_pump(300);
    checkf(pg_querynew >= 1, "WM_QUERYNEWPALETTE when the game is activated (%d)", (int)pg_querynew);
    /* as WinG asks: the DIB's colour table follows the animated palette, so it stays an identity table */
    {
        RGBQUAD q[32];
        for (int k = 0; k < 32; k++) {
            DWORD c = anim(k, cur_step);
            q[k].rgbRed = (BYTE)(c >> 16), q[k].rgbGreen = (BYTE)(c >> 8), q[k].rgbBlue = (BYTE)c, q[k].rgbReserved = 0;
        }
        SetDIBColorTable(memA, 100, 32, q);
    }
    pg_draw(h, memA, ddb);
    checkf(!expect_screen(h, 0, 0, 236, 40, ex_rowA, "after reactivation", FALSE), "the game is exact again in front");

    /* SYSPAL_NOSTATIC: 254 colours of the game's own */
    s = GetDC(NULL);
    UINT prev = SetSystemPaletteUse(s, SYSPAL_NOSTATIC);
    check("SetSystemPaletteUse(SYSPAL_NOSTATIC) returns SYSPAL_STATIC", prev == SYSPAL_STATIC);
    ReleaseDC(NULL, s);
    struct { WORD ver, n; PALETTEENTRY e[256]; } lp2;
    lp2.ver = 0x300;
    lp2.n = 256;
    for (int i = 0; i < 256; i++) {
        DWORD c = i == 0 ? 0 : i == 255 ? 0xFFFFFF : gc(i);
        lp2.e[i].peRed = (BYTE)(c >> 16), lp2.e[i].peGreen = (BYTE)(c >> 8), lp2.e[i].peBlue = (BYTE)c;
        lp2.e[i].peFlags = (i == 0 || i == 255) ? 0 : PC_NOCOLLAPSE;
    }
    HPALETTE p2 = CreatePalette((LOGPALETTE *)&lp2);
    dc = GetDC(h);
    SelectPalette(dc, p2, FALSE);
    nr = RealizePalette(dc);
    s = GetDC(NULL);
    GetSystemPaletteEntries(s, 0, 256, sp);
    BOOL all = TRUE;
    for (int i = 1; i < 255; i++)
        if (pe_px(&sp[i]) != gc(i))
            all = FALSE;
    checkf(all && pe_px(&sp[0]) == 0 && pe_px(&sp[255]) == 0xFFFFFF, "NOSTATIC: 254 entries of the game's (%u mapped)", nr);
    /* a full 1..254 ramp through an identity DIB */
    BMI8 b2;
    memset(&b2, 0, sizeof b2);
    b2.h.biSize = sizeof b2.h;
    b2.h.biWidth = 256;
    b2.h.biHeight = -8;
    b2.h.biPlanes = 1;
    b2.h.biBitCount = 8;
    b2.h.biClrUsed = 256;
    for (int i = 0; i < 256; i++)
        b2.c[i].rgbRed = lp2.e[i].peRed, b2.c[i].rgbGreen = lp2.e[i].peGreen, b2.c[i].rgbBlue = lp2.e[i].peBlue;
    static BYTE ramp[256 * 8];
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 256; x++)
            ramp[y * 256 + x] = (BYTE)x;
    StretchDIBits(dc, 0, 160, 256, 8, 0, 0, 256, 8, ramp, (BITMAPINFO *)&b2, DIB_RGB_COLORS, SRCCOPY);
    ReleaseDC(h, dc);
    POINT o = { 0, 160 };
    ClientToScreen(h, &o);
    snapshot();
    int rbad = 0;
    for (int x = 0; x < 256; x++)
        if (snap_px(o.x + x, o.y + 3) != (x == 0 ? 0 : x == 255 ? 0xFFFFFF : gc(x)))
            rbad++;
    checkf(rbad == 0, "254-colour ramp through StretchDIBits: exact (%d bad)", rbad);
    s = GetDC(NULL);
    prev = SetSystemPaletteUse(s, SYSPAL_STATIC);
    GetSystemPaletteEntries(s, 0, 256, sp);
    ReleaseDC(NULL, s);
    st_ok = prev == SYSPAL_NOSTATIC;
    for (int i = 0; i < 20; i++)
        if (pe_px(&sp[i < 10 ? i : 236 + i]) != static20[i])
            st_ok = FALSE;
    check("SetSystemPaletteUse(SYSPAL_STATIC) brings the static colours back", st_ok);
    wait_pump(100);
    checkf(plain_bad(by, FALSE) == 0, "and the bystander its colour");

    /* DirectDraw, windowed, on the 256-colour desktop: the primary is 8 bpp and its palette the hardware's */
    LPDIRECTDRAW dd;
    if (check("DirectDrawCreate", DirectDrawCreate(NULL, &dd, NULL) == DD_OK)) {
        IDirectDraw_SetCooperativeLevel(dd, h, DDSCL_NORMAL);
        DDSURFACEDESC d;
        memset(&d, 0, sizeof d);
        d.dwSize = sizeof d;
        d.dwFlags = DDSD_CAPS;
        d.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE;
        LPDIRECTDRAWSURFACE prim = NULL, off = NULL;
        IDirectDraw_CreateSurface(dd, &d, &prim, NULL);
        IDirectDrawSurface_GetSurfaceDesc(prim, &d);
        checkf(d.ddpfPixelFormat.dwRGBBitCount == 8 && (d.ddpfPixelFormat.dwFlags & DDPF_PALETTEINDEXED8),
               "the windowed primary of a 256-colour desktop is 8 bpp palettised (%u)",
               (unsigned)d.ddpfPixelFormat.dwRGBBitCount);
        PALETTEENTRY de[256];
        for (int i = 0; i < 256; i++) {
            DWORD c = (i < 10 || i >= 246) ? static20[i < 10 ? i : i - 236] : (((DWORD)(255 - i) << 16) | (i << 8) | 77);
            de[i].peRed = (BYTE)(c >> 16), de[i].peGreen = (BYTE)(c >> 8), de[i].peBlue = (BYTE)c, de[i].peFlags = 0;
        }
        LPDIRECTDRAWPALETTE dpal;
        IDirectDraw_CreatePalette(dd, DDPCAPS_8BIT, de, &dpal, NULL);
        IDirectDrawSurface_SetPalette(prim, dpal);
        LPDIRECTDRAWCLIPPER clip;
        IDirectDraw_CreateClipper(dd, 0, &clip, NULL);
        IDirectDrawClipper_SetHWnd(clip, 0, h);
        IDirectDrawSurface_SetClipper(prim, clip);
        memset(&d, 0, sizeof d);
        d.dwSize = sizeof d;
        d.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
        d.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN;
        d.dwWidth = 236;
        d.dwHeight = 20;
        IDirectDraw_CreateSurface(dd, &d, &off, NULL);
        memset(&d, 0, sizeof d);
        d.dwSize = sizeof d;
        if (off && IDirectDrawSurface_Lock(off, NULL, &d, DDLOCK_WAIT, NULL) == DD_OK) {
            BYTE *p = d.lpSurface;
            for (int y = 0; y < 20; y++)
                for (int x = 0; x < 236; x++)
                    p[y * d.lPitch + x] = (BYTE)(10 + x);
            IDirectDrawSurface_Unlock(off, NULL);
        }
        POINT c0 = { 0, 0 };
        ClientToScreen(h, &c0);
        RECT dst = { c0.x, c0.y, c0.x + 236, c0.y + 20 };
        HRESULT bh = IDirectDrawSurface_Blt(prim, &dst, off, NULL, DDBLT_WAIT, NULL);
        Sleep(60);
        memset(&d, 0, sizeof d);
        d.dwSize = sizeof d;
        if (IDirectDrawSurface_Lock(prim, NULL, &d, DDLOCK_WAIT, NULL) == DD_OK) {
            logf("  DirectDraw: Blt %08x, primary %ux%u, pixel there %u", (unsigned)bh, (unsigned)d.dwWidth,
                 (unsigned)d.dwHeight, ((BYTE *)d.lpSurface)[(c0.y + 5) * d.lPitch + c0.x]);
            IDirectDrawSurface_Unlock(prim, NULL);
        }
        snapshot();
        int db = 0;
        for (int x = 0; x < 236; x++) {
            int i = 10 + x;
            if (snap_px(c0.x + x, c0.y + 5) != pe_px(&de[i]) || shadow_px(c0.x + x, c0.y + 5) != pe_px(&de[i])) {
                if (!db)
                    logf("  DirectDraw: pixel %d is %06x / %06x, expected %06x", x, (unsigned)snap_px(c0.x + x, c0.y + 5),
                         (unsigned)shadow_px(c0.x + x, c0.y + 5), (unsigned)pe_px(&de[i]));
                db++;
            }
        }
        checkf(db == 0, "DirectDraw windowed Blt on the 256-colour desktop: exact through its palette (%d bad)", db);
        s = GetDC(NULL);
        GetSystemPaletteEntries(s, 0, 256, sp);
        ReleaseDC(NULL, s);
        BOOL hw = TRUE;
        for (int i = 10; i < 246; i++)
            if (pe_px(&sp[i]) != pe_px(&de[i]))
                hw = FALSE;
        check("the primary's palette is the hardware palette", hw);
        if (off)
            IDirectDrawSurface_Release(off);
        IDirectDrawClipper_Release(clip);
        IDirectDrawPalette_Release(dpal);
        IDirectDrawSurface_Release(prim);
        IDirectDraw_Release(dd);
    }

    /* back to the desktop mode */
    DeleteObject(dib);
    DeleteDC(memA);
    DeleteObject(ddb);
    DestroyWindow(h);
    r = ChangeDisplaySettingsA(NULL, 0);
    wait_pump(600);
    s = GetDC(NULL);
    checkf(r == DISP_CHANGE_SUCCESSFUL && GetSystemMetrics(SM_CXSCREEN) == dw && GetSystemMetrics(SM_CYSCREEN) == dh &&
               GetDeviceCaps(s, BITSPIXEL) == 32 && !(GetDeviceCaps(s, RASTERCAPS) & RC_PALETTE),
           "ChangeDisplaySettings(NULL): %dx%d true colour again", GetSystemMetrics(SM_CXSCREEN),
           GetSystemMetrics(SM_CYSCREEN));
    ReleaseDC(NULL, s);
    checkf(pg_display_change == 32, "WM_DISPLAYCHANGE with 32 bits per pixel");
    int bb = plain_bad(by, FALSE), bs = plain_bad(by, TRUE);
    checkf(bb == 0 && bs == 0, "the bystander window is intact (%d / %d bad)", bb, bs);
    DeleteObject(p2);
    DeleteObject(pg_pal);
    pg_pal = NULL;
    SetWindowLongA(game_wnd, GWL_WNDPROC, (LONG)game_proc_prev);
    stop_bystander(by);
    wait_pump(100);
}

/* ================================================================== main */
int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    if (cmd && !memcmp(cmd, "bystander", 9))
        return helper_main(cmd + 9);
    {
        HANDLE f = CreateFileA("C:\\INFINITY\\GAMETEST.CFG", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        DWORD n = 0;
        if (f != INVALID_HANDLE_VALUE) {
            ReadFile(f, phases, sizeof phases - 1, &n, NULL);
            CloseHandle(f);
        }
        phases[n] = 0;
    }
    /* the shell comes up first, as it would for a user starting a game */
    for (int i = 0; i < 100 && !InfUserSystemReady(); i++)
        Sleep(100);
    if (!InfUserSystemReady())
        InfUserStartSystem(NULL);
    for (int i = 0; i < 50 && !FindWindowA("Shell_TrayWnd", NULL); i++)
        Sleep(100);
    Sleep(1500);
    disp = (struct dispinfo *)SYSCALL0(SYS_DISPLAY_INFO);
    if (SYSERR((u32)disp))
        disp = NULL;
    logf("start: screen %dx%d, phases \"%s\"", GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), phases);
    game_wnd = make_window("GTGame", "Game test", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 30, 30, 460, 340, game_proc,
                           NULL, LoadMenuA(inst, MAKEINTRESOURCEA(1)));
    wait_pump(300);
    if (want("timers"))
        test_timers();
    if (want("registry"))
        test_registry();
    if (want("input"))
        test_input();
    if (want("menu"))
        test_menu();
    if (want("gdi"))
        test_gdi();
    if (want("pal8"))
        test_pal8();
    if (want("ddfull"))
        test_ddfull();
    if (want("sound"))
        test_sound();
    logf("finished, %d of %d checks failed", failures, checks);
    return failures;
}
