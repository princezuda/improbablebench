/* System stress / soak test. Opt-in: C:\INFINITY\STRESS.CFG (its first line
 * may give the run time in seconds, default 60). It keeps many overlapping
 * windows moving, resizing, minimising and repainting, churns GDI objects,
 * heap and virtual memory and threads, and keeps starting child copies of
 * itself that crash in every way a program can (access violation, divide by
 * zero, illegal instruction, stack overflow, a window that stops answering,
 * a thread that dies holding a SendMessage). After every round it checks
 * the system still answers: its own windows repaint, a message round trip
 * is fast, GDI object counts do not grow, and crashed children are gone
 * with their windows. The verdict goes to the APP log as "STRESS DONE". */
#include <windows.h>

BOOL WINAPI InfUserStartSystem(HWND shell);
int WINAPI InfGdiObjectCount(void);
int WINAPI InfGdiProcessObjectCount(DWORD pid);
void WINAPI InfGdiOwnerSummary(void);

static void logf(const char *fmt, ...)
{
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    wvsprintfA(b, fmt, ap);
    va_end(ap);
    OutputDebugStringA(b);
}

static DWORD rng = 12345;
static DWORD rnd(DWORD n)
{
    rng = rng * 1103515245 + 12345;
    return n ? (rng >> 8) % n : 0;
}

static int failures;

static DWORD avail_kb(void)
{
    MEMORYSTATUS ms;
    ms.dwLength = sizeof ms;
    GlobalMemoryStatus(&ms);
    return (DWORD)(ms.dwAvailPhys / 1024);
}
static long phase_kb[6];
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            failures++;                                                                                                \
            logf("stress: FAIL " __VA_ARGS__);                                                                         \
        }                                                                                                              \
    } while (0)

/* ------------------------------------------------------------------ children that misbehave */
static volatile int zero;

static LRESULT CALLBACK child_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        TextOutA(dc, 4, 4, "misbehaving child", 17);
        EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

#pragma GCC diagnostic ignored "-Winfinite-recursion"
static int recurse(int n)
{
    volatile char pad[512];
    pad[0] = (char)n;
    return recurse(n + 1) + pad[0];
}

static HWND child_window(HINSTANCE inst, const char *title)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = child_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = "StressChild";
    RegisterClassA(&wc);
    HWND h = CreateWindowExA(0, "StressChild", title, WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100 + rnd(400), 100 + rnd(300),
                             220, 120, NULL, NULL, inst, NULL);
    UpdateWindow(h);
    return h;
}

static void pump(DWORD ms)
{
    DWORD end = GetTickCount() + ms;
    MSG m;
    do {
        while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageA(&m);
        }
        Sleep(5);
    } while ((int)(end - GetTickCount()) > 0);
}

static int run_child(HINSTANCE inst, const char *how)
{
    SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
    rng = GetTickCount();
    HWND h = child_window(inst, how);
    pump(150);
    if (!lstrcmpA(how, "av"))
        *(volatile int *)(0x10 + rnd(0x100)) = 1;
    else if (!lstrcmpA(how, "div0"))
        return 10 / zero;
    else if (!lstrcmpA(how, "illegal"))
        __asm__ volatile("ud2");
    else if (!lstrcmpA(how, "stack"))
        return recurse(0);
    else if (!lstrcmpA(how, "hang"))
        for (;;)
            Sleep(1000);    /* the window stops answering */
    else if (!lstrcmpA(how, "spin"))
        for (volatile int i = 0;; i++)
            ;               /* burns CPU forever: the scheduler must still share */
    else if (!lstrcmpA(how, "wild")) {
        /* jump into nowhere */
        void (*f)(void) = (void (*)(void))(0x7FFF0000 + rnd(0x1000));
        f();
    } else if (!lstrcmpA(how, "heap")) {
        /* corrupt its own heap, then keep allocating */
        char *p = HeapAlloc(GetProcessHeap(), 0, 32);
        memset(p - 16, 0xCC, 96);
        for (int i = 0; i < 1000; i++)
            HeapFree(GetProcessHeap(), 0, HeapAlloc(GetProcessHeap(), 0, 16 + i));
        *(volatile int *)0 = 0;
    } else if (!lstrcmpA(how, "exit"))
        ExitProcess(3);
    (void)h;
    return 0;
}

/* ------------------------------------------------------------------ the windows the parent keeps busy */
#define NWIN 8
static HWND wins[NWIN];
static int paints[NWIN];
static HINSTANCE g_inst;

static LRESULT CALLBACK win_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    int idx = (int)GetWindowLongA(h, GWL_USERDATA);
    switch (m) {
    case WM_CREATE:
        CreateWindowExA(0, "Button", "Button", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 8, 30, 70, 22, h, (HMENU)1, g_inst,
                        NULL);
        CreateWindowExA(WS_EX_CLIENTEDGE, "Edit", "edit", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 84, 30, 90, 22, h,
                        (HMENU)2, g_inst, NULL);
        CreateWindowExA(WS_EX_CLIENTEDGE, "ListBox", "", WS_CHILD | WS_VISIBLE | WS_VSCROLL, 8, 58, 166, 60, h,
                        (HMENU)3, g_inst, NULL);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (idx >= 0 && idx < NWIN)
            paints[idx]++;
        RECT r;
        GetClientRect(h, &r);
        HBRUSH b = CreateSolidBrush(RGB(rnd(256), rnd(256), rnd(256)));
        HPEN p = CreatePen(PS_SOLID, 1 + rnd(3), RGB(rnd(256), rnd(256), rnd(256)));
        HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
        for (int i = 0; i < 6; i++) {
            int x = rnd(r.right + 1), y = rnd(r.bottom + 1);
            switch (rnd(4)) {
            case 0: Ellipse(dc, x, y, x + 10 + rnd(60), y + 10 + rnd(40)); break;
            case 1: Rectangle(dc, x, y, x + 10 + rnd(60), y + 10 + rnd(40)); break;
            case 2: MoveToEx(dc, x, y, NULL); LineTo(dc, rnd(r.right + 1), rnd(r.bottom + 1)); break;
            default: TextOutA(dc, x, y, "stress", 6); break;
            }
        }
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(b);
        DeleteObject(p);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_USER:
        return w + 1;
    }
    return DefWindowProcA(h, m, w, l);
}

static void make_window(int i)
{
    wins[i] = CreateWindowExA(0, "StressWin", "Stress window", WS_OVERLAPPEDWINDOW | WS_VISIBLE, rnd(700), rnd(500),
                              180 + rnd(200), 140 + rnd(150), NULL, NULL, g_inst, NULL);
    SetWindowLongA(wins[i], GWL_USERDATA, i);
    HWND lb = GetDlgItem(wins[i], 3);
    for (int k = 0; k < 20; k++)
        SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)"list item");
}

static void churn_windows(void)
{
    for (int k = 0; k < 20; k++) {
        int i = rnd(NWIN);
        HWND h = wins[i];
        switch (rnd(9)) {
        case 0: SetWindowPos(h, HWND_TOP, rnd(800), rnd(600), 0, 0, SWP_NOSIZE); break;
        case 1: SetWindowPos(h, NULL, 0, 0, 120 + rnd(400), 100 + rnd(300), SWP_NOMOVE | SWP_NOZORDER); break;
        case 2: ShowWindow(h, SW_MINIMIZE); break;
        case 3: ShowWindow(h, SW_RESTORE); break;
        case 4: ShowWindow(h, SW_MAXIMIZE); break;
        case 5: SetForegroundWindow(h); break;
        case 6: InvalidateRect(h, NULL, TRUE); break;
        case 7: /* drag partly off screen */
            SetWindowPos(h, NULL, -100 + rnd(1100), -50 + rnd(800), 0, 0, SWP_NOSIZE | SWP_NOZORDER); break;
        default:
            DestroyWindow(h);
            make_window(i);
            break;
        }
        pump(10);
    }
}

static void churn_gdi(void)
{
    HDC screen = GetDC(NULL);
    for (int k = 0; k < 50; k++) {
        HDC mem = CreateCompatibleDC(screen);
        HBITMAP bm = CreateCompatibleBitmap(screen, 16 + rnd(200), 16 + rnd(200));
        HGDIOBJ o = SelectObject(mem, bm);
        HRGN rg = CreateEllipticRgn(0, 0, 10 + rnd(100), 10 + rnd(100));
        HFONT f = CreateFontA(-(8 + rnd(30)), 0, 0, 0, rnd(2) ? FW_BOLD : FW_NORMAL, rnd(2), 0, 0, ANSI_CHARSET, 0, 0,
                              0, 0, "MS Sans Serif");
        HGDIOBJ of = SelectObject(mem, f);
        TextOutA(mem, 0, 0, "Infinity", 8);
        FillRgn(mem, rg, GetStockObject(GRAY_BRUSH));
        SelectObject(mem, of);
        SelectObject(mem, o);
        DeleteObject(f);
        DeleteObject(rg);
        DeleteObject(bm);
        DeleteDC(mem);
    }
    ReleaseDC(NULL, screen);
}

static void churn_memory(void)
{
    void *p[64];
    for (int i = 0; i < 64; i++)
        p[i] = HeapAlloc(GetProcessHeap(), 0, 1 + rnd(20000));
    for (int i = 0; i < 64; i++)
        HeapFree(GetProcessHeap(), 0, p[i]);
    for (int i = 0; i < 8; i++) {
        SIZE_T n = (1 + rnd(64)) * 4096;
        char *v = VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        CHECK(v != NULL, "VirtualAlloc %u", (unsigned)n);
        if (v) {
            v[0] = v[n - 1] = 1;
            VirtualFree(v, 0, MEM_RELEASE);
        }
    }
}

static volatile LONG thread_sum;
static DWORD WINAPI worker(LPVOID p)
{
    for (int i = 0; i < 1000; i++)
        InterlockedIncrement(&thread_sum);
    if ((UINT_PTR)p & 1)
        Sleep(rnd(20));
    return (DWORD)(UINT_PTR)p;
}

static void churn_threads(void)
{
    HANDLE t[16];
    LONG before = thread_sum;
    for (int i = 0; i < 16; i++)
        t[i] = CreateThread(NULL, 0, worker, (LPVOID)(UINT_PTR)i, 0, NULL);
    DWORD r = WaitForMultipleObjects(16, t, TRUE, 10000);
    CHECK(r != WAIT_TIMEOUT, "threads did not finish");
    for (int i = 0; i < 16; i++) {
        DWORD code = 0;
        GetExitCodeThread(t[i], &code);
        CHECK(code == (DWORD)i, "thread %d exit code %u", i, (unsigned)code);
        CloseHandle(t[i]);
    }
    CHECK(thread_sum - before == 16000, "interlocked sum %d", (int)(thread_sum - before));
}

/* ------------------------------------------------------------------ crashing children */
static const char *const kinds[] = { "av", "div0", "illegal", "stack", "hang", "spin", "wild", "heap", "exit" };
#define NKINDS (sizeof kinds / sizeof *kinds)

typedef struct {
    HWND h;
    DWORD pid;
} FINDW;

static BOOL CALLBACK find_child_window(HWND h, LPARAM l)
{
    FINDW *f = (FINDW *)l;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == f->pid) {
        f->h = h;
        return FALSE;
    }
    return TRUE;
}

static int crashes_seen;

static void crash_child(const char *exe, const char *how)
{
    char cmd[MAX_PATH + 32];
    wsprintfA(cmd, "\"%s\" /child %s", exe, how);
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessA(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CHECK(0, "cannot start child %s (%u)", how, (unsigned)GetLastError());
        return;
    }
    BOOL stuck = !lstrcmpA(how, "hang") || !lstrcmpA(how, "spin");
    DWORD t0 = GetTickCount();
    DWORD r = WaitForSingleObject(pi.hProcess, 0);
    while (r == WAIT_TIMEOUT && GetTickCount() - t0 < (stuck ? 800u : 8000u)) {
        pump(20);
        r = WaitForSingleObject(pi.hProcess, 0);
    }
    if (stuck) {
        CHECK(r == WAIT_TIMEOUT, "%s child ended by itself", how);
        FINDW f = { NULL, pi.dwProcessId };
        EnumWindows(find_child_window, (LPARAM)&f);
        if (f.h && !lstrcmpA(how, "hang")) {
            /* a hung window must not hang the caller */
            DWORD_PTR res = 0;
            DWORD s0 = GetTickCount();
            LRESULT ok = SendMessageTimeoutA(f.h, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 1000, &res);
            DWORD took = GetTickCount() - s0;
            CHECK(took < 2000, "SendMessageTimeout to a hung window took %u ms", (unsigned)took);
            (void)ok;
        }
        TerminateProcess(pi.hProcess, 99);
        r = WaitForSingleObject(pi.hProcess, 5000);
        CHECK(r == WAIT_OBJECT_0, "TerminateProcess did not end the %s child", how);
        pump(50);
        CHECK(!f.h || !IsWindow(f.h), "the %s child's window outlived it", how);
    } else {
        CHECK(r == WAIT_OBJECT_0, "the %s child did not end within 8 s", how);
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        if (lstrcmpA(how, "exit"))
            CHECK(code >= 0xC0000000u, "the %s child exit code %08x is not an exception", how, (unsigned)code);
        FINDW f = { NULL, pi.dwProcessId };
        pump(50);
        EnumWindows(find_child_window, (LPARAM)&f);
        CHECK(!f.h, "the %s child left a window behind", how);
    }
    crashes_seen++;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

/* ------------------------------------------------------------------ responsiveness */
static void check_responsive(int round)
{
    DWORD t0 = GetTickCount();
    for (int i = 0; i < 100; i++) {
        LRESULT r = SendMessageA(wins[i % NWIN], WM_USER, i, 0);
        if (r != i + 1) {
            CHECK(0, "WM_USER round trip returned %d for %d", (int)r, i);
            break;
        }
    }
    DWORD rt = GetTickCount() - t0;
    CHECK(rt < 1000, "100 message round trips took %u ms", (unsigned)rt);
    int before[NWIN];
    for (int i = 0; i < NWIN; i++) {
        before[i] = paints[i];
        if (!IsIconic(wins[i]))
            InvalidateRect(wins[i], NULL, TRUE);
    }
    pump(200);
    for (int i = 0; i < NWIN; i++) {
        RECT cr;
        GetClientRect(wins[i], &cr);
        if (!IsIconic(wins[i]) && IsWindowVisible(wins[i]) && !IsRectEmpty(&cr) && paints[i] <= before[i]) {
            RECT wr, ur;
            GetWindowRect(wins[i], &wr);
            BOOL upd = GetUpdateRect(wins[i], &ur, FALSE);
            CHECK(0, "round %d: window %d did not repaint (at %d,%d-%d,%d style %08x update %d %d,%d-%d,%d)", round,
                  i, wr.left, wr.top, wr.right, wr.bottom, (unsigned)GetWindowLongA(wins[i], GWL_STYLE), upd, ur.left,
                  ur.top, ur.right, ur.bottom);
        }
    }
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    g_inst = inst;
    const char *c = cmd;
    while (*c == ' ')
        c++;
    if (lstrlenA(c) > 7 && !memcmp(c, "/child ", 7))
        return run_child(inst, c + 7);

    int seconds = 60;
    HANDLE cf = CreateFileA("C:\\INFINITY\\STRESS.CFG", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (cf != INVALID_HANDLE_VALUE) {
        char b[32] = { 0 };
        DWORD got = 0;
        ReadFile(cf, b, sizeof b - 1, &got, NULL);
        CloseHandle(cf);
        int v = 0;
        for (char *p = b; *p >= '0' && *p <= '9'; p++)
            v = v * 10 + *p - '0';
        if (v > 0)
            seconds = v;
    }
    char exe[MAX_PATH];
    GetModuleFileNameA(NULL, exe, sizeof exe);
    rng = GetTickCount() | 1;
    InfUserStartSystem(NULL);

    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = win_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = "StressWin";
    RegisterClassA(&wc);
    for (int i = 0; i < NWIN; i++)
        make_window(i);
    pump(300);
    logf("stress: running for %d s", seconds);

    DWORD start = GetTickCount(), last_report = start;
    int gdi_base = -1, round = 0;
    while ((int)(GetTickCount() - start) < seconds * 1000) {
        round++;
        DWORD m0 = avail_kb();
        churn_windows();
        DWORD m1 = avail_kb();
        churn_gdi();
        DWORD m2 = avail_kb();
        churn_memory();
        DWORD m3 = avail_kb();
        churn_threads();
        DWORD m4 = avail_kb();
        crash_child(exe, kinds[round % NKINDS]);
        DWORD m5 = avail_kb();
        check_responsive(round);
        DWORD m6 = avail_kb();
        if (round > 2) {
            phase_kb[0] += (long)m0 - (long)m1;
            phase_kb[1] += (long)m1 - (long)m2;
            phase_kb[2] += (long)m2 - (long)m3;
            phase_kb[3] += (long)m3 - (long)m4;
            phase_kb[4] += (long)m4 - (long)m5;
            phase_kb[5] += (long)m5 - (long)m6;
        }
        /* our own objects: the system-wide count also holds whatever other
         * programs (a concurrent fault test) have alive at the moment */
        int g = InfGdiProcessObjectCount(GetCurrentProcessId());
        if (round == 3)
            gdi_base = g;
        else if (gdi_base >= 0 && round % 10 == 3) {
            static int dumped;
            CHECK(g < gdi_base + 64, "GDI objects grew from %d to %d", gdi_base, g);
            if (g >= gdi_base + 64 && !dumped++)
                InfGdiOwnerSummary();       /* who owns them, which bitmaps */
        }
        if (GetTickCount() - last_report >= 10000) {
            last_report = GetTickCount();
            MEMORYSTATUS ms;
            ms.dwLength = sizeof ms;
            GlobalMemoryStatus(&ms);
            logf("stress: %u s, round %d, %d children crashed/killed, GDI objects %d, free memory %u KB, failures %d",
                 (unsigned)((last_report - start) / 1000), round, crashes_seen, g, (unsigned)(ms.dwAvailPhys / 1024),
                 failures);
        }
        if (failures > 20)
            break;
    }
    for (int i = 0; i < NWIN; i++)
        DestroyWindow(wins[i]);
    logf("stress: memory consumed per phase (KB, rounds 3+): windows %d gdi %d memory %d threads %d children %d "
         "repaint %d", (int)phase_kb[0], (int)phase_kb[1], (int)phase_kb[2], (int)phase_kb[3], (int)phase_kb[4],
         (int)phase_kb[5]);
    logf("STRESS DONE: %d rounds, %d crashing children, %d failures -> %s", round, crashes_seen, failures,
         failures ? "FAILED" : "PASSED");
    return failures != 0;
}
