/* Win16 subsystem self test: started by the kernel when
 * C:\INFINITY\W16TEST.CFG exists. Runs each NE test program through
 * CreateProcessA (so kernel32's WIN16HST redirection is exercised), lets it
 * show its window or message box for a few seconds, closes it the way a user
 * would and logs the exit code. The programs live in C:\INFINITY\WIN16.
 *
 * Then KQ7TEST, the game-paths program (identity palette, WinG, huge
 * memory, MMSYSTEM MIDI, MCI sequencer and AVI), twice: on the true-colour
 * desktop and on the 640x480 256-colour one. Its WinG frame is read back
 * from the screen pixel by pixel, the system palette is checked against its
 * identity palette, and its exit code is its own failure count. The notes
 * it plays are checked in the recording by apps/w16test/w16check.py. */
#include <windows.h>
#include "sys.h"

static void logf(const char *fmt, ...)
{
    char b[300];
    va_list ap;
    va_start(ap, fmt);
    wvsprintfA(b, fmt, ap);
    va_end(ap);
    OutputDebugStringA(b);
}

struct test { const char *exe; const char *title; DWORD show_ms; };
static const struct test tests[] = {
    { "HELLO.EXE", "Win16 Host", 4000 },
    { "WINTEST.EXE", "Infinity 95 - Win16 window", 5000 },
    { "TIMERTST.EXE", "Infinity 95 - Win16 timer", 5000 },
    { "DLGTEST.EXE", "Win16 dialog", 5000 },
    { "FILETEST.EXE", "File read back", 4000 },
    { "DLLTEST.EXE", "16-bit DLL import", 4000 },
    { "GPFTEST.EXE", "Application Error", 5000 },
};

/* ------------------------------------------------------------------ KQ7TEST */
static int kq7_checks, kq7_fail;
static void kcheck(const char *what, BOOL ok)
{
    kq7_checks++;
    if (!ok)
        kq7_fail++;
    logf("W16TEST: kq7 %s: %s", what, ok ? "ok" : "FAILED");
}

/* the WinG bitmap: pixel (x, y) is index 10 + (x + 2y) mod 236, colour (i, 255-i, 3i) */
static DWORD kq7_colour(int i) { return ((DWORD)i << 16) | ((DWORD)(255 - i) << 8) | ((i * 3) & 255); }
static DWORD kq7_px(int x, int y) { return kq7_colour(10 + (x + 2 * y) % 236); }

static DWORD *kq_snap;
static int kq_w, kq_h;
static void kq_snapshot(void)
{
    int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    static HBITMAP hb;
    static HDC md;
    if (w != kq_w || h != kq_h) {
        if (md) {
            DeleteDC(md);
            DeleteObject(hb);
        }
        hb = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, (void **)&kq_snap, NULL, 0);
        md = CreateCompatibleDC(NULL);
        SelectObject(md, hb);
        kq_w = w;
        kq_h = h;
    }
    HDC s = GetDC(NULL);
    BitBlt(md, 0, 0, w, h, s, 0, 0, SRCCOPY);
    ReleaseDC(NULL, s);
    GdiFlush();
}
static DWORD kq_at(int x, int y) { return x >= 0 && y >= 0 && x < kq_w && y < kq_h ? kq_snap[y * kq_w + x] & 0xFFFFFF : 0xFFFFFFFF; }

static void run_kq7(int bpp)
{
    char path[MAX_PATH], what[96];
    lstrcpyA(path, "C:\\INFINITY\\WIN16\\KQ7TEST.EXE");
    u32 info[6] = { 0 };
    SYSCALL(SYS_SOUND_INFO, (u32)info, 6);
    logf("w16test: kq7 run at %d bpp at frame %u", bpp, info[4]);
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessA(path, path, NULL, NULL, FALSE, 0, NULL, "C:\\INFINITY\\WIN16", &si, &pi)) {
        kcheck("KQ7TEST starts", FALSE);
        return;
    }
    HWND w = NULL;
    for (int i = 0; i < 300 && !(w = FindWindowA(NULL, "KQ7TEST drawn")); i++)
        if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0)
            break;
    wsprintfA(what, "(%d bpp) draws its WinG frame", bpp);
    kcheck(what, w != NULL);
    if (w) {
        Sleep(400);
        kq_snapshot();
        POINT o = { 0, 0 };
        ClientToScreen(w, &o);
        int bad = 0, sbad = 0;
        for (int y = 0; y < 240; y++)
            for (int x = 0; x < 320; x++)
                if (kq_at(o.x + 40 + x, o.y + 30 + y) != kq7_px(x, y)) {
                    if (!bad)
                        logf("W16TEST: kq7 pixel %d,%d is %06x, expected %06x", x, y, kq_at(o.x + 40 + x, o.y + 30 + y),
                             kq7_px(x, y));
                    bad++;
                }
        for (int y = 0; y < 24; y++)
            for (int x = 0; x < 80; x++)
                if (kq_at(o.x + x, o.y + 272 + y) != kq7_px(x / 2, y / 2))
                    sbad++;
        wsprintfA(what, "(%d bpp) WinGBitBlt 320x240 exact on the screen (%d bad)", bpp, bad);
        kcheck(what, bad == 0);
        wsprintfA(what, "(%d bpp) WinGStretchBlt x2 exact (%d bad)", bpp, sbad);
        kcheck(what, sbad == 0);
        if (bpp == 8) {
            HDC s = GetDC(NULL);
            PALETTEENTRY e[256];
            GetSystemPaletteEntries(s, 0, 256, e);
            ReleaseDC(NULL, s);
            int pb = 0;
            for (int i = 10; i < 246; i++)
                if ((((DWORD)e[i].peRed << 16) | (e[i].peGreen << 8) | e[i].peBlue) != kq7_colour(i))
                    pb++;
            wsprintfA(what, "(8 bpp) its identity palette is the system palette (%d entries off)", pb);
            kcheck(what, pb == 0);
        }
    }
    DWORD r = WaitForSingleObject(pi.hProcess, 60000);
    if (r == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 99);
        WaitForSingleObject(pi.hProcess, 2000);
    }
    DWORD code = 99;
    GetExitCodeProcess(pi.hProcess, &code);
    wsprintfA(what, "(%d bpp) KQ7TEST exits with no failures (%u)", bpp, code);
    kcheck(what, r == WAIT_OBJECT_0 && code == 0);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
}

static BOOL CALLBACK close_proc(HWND h, LPARAM pid)
{
    DWORD p = 0;
    GetWindowThreadProcessId(h, &p);
    if (p == (DWORD)pid && IsWindowVisible(h))
        PostMessageA(h, WM_CLOSE, 0, 0);
    return TRUE;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    Sleep(1500);
    int pass = 0, n = sizeof tests / sizeof tests[0];
    for (int i = 0; i < n; i++) {
        char path[MAX_PATH];
        wsprintfA(path, "C:\\INFINITY\\WIN16\\%s", tests[i].exe);
        if (GetFileAttributesA(path) == 0xFFFFFFFF) {
            logf("W16TEST: %s missing", path);
            continue;
        }
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        if (!CreateProcessA(path, path, NULL, NULL, FALSE, 0, NULL, "C:\\INFINITY\\WIN16", &si, &pi)) {
            logf("W16TEST: CreateProcess(%s) failed %u", path, GetLastError());
            continue;
        }
        logf("W16TEST: started %s (pid %u)", tests[i].exe, pi.dwProcessId);
        DWORD w = WaitForSingleObject(pi.hProcess, tests[i].show_ms);
        HWND found = FindWindowA(NULL, tests[i].title);
        logf("W16TEST: %s window \"%s\" %s", tests[i].exe, tests[i].title, found ? "present" : "NOT found");
        if (w == WAIT_TIMEOUT) {
            /* close it like a user would: WM_CLOSE to its windows */
            for (int k = 0; k < 5 && WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT; k++) {
                EnumWindows(close_proc, pi.dwProcessId);
                WaitForSingleObject(pi.hProcess, 1000);
            }
        }
        if (WaitForSingleObject(pi.hProcess, 3000) == WAIT_TIMEOUT) {
            logf("W16TEST: %s did not exit; terminating", tests[i].exe);
            TerminateProcess(pi.hProcess, 99);
            WaitForSingleObject(pi.hProcess, 2000);
        }
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        logf("W16TEST: %s exited with code %u", tests[i].exe, code);
        if (found)
            pass++;
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    run_kq7(32);
    DEVMODEA dm;
    memset(&dm, 0, sizeof dm);
    dm.dmSize = sizeof dm;
    dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
    dm.dmPelsWidth = 640;
    dm.dmPelsHeight = 480;
    dm.dmBitsPerPel = 8;
    LONG cr = ChangeDisplaySettingsA(&dm, CDS_FULLSCREEN);
    kcheck("the desktop goes to 640x480x8", cr == DISP_CHANGE_SUCCESSFUL);
    Sleep(1500);
    run_kq7(8);
    ChangeDisplaySettingsA(NULL, 0);
    Sleep(1000);
    logf("W16TEST: kq7: %d checks, %d failed", kq7_checks, kq7_fail);
    logf("W16TEST DONE: %d of %d programs showed their window; KQ7TEST %d of %d checks failed", pass, n, kq7_fail,
         kq7_checks);
    return 0;
}
